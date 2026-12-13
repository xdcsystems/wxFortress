// BioCore - BioSolvers.cpp: Hines tree elimination, CN/Rannacher cable step and
// implicit Scharfetter-Gummel molar ion transport.
#include <algorithm>
#include <cmath>
#include <deque>

#include "BioCore/BioSolvers.hpp"

namespace BioCore {

SegmentGeometry computeGeometry(uint8_t /*segment_type*/, double length_um, double radius_um) noexcept {
    SegmentGeometry g;
    const double r = radius_um > 0.0 ? radius_um : 0.0;
    g.cross_section_um2 = kPi * r * r;
    if (!(length_um > 0.0)) {
        // Sphere (soma blueprint convention: length 0).
        g.area_um2 = 4.0 * kPi * r * r;
        g.vol_um3 = 4.0 / 3.0 * kPi * r * r * r;
        g.half_length_um = r;
    } else {
        g.area_um2 = 2.0 * kPi * r * length_um;
        g.vol_um3 = kPi * r * r * length_um;
        g.half_length_um = 0.5 * length_um;
    }
    return g;
}

double axialConductance_nS(const SegmentGeometry& a, const SegmentGeometry& b, double Ra_OhmCm) noexcept {
    if (!(a.cross_section_um2 > 0.0) || !(b.cross_section_um2 > 0.0) || !(Ra_OhmCm > 0.0)) return 0.0;
    const double Ra_OhmUm = Ra_OhmCm * 1e4;
    const double R_ohm = Ra_OhmUm * (a.half_length_um / a.cross_section_um2 +
                                     b.half_length_um / b.cross_section_um2);
    if (!(R_ohm > 0.0)) return 0.0;
    return 1e9 / R_ohm;
}

double diffusionGeometry_um(const SegmentGeometry& a, const SegmentGeometry& b) noexcept {
    const double L = a.half_length_um + b.half_length_um;
    if (!(L > 0.0)) return 0.0;
    return (std::min)(a.cross_section_um2, b.cross_section_um2) / L;
}

bool buildHinesTopology(const std::vector<SegmentGeometry>& geom,
                        const std::vector<uint8_t>& segment_type,
                        const std::vector<IntraEdge>& edges,
                        double Ra_OhmCm,
                        HinesTopology& out,
                        std::string* error) {
    const std::size_t n = geom.size();
    out = HinesTopology{};
    out.n = n;
    out.order.reserve(n);
    out.pos_of.assign(n, kInvalidIndex);
    out.parent.assign(n, -1);
    out.g_parent.assign(n, 0.0);
    out.geom_parent.assign(n, 0.0);
    out.g_sum.assign(n, 0.0);

    // Adjacency (CSR) over intracellular edges.
    std::vector<uint32_t> degree(n + 1, 0u);
    for (std::size_t e = 0; e < edges.size(); ++e) {
        const IntraEdge& ed = edges[e];
        if (ed.a >= n || ed.b >= n || ed.a == ed.b) {
            if (error != nullptr) *error = "intracellular connection " + std::to_string(e) + " is invalid";
            return false;
        }
        if (!ed.is_intracellular) continue;
        ++degree[ed.a + 1];
        ++degree[ed.b + 1];
    }
    for (std::size_t i = 0; i < n; ++i) degree[i + 1] += degree[i];
    std::vector<uint32_t> adj_edge(degree[n]);
    std::vector<uint32_t> fill(degree.begin(), degree.end() - 1);
    for (std::size_t e = 0; e < edges.size(); ++e) {
        const IntraEdge& ed = edges[e];
        if (!ed.is_intracellular) continue;
        adj_edge[fill[ed.a]++] = static_cast<uint32_t>(e);
        adj_edge[fill[ed.b]++] = static_cast<uint32_t>(e);
    }

    std::vector<uint8_t> edge_used(edges.size(), 0u);
    std::deque<uint32_t> queue;

    auto bfs_from = [&](uint32_t root) {
        out.pos_of[root] = static_cast<uint32_t>(out.order.size());
        out.order.push_back(root);
        out.roots.push_back(out.pos_of[root]);
        queue.push_back(root);
        while (!queue.empty()) {
            const uint32_t u = queue.front();
            queue.pop_front();
            const uint32_t pu = out.pos_of[u];
            for (uint32_t k = degree[u]; k < degree[u + 1]; ++k) {
                const uint32_t e = adj_edge[k];
                if (edge_used[e] != 0u) continue;
                edge_used[e] = 1u;
                const uint32_t v = edges[e].a == u ? edges[e].b : edges[e].a;
                const double g = axialConductance_nS(geom[u], geom[v], Ra_OhmCm);
                const double dg = diffusionGeometry_um(geom[u], geom[v]);
                if (out.pos_of[v] == kInvalidIndex) {
                    const uint32_t pv = static_cast<uint32_t>(out.order.size());
                    out.pos_of[v] = pv;
                    out.order.push_back(v);
                    out.parent[pv] = static_cast<int32_t>(pu);
                    out.g_parent[pv] = g;
                    out.geom_parent[pv] = dg;
                    queue.push_back(v);
                } else {
                    out.loop_edges.push_back(LoopEdge{u, v, g, dg});
                }
            }
        }
    };

    for (uint32_t s = 0; s < n; ++s) {
        if (out.pos_of[s] == kInvalidIndex && s < segment_type.size() && segment_type[s] == SEG_TYPE_SOMA) bfs_from(s);
    }
    for (uint32_t s = 0; s < n; ++s) {
        if (out.pos_of[s] == kInvalidIndex) bfs_from(s);
    }

    for (std::size_t i = 0; i < n; ++i) {
        if (out.parent[i] >= 0) {
            out.g_sum[i] += out.g_parent[i];
            out.g_sum[static_cast<std::size_t>(out.parent[i])] += out.g_parent[i];
        }
    }
    return true;
}

void hinesSolveSymmetric(std::size_t n, const int32_t* parent, const double* g_par,
                         double* diag, double* rhs) noexcept {
    // Leaves -> roots elimination.
    for (std::size_t ii = n; ii-- > 0;) {
        const int32_t p = parent[ii];
        if (p < 0) continue;
        const double f = g_par[ii] / diag[ii];
        diag[p] -= f * g_par[ii];
        rhs[p] += f * rhs[ii];
    }
    // Roots -> leaves back substitution.
    for (std::size_t i = 0; i < n; ++i) {
        const int32_t p = parent[i];
        rhs[i] = (p < 0) ? rhs[i] / diag[i] : (rhs[i] + g_par[i] * rhs[p]) / diag[i];
    }
}

void hinesSolveGeneral(std::size_t n, const int32_t* parent, const double* a_up,
                       const double* a_down, double* diag, double* rhs) noexcept {
    for (std::size_t ii = n; ii-- > 0;) {
        const int32_t p = parent[ii];
        if (p < 0) continue;
        const double f = a_down[ii] / diag[ii];
        diag[p] -= f * a_up[ii];
        rhs[p] -= f * rhs[ii];
    }
    for (std::size_t i = 0; i < n; ++i) {
        const int32_t p = parent[i];
        rhs[i] = (p < 0) ? rhs[i] / diag[i] : (rhs[i] - a_up[i] * rhs[p]) / diag[i];
    }
}

void hinesVoltageBackwardEuler(const HinesTopology& topo, HinesWorkspace& ws,
                               const VoltageStepInput& in, double h_ms,
                               const double* V_start, const double* V_lin,
                               double* V_out) noexcept {
    const std::size_t n = topo.n;
    double* diag = ws.diag.data();
    double* rhs = ws.rhs.data();
    const double inv_h = 1.0 / h_ms;
    for (std::size_t i = 0; i < n; ++i) {
        const uint32_t s = topo.order[i];
        const double ch = in.C_m_pF[s] * inv_h;
        const double G = in.G_nS[s];
        diag[i] = ch + G + topo.g_sum[i];
        rhs[i] = ch * V_start[s] + G * V_lin[s] - in.I0_pA[s] + in.I_ext_pA[s];
    }
    hinesSolveSymmetric(n, topo.parent.data(), topo.g_parent.data(), diag, rhs);
    for (std::size_t i = 0; i < n; ++i) V_out[topo.order[i]] = rhs[i];
}

void hinesVoltageStep(const HinesTopology& topo, HinesWorkspace& ws,
                      const VoltageStepInput& in, double* V) noexcept {
    const std::size_t n = topo.n;
    const double h = 0.5 * in.dt_ms;
    double* v_half = ws.v_half.data();
    hinesVoltageBackwardEuler(topo, ws, in, h, V, V, v_half);
    if (in.scheme == VoltageScheme::CrankNicolson) {
        for (std::size_t s = 0; s < n; ++s) V[s] = 2.0 * v_half[s] - V[s];
    } else {
        double* v_tmp = ws.v_tmp.data();
        hinesVoltageBackwardEuler(topo, ws, in, h, v_half, V, v_tmp);
        for (std::size_t s = 0; s < n; ++s) V[s] = v_tmp[s];
    }
}

void sgEdgeBernoulli(const HinesTopology& topo, int z_abs, const BioConstants& k,
                     const double* V_seg, double* Bp, double* Bm) noexcept {
    const double u_scale = static_cast<double>(z_abs) * k.F * 1e-3 / (k.R * k.T);
    for (std::size_t i = 0; i < topo.n; ++i) {
        const int32_t p = topo.parent[i];
        if (p < 0) {
            Bp[i] = 1.0;
            Bm[i] = 1.0;
            continue;
        }
        const double u = u_scale * (V_seg[topo.order[i]] - V_seg[topo.order[static_cast<std::size_t>(p)]]);
        const BernoulliPair b = bernoulliPair(u);   // evaluated at |u|: no cancellation
        Bp[i] = b.Bp;
        Bm[i] = b.Bm;
    }
}

void sgEdgeBernoulli12(const HinesTopology& topo, const BioConstants& k, const double* V_seg,
                       double* B1p, double* B1m, double* B2p, double* B2m) noexcept {
    const double u_scale = k.F * 1e-3 / (k.R * k.T);
    for (std::size_t i = 0; i < topo.n; ++i) {
        const int32_t p = topo.parent[i];
        if (p < 0) {
            B1p[i] = B1m[i] = B2p[i] = B2m[i] = 1.0;
            continue;
        }
        const double u = u_scale * (V_seg[topo.order[i]] - V_seg[topo.order[static_cast<std::size_t>(p)]]);
        const double em1 = bioExpm1(std::abs(u));
        const BernoulliPair b1 = bernoulliPairFromExpm1(u, em1);
        const BernoulliPair b2 = bernoulliPairFromExpm1(2.0 * u, em1 * (em1 + 2.0));
        B1p[i] = b1.Bp;
        B1m[i] = b1.Bm;
        B2p[i] = b2.Bp;
        B2m[i] = b2.Bm;
    }
}

void sgMolarTransportBEPrecomputed(const HinesTopology& topo, HinesWorkspace& ws,
                                   int z, double D_um2_per_ms, const BioConstants& k,
                                   const double* Bp_abs, const double* Bm_abs,
                                   const double* V_seg, const double* vol_seg,
                                   double* conc, std::size_t stride, std::size_t offset,
                                   double dt_ms) noexcept {
    if (!(D_um2_per_ms > 0.0) || topo.n == 0 || z == 0) return;
    const std::size_t n = topo.n;
    double* diag = ws.diag.data();
    double* rhs = ws.rhs.data();
    double* a_up = ws.a_up.data();
    double* a_down = ws.a_down.data();
    // For u_z = sign(z) * u_|z|: B(u_z) and B(-u_z).
    const double* Bplus = z > 0 ? Bp_abs : Bm_abs;
    const double* Bminus = z > 0 ? Bm_abs : Bp_abs;

    for (std::size_t i = 0; i < n; ++i) {
        const uint32_t s = topo.order[i];
        diag[i] = vol_seg[s];
        rhs[i] = vol_seg[s] * conc[s * stride + offset];
        a_up[i] = 0.0;
        a_down[i] = 0.0;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const int32_t p = topo.parent[i];
        if (p < 0) continue;
        const double kk = D_um2_per_ms * topo.geom_parent[i] * dt_ms;
        const double bm = Bminus[i];
        const double bp = Bplus[i];
        diag[i] += kk * bm;
        a_up[i] = -kk * bp;
        diag[p] += kk * bp;
        a_down[i] = -kk * bm;
    }
    if (!topo.loop_edges.empty()) {
        const double u_scale = static_cast<double>(z) * k.F * 1e-3 / (k.R * k.T);
        for (const LoopEdge& e : topo.loop_edges) {
            const double u = u_scale * (V_seg[e.a] - V_seg[e.b]);
            const BernoulliPair B = bernoulliPair(u);
            const double J = D_um2_per_ms * e.geom_um *
                             (B.Bm * conc[e.a * stride + offset] - B.Bp * conc[e.b * stride + offset]);
            rhs[topo.pos_of[e.a]] -= dt_ms * J;
            rhs[topo.pos_of[e.b]] += dt_ms * J;
        }
    }
    hinesSolveGeneral(n, topo.parent.data(), a_up, a_down, diag, rhs);
    for (std::size_t i = 0; i < n; ++i) conc[topo.order[i] * stride + offset] = rhs[i];
}

void sgMolarTransportBE(const HinesTopology& topo, HinesWorkspace& ws,
                        int z, double D_um2_per_ms, const BioConstants& k,
                        const double* V_seg, const double* vol_seg,
                        double* conc, std::size_t stride, std::size_t offset,
                        double dt_ms) noexcept {
    if (!(D_um2_per_ms > 0.0) || topo.n == 0) return;
    const std::size_t n = topo.n;
    double* diag = ws.diag.data();
    double* rhs = ws.rhs.data();
    double* a_up = ws.a_up.data();
    double* a_down = ws.a_down.data();
    const double u_scale = static_cast<double>(z) * k.F * 1e-3 / (k.R * k.T);

    for (std::size_t i = 0; i < n; ++i) {
        const uint32_t s = topo.order[i];
        diag[i] = vol_seg[s];
        rhs[i] = vol_seg[s] * conc[s * stride + offset];
        a_up[i] = 0.0;
        a_down[i] = 0.0;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const int32_t p = topo.parent[i];
        if (p < 0) continue;
        const uint32_t si = topo.order[i];
        const uint32_t sp = topo.order[static_cast<std::size_t>(p)];
        const double kk = D_um2_per_ms * topo.geom_parent[i] * dt_ms;
        const double u = u_scale * (V_seg[si] - V_seg[sp]);
        const double bm = bernoulli(-u);
        const double bp = bernoulli(u);
        diag[i] += kk * bm;
        a_up[i] = -kk * bp;
        diag[p] += kk * bp;
        a_down[i] = -kk * bm;
    }
    // Cyclic (non-tree) intracellular edges: explicit conservative transfer.
    for (const LoopEdge& e : topo.loop_edges) {
        const double u = u_scale * (V_seg[e.a] - V_seg[e.b]);
        const double J = D_um2_per_ms * e.geom_um *
                         (bernoulli(-u) * conc[e.a * stride + offset] - bernoulli(u) * conc[e.b * stride + offset]);
        rhs[topo.pos_of[e.a]] -= dt_ms * J;
        rhs[topo.pos_of[e.b]] += dt_ms * J;
    }
    hinesSolveGeneral(n, topo.parent.data(), a_up, a_down, diag, rhs);
    for (std::size_t i = 0; i < n; ++i) {
        const uint32_t s = topo.order[i];
        conc[s * stride + offset] = rhs[i];  // unknowns are concentrations
    }
}

} // namespace BioCore

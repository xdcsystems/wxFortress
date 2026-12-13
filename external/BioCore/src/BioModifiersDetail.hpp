// BioCore - BioModifiersDetail.hpp: private record types of BioModifiers.cpp (gating helpers,
// channel / receptor parameter sets). Not part of the public include/BioCore interface.
#pragma once

#include <cstddef>

#include "BioCore/BioMath.hpp"
#include "BioCore/BioModifiers.hpp"

namespace BioCore {
namespace detail {

// ---------------------------------------------------------------------------
// Gating helpers
// ---------------------------------------------------------------------------
struct Boltz { double vh; double k; };
struct BellTau { double vc; double w; double tmin; double tmax; };

// tau(V) = tmin + (tmax - tmin) / cosh((V - vc) / w); constant when tmin == tmax.
inline double tauBell(double V, const BellTau& b) noexcept {
    if (b.tmax == b.tmin) return b.tmin;
    const double e = bioExp((V - b.vc) / b.w);
    return b.tmin + (b.tmax - b.tmin) * 2.0 / (e + 1.0 / e);
}

inline double actInf(double V, const Boltz& b) noexcept { return boltzmannAct(V, b.vh, b.k); }
inline double inactInf(double V, const Boltz& b) noexcept { return boltzmannInact(V, b.vh, b.k); }

inline void relaxAct(double& x, double V, const Boltz& b, const BellTau& t, double dt) noexcept {
    x = rushLarsen(x, actInf(V, b), dt, tauBell(V, t));
}
inline void relaxInact(double& x, double V, const Boltz& b, const BellTau& t, double dt) noexcept {
    x = rushLarsen(x, inactInf(V, b), dt, tauBell(V, t));
}

// Gate with an optional per-engine lookup table (see GateTable). The table reproduces the
// exact Rush-Larsen update x += (x_inf - x) (1 - exp(-dt / tau)) with interpolated factors.
struct Gate {
    const GateTable* table = nullptr;
    Boltz b;
    BellTau t;
    bool inact = false;
    double dt = 0.0;

    void relax(double& x, double V) const noexcept {
        if (table != nullptr) {
            const double pos = (V - kGateTableVmin_mV) * (1.0 / kGateTableStep_mV);
            const double last = static_cast<double>(table->data.size() / 2 - 1);
            if (pos >= 0.0 && pos < last) {
                // pos is in [0, last): truncation equals floor without a libm call.
                const std::size_t ip = static_cast<std::size_t>(pos);
                const double f = pos - static_cast<double>(ip);
                const double* q = table->data.data() + 2 * ip;
                const double inf = q[0] + f * (q[2] - q[0]);
                const double decay = q[1] + f * (q[3] - q[1]);
                x += (inf - x) * decay;
                return;
            }
        }
        if (inact) relaxInact(x, V, b, t, dt);
        else relaxAct(x, V, b, t, dt);
    }
};

// ---------------------------------------------------------------------------
// Channel and receptor parameter sets
// ---------------------------------------------------------------------------
// Sodium channel: activation m (power 3) and inactivation h with bell-shaped time constants.
struct NavSpec { Boltz m; BellTau tm; Boltz h; BellTau th; double gamma_pS; };

// Potassium channels with an activation gate (power mpow) and an optional inactivation gate.
struct KvSpec {
    Boltz m; BellTau tm; int mpow;
    bool has_h; Boltz h; BellTau th;
    double gamma_pS;
};

// Calcium channels: open = m^2 h h_CDI.
struct CaSpec { Boltz m; BellTau tm; Boltz h; BellTau th; double gamma_pS; double cdi_kd_mM; };

// Ionotropic receptor: two-state binding scheme dr/dt = a L (1 - r) - b r.
struct RecSpec { double alpha_per_mM_ms; double beta_per_ms; double gamma_pS; int nt; };

// Metabotropic receptor: activation L / (L + Kd) relaxed with tau.
struct MetabSpec { int nt; double kd_mM; double tau_ms; };

// Receptor/cascade signal scan over the modifiers of one segment.
struct SegSignals {
    double gs = 0.0, gi = 0.0, gq = 0.0;
    double pka = 0.0, dag = 0.0, ip3 = 0.0, plc = 0.0;
};

} // namespace detail
} // namespace BioCore

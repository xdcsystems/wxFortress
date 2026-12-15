// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <random>

#include <glm/glm.hpp>
#include <GL/glew.h>

#include "Common/Tools.h"
#include "Renderer/ResourceManager.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "Base.h"
#include "ParticleGenerator.h"
#include "PlasmaPhysics.hpp"


using namespace Shapes;

ParticleGenerator::ParticleGenerator( unsigned int amount )
    : m_amount( amount )
    , m_particles( amount )
{
    m_texture = ResourceManager::LoadTexture(
        "resources/images/Particle.png",
        "particle" );

    m_shader = ResourceManager::LoadShader(
        "resources/shaders/Particle.vs",
        "resources/shaders/Particle.frag",
        "",
        "particle" );

    m_shader->setInteger( "sprite", 0, true );

    init();
}

void ParticleGenerator::resize( const glm::mat4& projection )
{
    m_shader->setMatrix4( "projection", projection, true );
}

void ParticleGenerator::spawnTrail( const glm::vec2& pos, const glm::vec2& vel, unsigned int newParticles, glm::vec2 offset )
{
    if ( m_particles.empty() || newParticles == 0u ||
         !std::isfinite( pos.x ) || !std::isfinite( pos.y ) ||
         !std::isfinite( vel.x ) || !std::isfinite( vel.y ) ||
         !std::isfinite( offset.x ) || !std::isfinite( offset.y ) )
        return;

    static thread_local std::mt19937 rng( std::random_device {}() );
    static thread_local std::uniform_real_distribution<float> posDist( -3.6f, 3.6f );
    static thread_local std::uniform_real_distribution<float> colorDist( 0.70f, 1.15f );

    for ( unsigned int i = 0; i < newParticles; ++i )
    {
        const unsigned int unusedParticle = firstUnusedParticle();
        Particle& particle = m_particles[ unusedParticle ];
        const float rColor = colorDist( rng );
        particle = Particle {};
        particle.Position = { posDist( rng ) + pos.x + offset.x, posDist( rng ) + pos.y + offset.y };
        particle.Velocity = -vel * 0.1f;
        particle.Color = glm::vec4( 0.14f * rColor, 0.58f * rColor, 1.00f * rColor, 0.46f );
        particle.Life = 0.30f;
        particle.MaxLife = 0.30f;
        particle.Length = 12.0f;
        particle.Width = 10.0f;
        particle.FadeRate = 1.53f;
    }
}

void ParticleGenerator::spawnPlasmaOrb( const glm::vec2& center, const glm::vec2& vel, float orbRadius, bool emitWake )
{
    if ( m_particles.empty() ||
         !std::isfinite( center.x ) || !std::isfinite( center.y ) ||
         !std::isfinite( vel.x ) || !std::isfinite( vel.y ) ||
         !std::isfinite( orbRadius ) || orbRadius <= 0.0f )
        return;

    static constexpr float kGoldenAngleRad = 2.3999632f;
    static constexpr float kPiRad = 3.14159265f;
    static thread_local std::mt19937 rng( std::random_device {}() );
    static thread_local std::uniform_real_distribution<float> unitDist( 0.0f, 1.0f );
    static thread_local std::uniform_real_distribution<float> symDist( -1.0f, 1.0f );

    auto randRange = [&]( float lo, float hi ) -> float
    {
        return lo + ( hi - lo ) * unitDist( rng );
    };

    const float rawSpeed = emitWake ? std::hypot( vel.x, vel.y ) : 0.0f;
    const float speed = std::isfinite( rawSpeed ) ? rawSpeed : 0.0f;
    const float speedFactor = PlasmaPhysics::normalizedSpeedFactor( speed );

    glm::vec2 u { 0.0f, 1.0f };
    if ( speed > 1e-3f )
        u = vel / speed;
    const glm::vec2 n { -u.y, u.x };

    // 1) Thin Debye plasma sheath: fullest at rest (v=0), stripped thinner & tighter by airflow
    //    as speed rises so the stripped sheath feeds the trailing wake (zero bulging nose halo).
    for ( int k = 0; k < 2; ++k )
    {
        const unsigned int idx = firstUnusedParticle();
        Particle& p = m_particles[ idx ];
        p = Particle {};

        m_shellAngle += kGoldenAngleRad + symDist( rng ) * 0.28f;
        if ( m_shellAngle >= PlasmaPhysics::kTwoPiRad )
            m_shellAngle = std::fmod( m_shellAngle, PlasmaPhysics::kTwoPiRad );

        const float ca = std::cos( m_shellAngle );
        const float sa = std::sin( m_shellAngle );
        const glm::vec2 radial { ca, sa };
        const glm::vec2 tangent { -sa, ca };
        const float frontAlign = ca * u.x + sa * u.y;
        const float bowBoost = ( std::max )( 0.0f, frontAlign ) * speedFactor;

        const float radBase = 1.04f - 0.11f * speedFactor - 0.03f * bowBoost;
        const float rad = orbRadius * ( radBase + randRange( -0.03f, 0.05f ) * ( 1.0f - 0.65f * speedFactor ) );
        const float jitterOut = randRange( -2.0f, 10.0f ) * ( 1.0f - 0.90f * speedFactor );
        const float jitterTan = symDist( rng ) * 16.0f * ( 1.0f - 0.50f * speedFactor );
        const float slip = -speed * ( 0.14f * ( 1.0f - ( std::max )( 0.0f, frontAlign ) ) );

        p.Position = center + radial * rad;
        p.Velocity = u * ( speed + slip ) + radial * jitterOut + tangent * jitterTan;
        p.Dir = tangent;
        p.MaxLife = randRange( 0.085f, 0.125f ) * ( 1.0f - 0.50f * speedFactor );
        p.Life = p.MaxLife;
        p.Length = randRange( 6.6f, 9.2f ) * ( 1.0f - 0.25f * speedFactor );
        p.Width = randRange( 2.6f, 3.5f ) * ( 1.0f - 0.52f * speedFactor );
        p.CoolOffset = std::clamp( 0.14f - 0.14f * bowBoost + randRange( -0.04f, 0.08f ), 0.0f, 1.0f );
        const float rearThin = 1.0f - 0.45f * speedFactor * ( std::max )( 0.0f, -frontAlign );
        p.Alpha0 = ( 0.58f * ( 1.0f - 0.22f * speedFactor ) + 0.22f * bowBoost ) * rearThin;
        p.Intensity = 1.08f + 0.30f * bowBoost;
        p.IsPlasma = true;
        p.Color = glm::vec4( PlasmaPhysics::recombinationRgb( p.CoolOffset, p.Intensity ), p.Alpha0 );
    }

    // 2) Micro-coronal filaments: active around resting orb, blown flat & absorbed into wake at speed.
    if ( ( m_plasmaStepCount & 1u ) == 0u && unitDist( rng ) > ( 0.55f * speedFactor ) )
    {
        const unsigned int idx = firstUnusedParticle();
        Particle& p = m_particles[ idx ];
        p = Particle {};

        const float ang = unitDist( rng ) * PlasmaPhysics::kTwoPiRad;
        const glm::vec2 radial { std::cos( ang ), std::sin( ang ) };
        const float jitterScale = 0.22f * ( 1.0f - 0.50f * speedFactor );
        glm::vec2 fdir = radial * ( 1.0f - 0.80f * speedFactor ) - u * ( 0.95f * speedFactor ) +
                         glm::vec2( symDist( rng ) * jitterScale, symDist( rng ) * jitterScale );
        const float fn = std::hypot( fdir.x, fdir.y );
        fdir = ( fn > 1e-4f ) ? ( fdir / fn ) : radial;

        const float radF = orbRadius * ( 1.02f - 0.10f * speedFactor );
        p.Position = center + radial * radF + fdir * ( 1.7f * ( 1.0f - 0.65f * speedFactor ) );
        p.Velocity = u * ( speed * 0.72f ) + fdir * ( randRange( 14.0f, 28.0f ) * ( 1.0f - 0.55f * speedFactor ) );
        p.Dir = fdir;
        p.MaxLife = randRange( 0.060f, 0.105f ) * ( 1.0f - 0.45f * speedFactor );
        p.Life = p.MaxLife;
        p.Length = randRange( 5.0f, 7.8f ) * ( 1.0f - 0.30f * speedFactor );
        p.Width = randRange( 1.8f, 2.4f ) * ( 1.0f - 0.40f * speedFactor );
        p.CoolOffset = 0.05f;
        p.Alpha0 = 0.68f * ( 1.0f - 0.55f * speedFactor );
        p.Intensity = 1.25f;
        p.IsPlasma = true;
        p.Color = glm::vec4( PlasmaPhysics::recombinationRgb( p.CoolOffset, p.Intensity ), p.Alpha0 );
    }

    // 3) Velocity-coupled plasma shedding: straight collimated slipstream peeling off twin flanks.
    //    Recombination lifetime (~0.27..0.30 s) keeps visible trail length matching the original baseline.
    if ( emitWake && speed > PlasmaPhysics::kMinWakeSpeedPxPerSec )
    {
        const float sepAngle = PlasmaPhysics::separationAngleRad( speedFactor );
        const int shedCount = ( speedFactor < 0.45f ) ? 2 : 3;

        for ( int k = 0; k < shedCount; ++k )
        {
            m_shedSide = -m_shedSide;
            const unsigned int idx = firstUnusedParticle();
            Particle& p = m_particles[ idx ];
            p = Particle {};

            const bool isCore = ( k == 2 ) || ( unitDist( rng ) < 0.30f );
            if ( isCore )
            {
                const float angOff = kPiRad + symDist( rng ) * 0.32f;
                const float rad = orbRadius * randRange( 0.75f, 0.95f );
                p.Position = center + ( u * std::cos( angOff ) + n * std::sin( angOff ) ) * rad;

                const float dragKeep = randRange( 0.04f, 0.14f );
                const float latV = symDist( rng ) * 5.0f;
                p.Velocity = u * ( speed * dragKeep ) + n * latV;

                glm::vec2 sdir = -u + n * ( latV / ( speed + 120.0f ) );
                const float dn = std::hypot( sdir.x, sdir.y );
                p.Dir = ( dn > 1e-4f ) ? ( sdir / dn ) : -u;

                p.MaxLife = 0.27f * randRange( 0.82f, 1.16f );
                p.Length = ( 8.5f + 14.0f * speedFactor ) * randRange( 0.85f, 1.18f );
                p.Width = ( 3.4f + 2.2f * speedFactor ) * randRange( 0.85f, 1.15f );
                p.CoolOffset = 0.08f + 0.10f * ( 1.0f - speedFactor );
                p.Alpha0 = 0.40f + 0.18f * speedFactor;
                p.Intensity = 1.05f + 0.25f * speedFactor;
            }
            else
            {
                const float angS = m_shedSide * ( sepAngle + randRange( -0.18f, 0.20f ) );
                const float rad = orbRadius * randRange( 0.84f, 0.96f );
                p.Position = center + ( u * std::cos( angS ) + n * std::sin( angS ) ) * rad;

                // Separated shear layers converge symmetrically onto the straight wake centerline.
                const float inwardV = -m_shedSide * ( 22.0f + 18.0f * speedFactor );
                const float latV = inwardV + symDist( rng ) * 4.5f;
                const float dragKeep = randRange( 0.08f, 0.20f );
                p.Velocity = u * ( speed * dragKeep ) + n * latV;

                glm::vec2 sdir = -u + n * ( latV / ( speed + 100.0f ) );
                const float dn = std::hypot( sdir.x, sdir.y );
                p.Dir = ( dn > 1e-4f ) ? ( sdir / dn ) : -u;

                p.MaxLife = 0.30f * randRange( 0.80f, 1.18f );
                p.Length = ( 8.0f + 14.0f * speedFactor ) * randRange( 0.80f, 1.22f );
                p.Width = ( 3.8f + 2.4f * ( 1.0f - 0.35f * speedFactor ) ) * randRange( 0.85f, 1.18f );
                p.CoolOffset = std::clamp( 0.20f + randRange( -0.06f, 0.10f ), 0.0f, 1.0f );
                p.Alpha0 = 0.30f + 0.16f * speedFactor;
                p.Intensity = 0.95f + 0.20f * speedFactor;
            }

            p.Life = p.MaxLife;
            p.WidthGrowRate = 3.2f + 2.5f * speedFactor;
            p.IsPlasma = true;
            p.IsWake = true;
            p.Color = glm::vec4( PlasmaPhysics::recombinationRgb( p.CoolOffset, p.Intensity ), p.Alpha0 );
        }
    }

    ++m_plasmaStepCount;
}

void ParticleGenerator::stepParticles( float dt )
{
    if ( !std::isfinite( dt ) || dt <= 0.0f )
        return;

    const float dragFactor = std::exp( -5.8f * dt );

    for ( auto& particle : m_particles )
    {
        if ( particle.Life <= 0.0f )
            continue;

        particle.Life -= dt;
        if ( particle.Life <= 0.0f )
        {
            particle.Life = 0.0f;
            continue;
        }

        particle.Position += particle.Velocity * dt;
        if ( particle.IsPlasma )
        {
            const float invMax = ( particle.MaxLife > 1e-5f ) ? ( 1.0f / particle.MaxLife ) : 1.0f;
            const float ageFrac = std::clamp( 1.0f - particle.Life * invMax, 0.0f, 1.0f );
            const float rem = 1.0f - ageFrac;

            if ( particle.IsWake )
            {
                particle.Velocity *= dragFactor;
                particle.Width += particle.WidthGrowRate * dt;
            }

            const float fade = particle.IsWake ? ( rem * std::sqrt( rem ) ) : ( rem * rem );
            const float coolT = std::clamp(
                particle.CoolOffset + ageFrac * ( particle.IsWake ? 0.85f : 0.55f ),
                0.0f,
                1.0f );
            particle.Color = glm::vec4(
                PlasmaPhysics::recombinationRgb( coolT, particle.Intensity ),
                particle.Alpha0 * fade );
        }
        else
        {
            particle.Color.a = ( std::max )( 0.0f, particle.Color.a - dt * particle.FadeRate );
            if ( particle.Color.a <= 0.0f )
                particle.Life = 0.0f;
        }
    }
}

void ParticleGenerator::update( float dt, const basePtr &object, unsigned int newParticles, glm::vec2 offset )
{
    if ( object )
        spawnTrail( object->position(), object->velocity(), newParticles, offset );
    stepParticles( dt );
}

// render all particles
void ParticleGenerator::draw()
{
    if ( !m_shader || m_shader->ID == 0 || !m_texture || m_attrPos < 0 || m_attrColor < 0 || !m_VBOs[ 0 ] )
        return;

    m_vertexBuf.clear();
    for ( const auto& particle : m_particles )
    {
        if ( particle.Life <= 0.0f || particle.Color.a <= 0.0f )
            continue;

        const glm::vec2 fwd = particle.Dir * ( 0.5f * particle.Length );
        const glm::vec2 side = glm::vec2( -particle.Dir.y, particle.Dir.x ) * ( 0.5f * particle.Width );
        const glm::vec2 p00 = particle.Position - fwd - side;
        const glm::vec2 p10 = particle.Position + fwd - side;
        const glm::vec2 p01 = particle.Position - fwd + side;
        const glm::vec2 p11 = particle.Position + fwd + side;
        const float r = particle.Color.r;
        const float g = particle.Color.g;
        const float b = particle.Color.b;
        const float a = particle.Color.a;

        m_vertexBuf.push_back( { p01.x, p01.y, 0.f, 1.f, r, g, b, a } );
        m_vertexBuf.push_back( { p10.x, p10.y, 1.f, 0.f, r, g, b, a } );
        m_vertexBuf.push_back( { p00.x, p00.y, 0.f, 0.f, r, g, b, a } );

        m_vertexBuf.push_back( { p01.x, p01.y, 0.f, 1.f, r, g, b, a } );
        m_vertexBuf.push_back( { p10.x, p10.y, 1.f, 0.f, r, g, b, a } );
        m_vertexBuf.push_back( { p11.x, p11.y, 1.f, 1.f, r, g, b, a } );
    }

    if ( m_vertexBuf.empty() )
        return;

    static_assert( sizeof( ParticleVertex ) == 8 * sizeof( float ), "ParticleVertex must be tightly packed" );
    const auto maxBytes = static_cast<GLsizeiptr>( m_particles.size() * 6 * sizeof( ParticleVertex ) );
    const auto usedBytes = ( std::min )(
        maxBytes,
        static_cast<GLsizeiptr>( m_vertexBuf.size() * sizeof( ParticleVertex ) ) );
    const unsigned int activeVbo = m_VBOs[ m_vboIdx ].id();
    m_vboIdx = ( m_vboIdx + 1 ) % kVboRingSize;
    if ( activeVbo == 0 || usedBytes <= 0 )
        return;

    // use additive blending to give it a 'glow' effect
    GL_CHECK( glBlendFunc( GL_SRC_ALPHA, GL_ONE ) );

    m_shader->use();
    m_texture->bind();

    // Triple-buffered VBO ring avoids per-frame glBufferData(NULL) pool stalls on WDDM / legacy ATI drivers.
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, activeVbo ) );
    GL_CHECK( glBufferSubData( GL_ARRAY_BUFFER, 0, usedBytes, m_vertexBuf.data() ) );

    GL_CHECK( glVertexAttribPointer(
        static_cast<GLuint>( m_attrPos ),
        4,
        GL_FLOAT,
        GL_FALSE,
        sizeof( ParticleVertex ),
        nullptr ) );
    GL_CHECK( glVertexAttribPointer(
        static_cast<GLuint>( m_attrColor ),
        4,
        GL_FLOAT,
        GL_FALSE,
        sizeof( ParticleVertex ),
        reinterpret_cast<const void*>( offsetof( ParticleVertex, r ) ) ) );

    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrPos ) ) );
    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrColor ) ) );

    GL_CHECK( glDrawArrays( GL_TRIANGLES, 0, static_cast<GLsizei>( m_vertexBuf.size() ) ) );

    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrPos ) ) );
    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrColor ) ) );
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );

    // don't forget to reset to default blending mode
    GL_CHECK( glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA ) );
}

void ParticleGenerator::init()
{
    if ( m_shader && m_shader->ID != 0 )
    {
        GL_CHECK( m_attrPos = glGetAttribLocation( m_shader->ID, "vertex" ) );
        GL_CHECK( m_attrColor = glGetAttribLocation( m_shader->ID, "color" ) );
    }

    m_vertexBuf.reserve( static_cast<size_t>( m_amount ) * 6 );

    // Pre-allocate triple-buffered VBO ring for stall-free per-frame streaming
    const auto maxBytes = static_cast<GLsizeiptr>( m_particles.size() * 6 * sizeof( ParticleVertex ) );
    for ( GlBuffer& vbo : m_VBOs )
    {
        vbo.create();
        if ( !vbo )
            continue;
        GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, vbo.id() ) );
        GL_CHECK( glBufferData( GL_ARRAY_BUFFER, maxBytes, nullptr, GL_STREAM_DRAW ) );
    }
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );
}

void ParticleGenerator::spawnBurst( const glm::vec2& origin, float cutDirX, unsigned int count, const glm::vec4& color )
{
    if ( m_particles.empty() || count == 0u ||
         !std::isfinite( origin.x ) || !std::isfinite( origin.y ) )
        return;

    const float dirSign = ( std::isfinite( cutDirX ) && cutDirX < 0.0f ) ? -1.0f : 1.0f;
    const unsigned int clampedCount = ( std::min )( count, static_cast<unsigned int>( m_particles.size() ) );
    for ( unsigned int i = 0u; i < clampedCount; ++i )
    {
        const unsigned int idx = firstUnusedParticle();
        Particle& pt = m_particles[ idx ];
        const float frac = ( clampedCount > 1u )
            ? ( static_cast<float>( i ) / static_cast<float>( clampedCount - 1u ) )
            : 0.5f;
        const float spreadX = dirSign * ( 75.0f + frac * 190.0f ) + ( frac - 0.5f ) * 60.0f;
        const float spreadY = 90.0f + ( 1.0f - std::fabs( frac - 0.5f ) * 1.4f ) * 150.0f;
        const float spd = std::hypot( spreadX, spreadY );

        pt = Particle {};
        pt.Position = { origin.x + ( frac - 0.5f ) * 10.0f, origin.y + 3.0f };
        pt.Velocity = { spreadX, spreadY };
        pt.Dir = ( spd > 1e-4f ) ? glm::vec2( spreadX / spd, spreadY / spd ) : glm::vec2( 1.0f, 0.0f );
        pt.Color = color;
        pt.Life = 0.28f + 0.14f * ( 1.0f - frac );
        pt.MaxLife = pt.Life;
        pt.Length = 11.0f;
        pt.Width = 6.5f;
        pt.FadeRate = 2.5f;
    }
}

void ParticleGenerator::clear()
{
    for ( auto& particle : m_particles )
    {
        particle.Life = 0.f;
    }
    m_lastUsedParticle = 0;
    m_shellAngle = 0.0f;
    m_shedSide = 1.0f;
    m_plasmaStepCount = 0u;
}

unsigned int ParticleGenerator::firstUnusedParticle()
{
    // Search from the last used particle first (usually returns almost instantly), then wrap around.
    const size_t count = m_particles.size();
    if ( count == 0 )
        return 0;
    if ( m_lastUsedParticle >= count )
        m_lastUsedParticle = 0;

    for ( size_t idx = m_lastUsedParticle; idx < count; ++idx )
    {
        if ( m_particles[ idx ].Life <= 0.0f )
        {
            m_lastUsedParticle = idx;
            return static_cast<unsigned int>( idx );
        }
    }
    for ( size_t idx = 0; idx < m_lastUsedParticle; ++idx )
    {
        if ( m_particles[ idx ].Life <= 0.0f )
        {
            m_lastUsedParticle = idx;
            return static_cast<unsigned int>( idx );
        }
    }

    // All particles alive: override the first one (same policy as before).
    m_lastUsedParticle = 0;
    return 0;
}

#pragma once

#include "Common/GlBuffer.hpp"
#include "Common/NonCopyable.hpp"

#include <array>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

// Forward declarations
class Texture2D;
class Shader;

namespace Shapes
{
    class Base;

    // Represents a single oriented particle (plasma sheath/filament/wake or fixed-hue burst)
    struct Particle
    {
        glm::vec2 Position { 0.f, 0.f };
        glm::vec2 Velocity { 0.f, 0.f };
        glm::vec2 Dir { 1.f, 0.f };
        glm::vec4 Color { 1.f, 1.f, 1.f, 1.f };
        float     Life { 0.f };
        float     MaxLife { 1.f };
        float     Length { 10.f };
        float     Width { 10.f };
        float     FadeRate { 2.5f };
        float     CoolOffset { 0.f };
        float     Alpha0 { 1.f };
        float     Intensity { 1.f };
        float     WidthGrowRate { 0.f };
        bool      IsPlasma { false };
        bool      IsWake { false };

        Particle() = default;
    };


    // ParticleGenerator acts as a container for rendering a large number of 
    // particles by repeatedly spawning and updating particles and killing 
    // them after a given amount of time.
    class ParticleGenerator : private NonCopyable
    {
        using basePtr = std::shared_ptr<Base>;
        using texture2DPtr = std::shared_ptr<Texture2D>;
        using shaderPtr = std::shared_ptr<Shader>;

        public:
            ParticleGenerator( unsigned int amount );
            ~ParticleGenerator() = default;

            void resize( const glm::mat4& projection );

            // update all particles
            void update( float dt, const basePtr &object, unsigned int newParticles, glm::vec2 offset = glm::vec2( 0.f, 0.f ) );
            void spawnTrail( const glm::vec2& pos, const glm::vec2& vel, unsigned int newParticles, glm::vec2 offset = glm::vec2( 0.f, 0.f ) );
            // Spawn one 120 Hz step of physical Debye plasma sheath, coronal filaments, and
            // velocity-coupled boundary-layer separation slipstream around a plasma orb.
            void spawnPlasmaOrb( const glm::vec2& center, const glm::vec2& vel, float orbRadius, bool emitWake );
            void stepParticles( float dt );

            // spawn a directional GPU spark burst (e.g. Skill Shot edge flash)
            void spawnBurst( const glm::vec2& origin, float cutDirX, unsigned int count, const glm::vec4& color );

            // render all particles
            void draw();

            // clear all particles
            void clear();

        private:
            // initializes buffer and vertex attributes
            void init();

            // returns the first Particle index that's currently unused e.g. Life <= 0.0f or 0 if no particle is currently inactive
            unsigned int firstUnusedParticle();


            // state
            static constexpr size_t kVboRingSize = 3;
            unsigned short m_amount { 0 };
            std::array<GlBuffer, kVboRingSize> m_VBOs;
            size_t m_vboIdx { 0 };
            size_t m_lastUsedParticle { 0 };
            float m_shellAngle { 0.0f };
            float m_shedSide { 1.0f };
            unsigned int m_plasmaStepCount { 0u };

            struct ParticleVertex
            {
                float x, y, u, v;
                float r, g, b, a;
            };

            int m_attrPos { -1 };
            int m_attrColor { -1 };

            std::vector<Particle> m_particles;
            std::vector<ParticleVertex> m_vertexBuf;

            // render state
            shaderPtr m_shader;
            texture2DPtr m_texture;
    };
}

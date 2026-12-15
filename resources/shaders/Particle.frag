#version 110

varying vec2 TexCoords;
varying vec4 ParticleColor;

uniform sampler2D sprite;

void main()
{
    // Per-particle RGBA already carries the physical plasma recombination spectrum
    // (or protocol burst hue) for additive blending against the chamber background.
    gl_FragColor = texture2D( sprite, TexCoords ) * ParticleColor;
}

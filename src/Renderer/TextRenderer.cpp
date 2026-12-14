// For compilers that support precompilation, includes "wx/wxprec.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <cstring>

#include <GL/glew.h>

#include "Common/defs.h"
#include "Common/Timer.h"
#include "Common/Tools.h"
#include "Renderer/Texture.h"
#include "Renderer/Shader.h"
#include "Renderer/ResourceManager.h"

#include "Shapes/StageDirector.hpp"
#include "TextRenderer.h"

DEFINE_LOCAL_EVENT_TYPE( wxEVT_CHAR_SHOW )


TextRenderer::TextRenderer( wxWindow* parent )
  : m_parent( parent )
{
    m_shader = ResourceManager::LoadShader(
        "resources/shaders/Text.vs",
        "resources/shaders/Text.frag",
        "",
        "text" );

    m_shader->setInteger( "charImage", 0, true );

    s_fontData.at( TextRendererFont::NORMAL ).second = 
        ResourceManager::LoadTexture( "resources/images/Font18.png", "font18" );
    
    s_fontData.at( TextRendererFont::OLD ).second = 
        ResourceManager::LoadTexture( "resources/images/Font.png", "font" );

    m_vertexBuffer.create();
    m_uvBuffer.create();
    m_arcBuffer.create();
    static constexpr std::array<glm::vec2, 4> kUnitQuad {{
        { -1.0f, -1.0f },
        {  1.0f, -1.0f },
        { -1.0f,  1.0f },
        {  1.0f,  1.0f }
    }};
    if ( m_arcBuffer )
    {
        GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_arcBuffer.id() ) );
        GL_CHECK( glBufferData( GL_ARRAY_BUFFER, kUnitQuad.size() * sizeof( glm::vec2 ), kUnitQuad.data(), GL_STATIC_DRAW ) );
        GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );
    }

    if ( m_shader && m_shader->ID != 0 )
    {
        GL_CHECK( m_attrVertex = glGetAttribLocation( m_shader->ID, "vertex" ) );
        GL_CHECK( m_attrUVs = glGetAttribLocation( m_shader->ID, "vertexUV" ) );
    }

    static constexpr const char* kArcVertexSrc =
        "#version 110\n"
        "attribute vec2 vertex;\n"
        "uniform mat4 projection;\n"
        "uniform vec2 uCenter;\n"
        "uniform float uHalfExtent;\n"
        "varying vec2 vLocalPos;\n"
        "void main() {\n"
        "    vLocalPos = vertex * uHalfExtent;\n"
        "    gl_Position = projection * vec4( uCenter + vLocalPos, 0.0, 1.0 );\n"
        "}\n";
    static constexpr const char* kArcFragmentSrc =
        "#version 110\n"
        "varying vec2 vLocalPos;\n"
        "uniform float uRadius;\n"
        "uniform float uThickness;\n"
        "uniform float uProgress;\n"
        "uniform vec4 uBaseColor;\n"
        "uniform vec4 uFillColor;\n"
        "void main() {\n"
        "    const float kPi = 3.14159265;\n"
        "    const float kTwoPi = 6.2831853;\n"
        "    float lenSq = dot( vLocalPos, vLocalPos );\n"
        "    float dist = abs( sqrt( lenSq ) - uRadius );\n"
        "    float halfThick = max( uThickness * 0.5, 0.1 );\n"
        "    float radialAA = 0.5;\n"
        "    float ring = 1.0 - smoothstep( halfThick - radialAA, halfThick + radialAA, dist );\n"
        "    if ( ring <= 0.001 ) {\n"
        "        discard;\n"
        "    }\n"
        "    float fill = 0.0;\n"
        "    if ( uProgress >= 1.0 ) {\n"
        "        fill = 1.0;\n"
        "    } else if ( uProgress > 0.0 && lenSq > 1e-6 ) {\n"
        "        float ang = atan( vLocalPos.x, vLocalPos.y );\n"
        "        if ( ang < 0.0 ) {\n"
        "            ang += kTwoPi;\n"
        "        }\n"
        "        float edge = uProgress * kTwoPi;\n"
        "        float halfSpan = 0.5 * edge;\n"
        "        float delta = ang - halfSpan;\n"
        "        if ( delta > kPi ) {\n"
        "            delta -= kTwoPi;\n"
        "        } else if ( delta < -kPi ) {\n"
        "            delta += kTwoPi;\n"
        "        }\n"
        "        float angDist = abs( delta ) - halfSpan;\n"
        "        float angAA = max( 1.25 / max( uRadius, 1.0 ), 0.001 );\n"
        "        float rawFill = 1.0 - smoothstep( -0.5 * angAA, 0.5 * angAA, angDist );\n"
        "        float startRamp = clamp( edge / angAA, 0.0, 1.0 );\n"
        "        float endRamp = clamp( ( kTwoPi - edge ) / angAA, 0.0, 1.0 );\n"
        "        fill = mix( 1.0, rawFill * startRamp, endRamp );\n"
        "    }\n"
        "    vec4 col = mix( uBaseColor, uFillColor, fill );\n"
        "    gl_FragColor = vec4( col.rgb, col.a * ring );\n"
        "}\n";
    m_arcShader = std::make_shared<Shader>();
    m_arcShader->compile( kArcVertexSrc, kArcFragmentSrc );
    if ( m_arcShader->ID != 0 )
    {
        GLint linked = GL_FALSE;
        GL_CHECK( glGetProgramiv( m_arcShader->ID, GL_LINK_STATUS, &linked ) );
        if ( linked == GL_TRUE )
        {
            GL_CHECK( m_attrArcVertex = glGetAttribLocation( m_arcShader->ID, "vertex" ) );
        }
        else
        {
            GL_CHECK( glDeleteProgram( m_arcShader->ID ) );
            m_arcShader->ID = 0;
        }
    }

    // Minimal GLSL #version 110 fullscreen 1-quad additive EM sensor flash (0 FBOs, ATI HD 3470 safe)
    static constexpr const char* kFlashVertexSrc =
        "#version 110\n"
        "attribute vec2 vertex;\n"
        "void main() {\n"
        "    gl_Position = vec4( vertex, 0.0, 1.0 );\n"
        "}\n";
    static constexpr const char* kFlashFragmentSrc =
        "#version 110\n"
        "uniform vec4 uFlashColor;\n"
        "void main() {\n"
        "    gl_FragColor = vec4( uFlashColor.rgb * uFlashColor.a, 1.0 );\n"
        "}\n";
    m_flashShader = std::make_shared<Shader>();
    m_flashShader->compile( kFlashVertexSrc, kFlashFragmentSrc );
    if ( m_flashShader->ID != 0 )
    {
        GL_CHECK( m_attrFlashVertex = glGetAttribLocation( m_flashShader->ID, "vertex" ) );
    }

    m_timer = std::make_shared<Timer>( false );
}

TextRenderer::~TextRenderer()
{
    cleanup();
}

void TextRenderer::cleanup()
{
    m_vertexBuffer.reset();
    m_uvBuffer.reset();
    m_arcBuffer.reset();
    if ( m_arcShader && m_arcShader->ID != 0 )
    {
        GL_CHECK( glDeleteProgram( m_arcShader->ID ) );
        m_arcShader->ID = 0;
    }
    if ( m_flashShader && m_flashShader->ID != 0 )
    {
        GL_CHECK( glDeleteProgram( m_flashShader->ID ) );
        m_flashShader->ID = 0;
    }
    for ( auto& entry : s_fontData )
        entry.second.second.reset();
}

void TextRenderer::resize( const glm::mat4& projection )
{
    m_shader->setMatrix4( "projection", projection, true );
    if ( m_arcShader && m_arcShader->ID != 0 && m_attrArcVertex >= 0 )
    {
        m_arcShader->setMatrix4( "projection", projection, true );
    }
}

void TextRenderer::switchToFinishState( unsigned short stage, unsigned int incidents )
{
    static const std::map<unsigned short, std::string> s_stageName = {
        { 1, "First"  },
        { 2, "Second" },
        { 3, "Third"  },
        { 4, "Fourth" },
        { 5, "Fifth"  },
        { 6, "Sixth"  },
        { 7, "Seventh"},
        { 8, "Eighth" },
        { 9, "Ninth"  },
    };

    m_state = TextRendererState::FINISHED;
    m_stage = stage;
    m_startLinePosition = 480.f;
    m_row = 0;
    m_col = 0;
    m_delay = 57;

    const auto stageIt = s_stageName.find( m_stage );
    const std::string stageLabel = ( stageIt != s_stageName.end() )
        ? stageIt->second
        : std::to_string( m_stage );

    m_message = {
        "1844/27 DH \"Pretorian\"",
        " ",
        "Test Program " + stageLabel + " Stage Completed Successfully.",
        "The sample demonstrated high penetration and large",
        "aggregate power.",
        "Contour breach incidents recorded: " + std::to_string( incidents ) + ".",
        StageDirector::finishAssessmentLine( m_stage, incidents ),
        "In order to improve the reliability of the product,",
        "additional tests are recommended.",
        "If confirmed, the test program will be restarted",
        "with the current values.",
        " ",
        "Start the next stage ? ( Yes / No )",
        " ",
        ">:"
    };
}

void TextRenderer::switchToHelpState()
{
    m_state = TextRendererState::HELP;
    m_startLinePosition = 596.f;

    m_message = {
        "LABORATORY NO. 8",
        " ",
        "Test stand 2644 - k/17",
        " ",
        "After video channel activated, start item movement",
        "by Launch button [ <Space> key / LMB ].",
        " ",
        "To manipulator control use LEFT / RIGHT lever",
        "or control handle [ <Left> <Right> keys / mouse ].",
        "During active test, handle is locked to chamber.",
        " ",
        "To toggle AI training manipulator, press [ <A> key ].",
        " ",
        "To transfer chamber to stasis and release handle,",
        "press Launch button [ <Space> key ] again.",
        "The item will freeze until resumed.",
        " ",
        "Chamber acoustic resonance feed runs nonstop.",
        "To mute or restore it, press [ <M> key ].",
        " ",
        "To exit press Emergency button [ <Esc> key ].",
        "Press [ <Esc> ] to return from this manual."
    };
}

void TextRenderer::print( const std::string& text, const glm::vec2& pos, const glm::vec2& size, glm::vec3 color )
{
    if ( text.empty() || !m_shader || m_shader->ID == 0 || m_attrVertex < 0 || m_attrUVs < 0 || !m_vertexBuffer || !m_uvBuffer )
        return;

    const auto& fontTex = s_fontData.at( m_fontType ).second;
    if ( !fontTex )
        return;

    const size_t length = text.length();

    // Reuse member buffers to avoid per-call heap allocations
    m_vertices.clear();
    m_UVs.clear();
    m_vertices.reserve( length * 6 );
    m_UVs.reserve( length * 6 );

    const float fontRows = s_fontData.at( m_fontType ).first;
    for ( size_t i = 0; i < length; ++i )
    {
        const glm::vec2 origin { pos.x + static_cast<float>( i ) * size.x, pos.y };
        const glm::vec2 vertexUpLeft    { origin.x,          origin.y + size.y };
        const glm::vec2 vertexUpRight   { origin.x + size.x, origin.y + size.y };
        const glm::vec2 vertexDownRight { origin.x + size.x, origin.y };
        const glm::vec2 vertexDownLeft  { origin.x,          origin.y };

        m_vertices.emplace_back( vertexUpLeft );
        m_vertices.emplace_back( vertexDownLeft );
        m_vertices.emplace_back( vertexUpRight );

        m_vertices.emplace_back( vertexDownRight );
        m_vertices.emplace_back( vertexUpRight );
        m_vertices.emplace_back( vertexDownLeft );

        const unsigned char character = static_cast<unsigned char>( text[ i ] );
        const int glyphColumn = character % 16;
        const int glyphRow = character / 16;
        const float uvX = glyphColumn / 16.f;
        const float uvY = glyphRow / fontRows;

        glm::vec2 uvUpLeft    { uvX, uvY };
        glm::vec2 uvUpRight   { uvX + 1.f / 16.f, uvY };
        glm::vec2 uvDownRight { uvX + 1.f / 16.f, uvY + 1.f / fontRows };
        glm::vec2 uvDownLeft  { uvX, uvY + 1.f / fontRows };

        m_UVs.emplace_back( uvUpLeft );
        m_UVs.emplace_back( uvDownLeft );
        m_UVs.emplace_back( uvUpRight );

        m_UVs.emplace_back( uvDownRight );
        m_UVs.emplace_back( uvUpRight );
        m_UVs.emplace_back( uvDownLeft );
    }

    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_vertexBuffer.id() ) );
    GL_CHECK( glBufferData( GL_ARRAY_BUFFER, m_vertices.size() * sizeof( glm::vec2 ), m_vertices.data(), GL_STREAM_DRAW ) );
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_uvBuffer.id() ) );
    GL_CHECK( glBufferData( GL_ARRAY_BUFFER, m_UVs.size() * sizeof( glm::vec2 ), m_UVs.data(), GL_STREAM_DRAW ) );

    // Bind shader
    m_shader->use();

    // Bind texture
    fontTex->bind();

    // Set text color
    m_shader->setVector3f( "textColor", color );

    // 1rst attribute buffer : vertices
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_vertexBuffer.id() ) );
    GL_CHECK( glVertexAttribPointer( static_cast<GLuint>( m_attrVertex ), 2, GL_FLOAT, GL_FALSE, 0, (void*)nullptr ) );
    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrVertex ) ) );

    // 2nd attribute buffer : UVs
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_uvBuffer.id() ) );
    GL_CHECK( glVertexAttribPointer( static_cast<GLuint>( m_attrUVs ), 2, GL_FLOAT, GL_FALSE, 0, (void*)nullptr ) );
    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrUVs ) ) );

    // Draw call
    GL_CHECK( glDrawArrays( GL_TRIANGLES, 0, static_cast<GLsizei>( m_vertices.size() ) ) );

    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrVertex ) ) );
    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrUVs ) ) );
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );
}

void TextRenderer::drawProgressArc( const glm::vec2& center, float radius, float thickness, float progress, const glm::vec4& baseColor, const glm::vec4& fillColor )
{
    if ( !m_arcShader || m_arcShader->ID == 0 || m_attrArcVertex < 0 || !m_arcBuffer )
        return;

    if ( !std::isfinite( center.x ) || !std::isfinite( center.y ) ||
         !std::isfinite( radius ) || !std::isfinite( thickness ) ||
         !std::isfinite( progress ) ||
         radius <= 0.0f || thickness <= 0.0f )
        return;

    const float clamped = std::clamp( progress, 0.0f, 1.0f );
    const float halfExtent = radius + thickness * 0.5f + 2.0f;

    m_arcShader->use();
    m_arcShader->setVector2f( "uCenter", center );
    m_arcShader->setFloat( "uHalfExtent", halfExtent );
    m_arcShader->setFloat( "uRadius", radius );
    m_arcShader->setFloat( "uThickness", thickness );
    m_arcShader->setFloat( "uProgress", clamped );
    m_arcShader->setVector4f( "uBaseColor", baseColor );
    m_arcShader->setVector4f( "uFillColor", fillColor );

    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_arcBuffer.id() ) );
    GL_CHECK( glVertexAttribPointer( static_cast<GLuint>( m_attrArcVertex ), 2, GL_FLOAT, GL_FALSE, 0, nullptr ) );
    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrArcVertex ) ) );
    GL_CHECK( glDrawArrays( GL_TRIANGLE_STRIP, 0, 4 ) );
    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrArcVertex ) ) );
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );
}

void TextRenderer::drawSensorFlash( const glm::vec3& color, float intensity )
{
    if ( !m_flashShader || m_flashShader->ID == 0 || m_attrFlashVertex < 0 || !m_arcBuffer )
        return;

    if ( !std::isfinite( intensity ) || intensity <= 0.001f ||
         !std::isfinite( color.r ) || !std::isfinite( color.g ) || !std::isfinite( color.b ) )
        return;

    const float clamped = std::clamp( intensity, 0.0f, 1.0f );

    GL_CHECK( glBlendFunc( GL_ONE, GL_ONE ) );

    m_flashShader->use();
    m_flashShader->setVector4f( "uFlashColor", glm::vec4( color, clamped ) );

    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, m_arcBuffer.id() ) );
    GL_CHECK( glVertexAttribPointer( static_cast<GLuint>( m_attrFlashVertex ), 2, GL_FLOAT, GL_FALSE, 0, nullptr ) );
    GL_CHECK( glEnableVertexAttribArray( static_cast<GLuint>( m_attrFlashVertex ) ) );
    GL_CHECK( glDrawArrays( GL_TRIANGLE_STRIP, 0, 4 ) );
    GL_CHECK( glDisableVertexAttribArray( static_cast<GLuint>( m_attrFlashVertex ) ) );
    GL_CHECK( glBindBuffer( GL_ARRAY_BUFFER, 0 ) );

    GL_CHECK( glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA ) );
}

void TextRenderer::renderFinishMessage()
{
    constexpr unsigned char lineHeight = 22;
    constexpr glm::vec2 charSize = { 11.f, 15.25f };
    const glm::vec2 beginPos = { 35.f, m_startLinePosition };

    if ( m_message.empty() )
        return;

    unsigned short countRow = 0;
    for ( ; countRow < m_row && countRow < m_message.size(); ++countRow )
        print( m_message[ countRow ], { beginPos.x, beginPos.y - lineHeight * static_cast<float>( countRow ) }, charSize );

    if ( m_row >= m_message.size() || m_delay == 500 )
    {
        const auto elapsedTime = m_timer->getElapsedTimeInMilliSec();
        if ( elapsedTime < 500 )
            return;

        // Blinking cursor after the last printed row (none while row 0 is still unprinted).
        if ( countRow > 0 )
        {
            --countRow;
            print( "\x60", { beginPos.x + static_cast<float>( m_message[ countRow ].length() ) * charSize.x, beginPos.y - lineHeight * static_cast<float>( countRow ) }, charSize );
        }

        if ( elapsedTime >= 1000 )
        {
            m_delay = 57;
            m_timer->start();
        }

        return;
    }

    print( m_message[ countRow ].substr( 0, m_col ) + '\x60', { beginPos.x, beginPos.y - lineHeight * static_cast<float>( m_row ) }, charSize );

    if ( m_timer->getElapsedTimeInMilliSec() >= m_delay )
    {
        m_timer->stop();

        // Queued (not processed synchronously) so the char sound never runs inside the GL frame.
        if ( m_col++ && m_parent )
            m_parent->GetEventHandler()->QueueEvent( new wxCommandEvent( wxEVT_CHAR_SHOW ) );

        if ( m_col < m_message[ m_row ].length() )
        {
            m_timer->start();
            return;
        }

        m_col = 0;
        // The next row is drawn on the next frame (no recursive call: no double alpha overdraw).
        if ( ++m_row < m_message.size() )
        {
            if ( !m_message[ m_row - 1 ].empty() &&
                 ( m_message[ m_row - 1 ].back() == '.' || m_message[ m_row - 1 ].back() == '\"' ) )
                m_delay = 500;
        }

        m_timer->start();
    }
}

void TextRenderer::renderHelp()
{
    constexpr unsigned char lineHeight = 22;
    constexpr glm::vec2 charSize = { 11.f, 15.25f };
    const glm::vec2 beginPos = { 35.f, m_startLinePosition };

    unsigned int i = 0;
    for ( ; i < m_message.size(); ++i )
        print( m_message.at( i ), { beginPos.x, beginPos.y - static_cast<float>( i ) * lineHeight }, charSize );
}

void TextRenderer::renderFrame()
{
    switch ( m_state )
    {
        case TextRendererState::FINISHED :
            renderFinishMessage();
            break;

        case TextRendererState::HELP :
            renderHelp();
            break;
    }
}

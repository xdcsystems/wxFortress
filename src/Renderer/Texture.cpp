// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <GL/glew.h>

#include "Common/Tools.h"
#include "Texture.h"


Texture2D::Texture2D()
    : ID( 0 )
    , Width( -1 )
    , Height( -1 )
    , Wrap_S( GL_CLAMP_TO_EDGE )
    , Wrap_T( GL_CLAMP_TO_EDGE )
    , Filter_Min( GL_LINEAR )
    , Filter_Max( GL_LINEAR )
{
    GL_CHECK( glGenTextures( 1, &ID ) );
}

void Texture2D::generate( const wxImage &image )
{
    if ( !image.IsOk() || image.GetWidth() <= 0 || image.GetHeight() <= 0 || !image.GetData() )
        return;

    Width = image.GetWidth();
    Height = image.GetHeight();

    // create Texture
    GL_CHECK( glActiveTexture( GL_TEXTURE0  ) );
    GL_CHECK( glBindTexture( GL_TEXTURE_2D, ID ) );

    GLubyte* alphaData = image.GetAlpha();
    const bool hasAlfa = ( alphaData != nullptr );

    // Tightly scope GL_UNPACK_ALIGNMENT save/restore around glTexImage2D below.

    const int bytesPerPixel = hasAlfa ? 4 : 3;
    GLubyte* bitmapData = image.GetData();

    // note: must make a local copy before passing the data to OpenGL, as GetData() returns RGB 
    // and we want the Alpha channel if it's present. Additionally OpenGL seems to interpret the 
    // data upside-down so we need to compensate for that.
    const int imageSize = Width * Height * bytesPerPixel;
    std::vector<GLubyte> imageData( imageSize, 0 );

    const int revValue = Height - 1;
    int xIndex = 0;
    int xRevIndex = 0;

    for ( int y = 0; y < Height; ++y )
    {
        for ( int x = 0; x < Width; ++x )
        {
            xIndex = ( x + y * Width ) * bytesPerPixel;
            xRevIndex = x + ( revValue - y ) * Width;

            memcpy( &imageData[ xIndex ], &bitmapData[ xRevIndex * 3 ], 3 * sizeof( GLubyte ) );

            //imageData[ xIndex      ] = bitmapData[ xRevIndex * 3 ];
            //imageData[ xIndex + 1 ] = bitmapData[ xRevIndex * 3 + 1 ];
            //imageData[ xIndex + 2 ] = bitmapData[ xRevIndex * 3 + 2 ];

            if ( hasAlfa )
            {
                imageData[ xIndex + 3 ] = alphaData[ xRevIndex ];
            }
        }
    }

    // if only one texture
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0 ) );
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 ) );

    // set Texture wrap and filter modes
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, Filter_Min ) );
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, Filter_Max ) );
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, Wrap_S ) );
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, Wrap_T ) );
    /*GL_CHECK(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR ) );
    GL_CHECK( glTexParameteri( GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE ) );*/

    GLint prevUnpackAlign = 4;
    GL_CHECK( glGetIntegerv( GL_UNPACK_ALIGNMENT, &prevUnpackAlign ) );
    GL_CHECK( glPixelStorei( GL_UNPACK_ALIGNMENT, hasAlfa ? 4 : 1 ) );

    // if yes, everything is fine
    GL_CHECK( glTexImage2D( GL_TEXTURE_2D,
        0,
        hasAlfa ? GL_RGBA8 : GL_RGB8,
        Width,
        Height,
        0,
        hasAlfa ? GL_RGBA : GL_RGB,
        GL_UNSIGNED_BYTE,
        imageData.data() ) );

    GL_CHECK( glPixelStorei( GL_UNPACK_ALIGNMENT, prevUnpackAlign ) );

    // unbind texture
    GL_CHECK( glBindTexture( GL_TEXTURE_2D, 0 ) );
}

void Texture2D::bind() const
{
    GL_CHECK( glActiveTexture( GL_TEXTURE0 ) );
    GL_CHECK( glBindTexture( GL_TEXTURE_2D, ID ) );
}
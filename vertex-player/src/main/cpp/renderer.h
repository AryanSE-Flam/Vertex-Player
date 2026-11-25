#ifndef VERTEX_RENDERER_H
#define VERTEX_RENDERER_H

#include <stdbool.h>
#include <stdint.h>

// Draws the decoder's frames with sokol_gfx.
//
// MediaCodec writes into a SurfaceTexture, whose texture is an "external" OpenGL texture
// (GL_TEXTURE_EXTERNAL_OES). sokol has no external texture type, so the renderer:
//   - creates the texture name itself and injects it with sg_image_desc.gl_textures and
//     gl_texture_target = GL_TEXTURE_EXTERNAL_OES;
//   - injects its own OpenGL sampler with sg_sampler_desc.gl_sampler, because sokol's
//     samplers always use a mipmap minification filter, which external textures forbid;
//   - uses a hand-written ES 3.00 shader with samplerExternalOES;
//   - calls sg_reset_state_cache() after SurfaceTexture.updateTexImage(), which binds the
//     texture behind sokol's back (the header asks for this after any raw GL call).

// Sets up sokol and the drawing objects on the current GL context. Returns the external
// texture name for the SurfaceTexture, or 0 on failure (already logged).
uint32_t renderer_init(void);
void renderer_shutdown(void);
bool renderer_is_ready(void);

void renderer_resize(int width, int height);

typedef struct renderer_frame {
    bool has_picture;           // false until the first decoded frame has been latched
    const float *tex_matrix;    // SurfaceTexture.getTransformMatrix, column-major 4x4
    int picture_width;          // visible size of the whole coded frame
    int picture_height;
    bool has_alpha;             // stacked colour (top half) over alpha matte (bottom half)
    bool quad;                  // 2x2 grid of variants; variant 0 (top-left) is drawn
} renderer_frame;

void renderer_draw(const renderer_frame *frame);

// What setup found, for the one-line device summary (see jni_bridge.c).
typedef struct renderer_status {
    bool init_called;
    bool essl3_external;        // GL_OES_EGL_image_external_essl3 in GL_EXTENSIONS
    bool sokol_setup_ok;
    int image_state;            // sg_resource_state values; 2 = valid, 3 = failed
    int view_state;
    int sampler_state;
    int shader_state;           // failed means the shader did not compile or link
    int pipeline_state;
    int sokol_errors;           // sokol log lines at error or panic level (validation included)
    int sokol_warnings;
    const char *gl_renderer;
} renderer_status;

const renderer_status *renderer_get_status(void);

#endif // VERTEX_RENDERER_H

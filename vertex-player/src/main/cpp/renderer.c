#include "renderer.h"
#include "vertex_log.h"

#define SOKOL_GLES3
#include "sokol/sokol_gfx.h"
#include "sokol/sokol_log.h"

#include <GLES3/gl3.h>
#include <string.h>

#ifndef GL_TEXTURE_EXTERNAL_OES
#define GL_TEXTURE_EXTERNAL_OES 0x8D65 // from GLES2/gl2ext.h
#endif

// Full-view quad from gl_VertexID (triangle strip of 4), scaled to keep the picture's
// aspect ratio. `uv` is in picture space: (0,0) is the top-left of the visible picture.
// vs_cell crops one variant out of a quadrant-packed frame, as the web player's uCell:
// uv * cell.xy + cell.zw, normalised to the colour part of the picture.
static const char *VS_SRC =
    "#version 300 es\n"
    "uniform vec4 vs_rect;\n" // xy: scale of the quad in clip space
    "uniform vec4 vs_cell;\n"
    "out vec2 uv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));\n"
    "    uv = vec2(p.x, 1.0 - p.y) * vs_cell.xy + vs_cell.zw;\n"
    "    gl_Position = vec4((p * 2.0 - 1.0) * vs_rect.xy, 0.0, 1.0);\n"
    "}\n";

// The colour/matte split happens in picture space first; only then is each coordinate
// mapped through the SurfaceTexture matrix. Doing it the other way round would let the
// matrix's vertical flip swap the halves. Each half is clamped half a texel inside its
// own edges so bilinear filtering never mixes colour rows with matte rows.
// Output is premultiplied (colour * alpha). The web player outputs straight colour into a
// premultiplied canvas, which vertex-core-c3 and I treat as a web bug, not a behaviour.
static const char *FS_SRC =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex;\n"
    "uniform mat4 fs_tex_matrix;\n"
    "uniform vec4 fs_params;\n" // x: has alpha (0 or 1), y: half a texel of picture height
    "in vec2 uv;\n"
    "out vec4 frag_color;\n"
    "vec4 sample_picture(vec2 p) {\n"
    "    vec2 st = vec2(p.x, 1.0 - p.y);\n" // SurfaceTexture coordinates have t up
    "    return texture(tex, (fs_tex_matrix * vec4(st, 0.0, 1.0)).xy);\n"
    "}\n"
    "void main() {\n"
    "    if (fs_params.x > 0.5) {\n"
    "        float ht = fs_params.y;\n"
    "        float vc = clamp(uv.y * 0.5, ht, 0.5 - ht);\n"
    "        float va = clamp(0.5 + uv.y * 0.5, 0.5 + ht, 1.0 - ht);\n"
    "        vec3 colour = sample_picture(vec2(uv.x, vc)).rgb;\n"
    "        float alpha = sample_picture(vec2(uv.x, va)).r;\n"
    "        frag_color = vec4(colour * alpha, alpha);\n"
    "    } else {\n"
    "        frag_color = vec4(sample_picture(uv).rgb, 1.0);\n"
    "    }\n"
    "}\n";

typedef struct vs_uniforms {
    float rect[4];
    float cell[4];
} vs_uniforms;

typedef struct fs_uniforms {
    float tex_matrix[16];
    float params[4];
} fs_uniforms;

static struct {
    bool ready;
    GLuint gl_texture;
    GLuint gl_sampler;
    sg_image image;
    sg_view view;
    sg_sampler sampler;
    sg_shader shader;
    sg_pipeline pipeline;
    int width;
    int height;
} g_renderer;

static renderer_status g_status;

// Counts sokol's error and warning lines (validation failures arrive here too), then
// hands every line to sokol's own logcat logger.
static void count_and_log(const char *tag, uint32_t log_level, uint32_t log_item_id, const char *message,
                          uint32_t line_nr, const char *filename, void *user_data) {
    if (log_level <= 1) g_status.sokol_errors++;
    else if (log_level == 2) g_status.sokol_warnings++;
    slog_func(tag, log_level, log_item_id, message, line_nr, filename, user_data);
}

const renderer_status *renderer_get_status(void) {
    return &g_status;
}

static bool has_extension(const char *name) {
    const char *all = (const char *)glGetString(GL_EXTENSIONS);
    if (!all) return false;
    size_t n = strlen(name);
    for (const char *p = strstr(all, name); p; p = strstr(p + 1, name)) {
        if ((p == all || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) return true;
    }
    return false;
}

uint32_t renderer_init(void) {
    if (sg_isvalid()) {
        // A second init means GLSurfaceView created a new GL context, so every object
        // from the old one is gone. Drop sokol's records of them and start again.
        LOGW("renderer: GL context was recreated; rebuilding all GPU objects");
        sg_shutdown();
        memset(&g_renderer, 0, sizeof(g_renderer));
    }

    memset(&g_status, 0, sizeof(g_status));
    g_status.init_called = true;
    g_status.gl_renderer = (const char *)glGetString(GL_RENDERER);
    LOGI("renderer: GL_VERSION=%s GL_RENDERER=%s GL_VENDOR=%s",
         (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER),
         (const char *)glGetString(GL_VENDOR));
    bool essl3_external = has_extension("GL_OES_EGL_image_external_essl3");
    g_status.essl3_external = essl3_external;
    LOGI("renderer: GL_OES_EGL_image_external_essl3 %s", essl3_external ? "present" : "MISSING");
    if (!essl3_external) {
        LOGE("renderer: this GPU driver cannot sample external textures from ES 3.00 shaders; "
             "video cannot be drawn");
        return 0;
    }

    sg_setup(&(sg_desc){
        .environment.defaults = {
            .color_format = SG_PIXELFORMAT_RGBA8,
            .depth_format = SG_PIXELFORMAT_NONE,
            .sample_count = 1,
        },
        .logger.func = count_and_log,
    });
    if (!sg_isvalid()) {
        LOGE("renderer: sg_setup failed");
        return 0;
    }
    g_status.sokol_setup_ok = true;

    // External texture: OpenGL defaults are already LINEAR and CLAMP_TO_EDGE for this target.
    glGenTextures(1, &g_renderer.gl_texture);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g_renderer.gl_texture);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);

    // Own sampler object: plain LINEAR, no mipmaps, which external textures require.
    glGenSamplers(1, &g_renderer.gl_sampler);
    glSamplerParameteri(g_renderer.gl_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(g_renderer.gl_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(g_renderer.gl_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(g_renderer.gl_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLenum gl_err = glGetError();
    if (gl_err != GL_NO_ERROR) {
        LOGE("renderer: creating the external texture or sampler failed, glGetError=0x%x", gl_err);
        return 0;
    }
    sg_reset_state_cache();

    // The size here is only bookkeeping for sokol; the real size comes from the decoder.
    g_renderer.image = sg_make_image(&(sg_image_desc){
        .type = SG_IMAGETYPE_2D,
        .width = 1,
        .height = 1,
        .pixel_format = SG_PIXELFORMAT_RGBA8,
        .gl_textures[0] = g_renderer.gl_texture,
        .gl_texture_target = GL_TEXTURE_EXTERNAL_OES,
        .label = "decoder-external-texture",
    });
    g_renderer.view = sg_make_view(&(sg_view_desc){
        .texture.image = g_renderer.image,
        .label = "decoder-external-view",
    });
    g_renderer.sampler = sg_make_sampler(&(sg_sampler_desc){
        .min_filter = SG_FILTER_LINEAR,
        .mag_filter = SG_FILTER_LINEAR,
        .wrap_u = SG_WRAP_CLAMP_TO_EDGE,
        .wrap_v = SG_WRAP_CLAMP_TO_EDGE,
        .gl_sampler = g_renderer.gl_sampler,
        .label = "decoder-external-sampler",
    });
    g_renderer.shader = sg_make_shader(&(sg_shader_desc){
        .vertex_func.source = VS_SRC,
        .fragment_func.source = FS_SRC,
        .uniform_blocks[0] = {
            .stage = SG_SHADERSTAGE_VERTEX,
            .size = sizeof(vs_uniforms),
            .glsl_uniforms = {
                [0] = {.type = SG_UNIFORMTYPE_FLOAT4, .glsl_name = "vs_rect"},
                [1] = {.type = SG_UNIFORMTYPE_FLOAT4, .glsl_name = "vs_cell"},
            },
        },
        .uniform_blocks[1] = {
            .stage = SG_SHADERSTAGE_FRAGMENT,
            .size = sizeof(fs_uniforms),
            .glsl_uniforms = {
                [0] = {.type = SG_UNIFORMTYPE_MAT4, .glsl_name = "fs_tex_matrix"},
                [1] = {.type = SG_UNIFORMTYPE_FLOAT4, .glsl_name = "fs_params"},
            },
        },
        .views[0].texture = {
            .stage = SG_SHADERSTAGE_FRAGMENT,
            .image_type = SG_IMAGETYPE_2D,
            .sample_type = SG_IMAGESAMPLETYPE_FLOAT,
        },
        .samplers[0] = {.stage = SG_SHADERSTAGE_FRAGMENT, .sampler_type = SG_SAMPLERTYPE_FILTERING},
        .texture_sampler_pairs[0] = {
            .stage = SG_SHADERSTAGE_FRAGMENT,
            .view_slot = 0,
            .sampler_slot = 0,
            .glsl_name = "tex",
        },
        .label = "video-shader",
    });
    g_renderer.pipeline = sg_make_pipeline(&(sg_pipeline_desc){
        .shader = g_renderer.shader,
        .primitive_type = SG_PRIMITIVETYPE_TRIANGLE_STRIP,
        .label = "video-pipeline",
    });

    sg_resource_state states[5] = {
        sg_query_image_state(g_renderer.image),
        sg_query_view_state(g_renderer.view),
        sg_query_sampler_state(g_renderer.sampler),
        sg_query_shader_state(g_renderer.shader),
        sg_query_pipeline_state(g_renderer.pipeline),
    };
    g_status.image_state = (int)states[0];
    g_status.view_state = (int)states[1];
    g_status.sampler_state = (int)states[2];
    g_status.shader_state = (int)states[3];
    g_status.pipeline_state = (int)states[4];
    const char *names[5] = {"image", "view", "sampler", "shader", "pipeline"};
    for (int i = 0; i < 5; i++) {
        if (states[i] != SG_RESOURCESTATE_VALID) {
            LOGE("renderer: sokol %s is not valid (state %d); see the sokol log lines above",
                 names[i], (int)states[i]);
            return 0;
        }
    }

    g_renderer.ready = true;
    LOGI("renderer: ready, external texture name %u, sampler %u", g_renderer.gl_texture, g_renderer.gl_sampler);
    return g_renderer.gl_texture;
}

void renderer_shutdown(void) {
    if (!sg_isvalid()) return;
    sg_shutdown(); // deletes the injected objects' sokol records, not the GL names
    if (g_renderer.gl_sampler) glDeleteSamplers(1, &g_renderer.gl_sampler);
    if (g_renderer.gl_texture) glDeleteTextures(1, &g_renderer.gl_texture);
    memset(&g_renderer, 0, sizeof(g_renderer));
}

bool renderer_is_ready(void) {
    return g_renderer.ready;
}

void renderer_resize(int width, int height) {
    g_renderer.width = width;
    g_renderer.height = height;
}

void renderer_draw(const renderer_frame *frame) {
    if (!g_renderer.ready || g_renderer.width <= 0 || g_renderer.height <= 0) return;

    // SurfaceTexture.updateTexImage() ran just before this call and changed GL bindings.
    sg_reset_state_cache();

    sg_begin_pass(&(sg_pass){
        .action.colors[0] = {.load_action = SG_LOADACTION_CLEAR, .clear_value = {0.0f, 0.0f, 0.0f, 1.0f}},
        .swapchain = {
            .width = g_renderer.width,
            .height = g_renderer.height,
            .sample_count = 1,
            .color_format = SG_PIXELFORMAT_RGBA8,
            .depth_format = SG_PIXELFORMAT_NONE,
            .gl.framebuffer = 0,
        },
    });

    if (frame->has_picture && frame->picture_width > 0 && frame->picture_height > 0) {
        float grid_w = (float)frame->picture_width;
        float grid_h = frame->has_alpha ? frame->picture_height * 0.5f : (float)frame->picture_height;
        int cells = frame->quad ? 2 : 1;
        float cell_w = grid_w / cells, cell_h = grid_h / cells;
        float picture_aspect = cell_w / cell_h;
        float view_aspect = (float)g_renderer.width / (float)g_renderer.height;
        vs_uniforms vs = {.rect = {1.0f, 1.0f, 0.0f, 0.0f}, .cell = {1.0f, 1.0f, 0.0f, 0.0f}};
        if (frame->quad) {
            // Variant 0 (top-left cell), inset half a texel so filtering never reaches the
            // neighbouring variant: the web player's updateCellUV with G = 0.5.
            const float g = 0.5f;
            vs.cell[0] = (cell_w - 2.0f * g) / grid_w;
            vs.cell[1] = (cell_h - 2.0f * g) / grid_h;
            vs.cell[2] = g / grid_w;
            vs.cell[3] = g / grid_h;
        }
        if (picture_aspect > view_aspect) {
            vs.rect[1] = view_aspect / picture_aspect;
        } else {
            vs.rect[0] = picture_aspect / view_aspect;
        }
        fs_uniforms fs;
        memcpy(fs.tex_matrix, frame->tex_matrix, sizeof(fs.tex_matrix));
        fs.params[0] = frame->has_alpha ? 1.0f : 0.0f;
        fs.params[1] = 0.5f / (float)frame->picture_height;
        fs.params[2] = 0.0f;
        fs.params[3] = 0.0f;

        sg_apply_pipeline(g_renderer.pipeline);
        sg_apply_bindings(&(sg_bindings){
            .views[0] = g_renderer.view,
            .samplers[0] = g_renderer.sampler,
        });
        sg_apply_uniforms(0, &SG_RANGE(vs));
        sg_apply_uniforms(1, &SG_RANGE(fs));
        sg_draw(0, 4, 1);
    }

    sg_end_pass();
    sg_commit();
}

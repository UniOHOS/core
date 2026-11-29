/* SPDX-License-Identifier: Apache-2.0
 * uniohos_renderer_gles.c - Pure C11 OpenGL ES 3.0 renderer via dynamic loader.
 */
#include "uniohos_renderer_gles.h"
#include "uniohos_shader.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef int            GLint;
typedef int            GLsizei;
typedef unsigned int   GLuint;
typedef float          GLfloat;
typedef char           GLchar;

#define GL_FALSE                  0
#define GL_TRUE                   1
#define GL_TRIANGLES              0x0004
#define GL_SRC_ALPHA              0x0302
#define GL_ONE_MINUS_SRC_ALPHA    0x0303
#define GL_BLEND                  0x0BE2
#define GL_DEPTH_TEST             0x0B71
#define GL_CULL_FACE              0x0B44
#define GL_UNPACK_ALIGNMENT       0x0CF5
#define GL_TEXTURE_2D             0x0DE1
#define GL_UNSIGNED_BYTE          0x1401
#define GL_RED                    0x1903
#define GL_R8                     0x8229
#define GL_LINEAR                 0x2601
#define GL_TEXTURE_MAG_FILTER     0x2800
#define GL_TEXTURE_MIN_FILTER     0x2801
#define GL_TEXTURE_WRAP_S         0x2802
#define GL_TEXTURE_WRAP_T         0x2803
#define GL_CLAMP_TO_EDGE          0x812F
#define GL_TEXTURE0               0x84C0
#define GL_COLOR_BUFFER_BIT       0x00004000
#define GL_FRAGMENT_SHADER        0x8B30
#define GL_VERTEX_SHADER          0x8B31
#define GL_COMPILE_STATUS         0x8B81
#define GL_LINK_STATUS            0x8B82

typedef struct {
    GLuint (*CreateShader)(GLenum type);
    void   (*ShaderSource)(GLuint shader, GLsizei count, const GLchar *const *str, const GLint *len);
    void   (*CompileShader)(GLuint shader);
    void   (*GetShaderiv)(GLuint shader, GLenum pname, GLint *params);
    void   (*GetShaderInfoLog)(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *infoLog);
    void   (*DeleteShader)(GLuint shader);
    GLuint (*CreateProgram)(void);
    void   (*AttachShader)(GLuint prog, GLuint shader);
    void   (*LinkProgram)(GLuint prog);
    void   (*GetProgramiv)(GLuint prog, GLenum pname, GLint *params);
    void   (*GetProgramInfoLog)(GLuint prog, GLsizei bufSize, GLsizei *length, GLchar *infoLog);
    void   (*DeleteProgram)(GLuint prog);
    void   (*UseProgram)(GLuint prog);
    GLint  (*GetUniformLocation)(GLuint prog, const GLchar *name);
    void   (*Uniform1i)(GLint loc, GLint v0);
    void   (*Uniform1f)(GLint loc, GLfloat v0);
    void   (*Uniform2f)(GLint loc, GLfloat v0, GLfloat v1);
    void   (*Uniform3fv)(GLint loc, GLsizei count, const GLfloat *value);
    void   (*Uniform4f)(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
    void   (*GenVertexArrays)(GLsizei n, GLuint *arrays);
    void   (*BindVertexArray)(GLuint array);
    void   (*DeleteVertexArrays)(GLsizei n, const GLuint *arrays);
    void   (*GenTextures)(GLsizei n, GLuint *textures);
    void   (*BindTexture)(GLenum target, GLuint texture);
    void   (*DeleteTextures)(GLsizei n, const GLuint *textures);
    void   (*ActiveTexture)(GLenum texture);
    void   (*PixelStorei)(GLenum pname, GLint param);
    void   (*TexParameteri)(GLenum target, GLenum pname, GLint param);
    void   (*TexImage2D)(GLenum target, GLint level, GLint internalformat, GLsizei width,
                         GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels);
    void   (*Viewport)(GLint x, GLint y, GLsizei width, GLsizei height);
    void   (*ClearColor)(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    void   (*Clear)(GLbitfield mask);
    void   (*Enable)(GLenum cap);
    void   (*Disable)(GLenum cap);
    void   (*BlendFunc)(GLenum sfactor, GLenum dfactor);
    void   (*DrawArrays)(GLenum mode, GLint first, GLsizei count);
} gl_api_t;

struct uniohos_gles_renderer {
    gl_api_t gl;
    GLuint   vao;
    GLuint   prog_emblem;
    GLuint   prog_wordmark;
    GLuint   tex_wordmark;

    /* Emblem uniform locations */
    GLint u_res, u_scale, u_px;
    GLint u_ringCenter, u_ringRadius, u_ringHW, u_ringAlpha, u_ringBlur;
    GLint u_yBot, u_midHalfLen, u_midHW, u_bendAlpha, u_midAlpha, u_blueBlur;
    GLint u_sideDist, u_sideHalfLen, u_sideStretch, u_sideHW, u_sideAlpha;
    GLint u_smoothK, u_colorUnify, u_rippleAmp;
    GLint u_colLeft, u_colMid, u_colRight, u_colFinal;
    GLint u_glowGain, u_rangeScale, u_breath;
    GLint u_demoId, u_flashAmp, u_flashProg;
    GLint u_fluidTime, u_fluidAmp, u_causticOpt;

    /* Wordmark uniform locations */
    GLint w_ndcRect, w_uvRect, w_atlas, w_spreadUpm, w_pxUpm, w_blurUpm, w_alpha;
};

static int load_gl_api(uniohos_gl_loader_fn loader, void *user, gl_api_t *api,
                       char *err_buf, uint32_t err_cap)
{
#define LOAD_GL(field, sym) do { \
    void *p_ = loader((sym), user); \
    if (!p_) { \
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "missing GL sym: %s", (sym)); \
        return -1; \
    } \
    memcpy(&api->field, &p_, sizeof(p_)); \
} while (0)

    LOAD_GL(CreateShader,       "glCreateShader");
    LOAD_GL(ShaderSource,       "glShaderSource");
    LOAD_GL(CompileShader,      "glCompileShader");
    LOAD_GL(GetShaderiv,        "glGetShaderiv");
    LOAD_GL(GetShaderInfoLog,   "glGetShaderInfoLog");
    LOAD_GL(DeleteShader,       "glDeleteShader");
    LOAD_GL(CreateProgram,      "glCreateProgram");
    LOAD_GL(AttachShader,       "glAttachShader");
    LOAD_GL(LinkProgram,        "glLinkProgram");
    LOAD_GL(GetProgramiv,       "glGetProgramiv");
    LOAD_GL(GetProgramInfoLog,  "glGetProgramInfoLog");
    LOAD_GL(DeleteProgram,      "glDeleteProgram");
    LOAD_GL(UseProgram,         "glUseProgram");
    LOAD_GL(GetUniformLocation, "glGetUniformLocation");
    LOAD_GL(Uniform1i,          "glUniform1i");
    LOAD_GL(Uniform1f,          "glUniform1f");
    LOAD_GL(Uniform2f,          "glUniform2f");
    LOAD_GL(Uniform3fv,         "glUniform3fv");
    LOAD_GL(Uniform4f,          "glUniform4f");
    LOAD_GL(GenVertexArrays,    "glGenVertexArrays");
    LOAD_GL(BindVertexArray,    "glBindVertexArray");
    LOAD_GL(DeleteVertexArrays, "glDeleteVertexArrays");
    LOAD_GL(GenTextures,        "glGenTextures");
    LOAD_GL(BindTexture,        "glBindTexture");
    LOAD_GL(DeleteTextures,     "glDeleteTextures");
    LOAD_GL(ActiveTexture,      "glActiveTexture");
    LOAD_GL(PixelStorei,        "glPixelStorei");
    LOAD_GL(TexParameteri,      "glTexParameteri");
    LOAD_GL(TexImage2D,         "glTexImage2D");
    LOAD_GL(Viewport,           "glViewport");
    LOAD_GL(ClearColor,         "glClearColor");
    LOAD_GL(Clear,              "glClear");
    LOAD_GL(Enable,             "glEnable");
    LOAD_GL(Disable,            "glDisable");
    LOAD_GL(BlendFunc,          "glBlendFunc");
    LOAD_GL(DrawArrays,         "glDrawArrays");
#undef LOAD_GL
    return 0;
}

static GLuint compile_shader(const gl_api_t *gl, GLenum type, const char *src,
                             char *err_buf, uint32_t err_cap)
{
    GLuint sh = gl->CreateShader(type);
    if (!sh) return 0;
    gl->ShaderSource(sh, 1, &src, NULL);
    gl->CompileShader(sh);
    GLint ok = 0;
    gl->GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        GLsizei n = 0;
        memset(log, 0, sizeof(log));
        gl->GetShaderInfoLog(sh, (GLsizei)(sizeof(log) - 1u), &n, log);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "shader compile fail: %s", log);
        gl->DeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint link_program(const gl_api_t *gl, const char *vs_src, const char *fs_src,
                           char *err_buf, uint32_t err_cap)
{
    GLuint vs = compile_shader(gl, GL_VERTEX_SHADER, vs_src, err_buf, err_cap);
    if (!vs) return 0;
    GLuint fs = compile_shader(gl, GL_FRAGMENT_SHADER, fs_src, err_buf, err_cap);
    if (!fs) {
        gl->DeleteShader(vs);
        return 0;
    }
    GLuint prog = gl->CreateProgram();
    if (!prog) {
        gl->DeleteShader(vs);
        gl->DeleteShader(fs);
        return 0;
    }
    gl->AttachShader(prog, vs);
    gl->AttachShader(prog, fs);
    gl->LinkProgram(prog);
    gl->DeleteShader(vs);
    gl->DeleteShader(fs);

    GLint ok = 0;
    gl->GetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        GLsizei n = 0;
        memset(log, 0, sizeof(log));
        gl->GetProgramInfoLog(prog, (GLsizei)(sizeof(log) - 1u), &n, log);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "program link fail: %s", log);
        gl->DeleteProgram(prog);
        return 0;
    }
    return prog;
}

uniohos_gles_renderer_t *uniohos_gles_create(uniohos_gl_loader_fn loader,
                                             void *loader_user,
                                             const uniohos_wordmark_atlas_t *atlas,
                                             char *err_buf,
                                             uint32_t err_cap)
{
    if (!loader || !atlas || !atlas->pixels) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid renderer args");
        return NULL;
    }
    uniohos_gles_renderer_t *r = (uniohos_gles_renderer_t *)calloc(1u, sizeof(*r));
    if (!r) return NULL;

    if (load_gl_api(loader, loader_user, &r->gl, err_buf, err_cap) != 0) {
        free(r);
        return NULL;
    }

    r->prog_emblem = link_program(&r->gl, UNIOHOS_EMBLEM_VS, UNIOHOS_EMBLEM_FS, err_buf, err_cap);
    if (!r->prog_emblem) {
        uniohos_gles_destroy(r);
        return NULL;
    }
    r->prog_wordmark = link_program(&r->gl, UNIOHOS_WORDMARK_VS, UNIOHOS_WORDMARK_FS, err_buf, err_cap);
    if (!r->prog_wordmark) {
        uniohos_gles_destroy(r);
        return NULL;
    }

    r->gl.GenVertexArrays(1, &r->vao);
    r->gl.GenTextures(1, &r->tex_wordmark);
    r->gl.ActiveTexture(GL_TEXTURE0);
    r->gl.BindTexture(GL_TEXTURE_2D, r->tex_wordmark);
    r->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    r->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    r->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    r->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    r->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    r->gl.TexImage2D(GL_TEXTURE_2D, 0, GL_R8,
                     (GLsizei)atlas->atlas_w, (GLsizei)atlas->atlas_h,
                     0, GL_RED, GL_UNSIGNED_BYTE, atlas->pixels);

#define ELOC(field, name) r->field = r->gl.GetUniformLocation(r->prog_emblem, (name))
    ELOC(u_res,         "u_res");
    ELOC(u_scale,       "u_scale");
    ELOC(u_px,          "u_px");
    ELOC(u_ringCenter,  "u_ringCenter");
    ELOC(u_ringRadius,  "u_ringRadius");
    ELOC(u_ringHW,      "u_ringHW");
    ELOC(u_ringAlpha,   "u_ringAlpha");
    ELOC(u_ringBlur,    "u_ringBlur");
    ELOC(u_yBot,        "u_yBot");
    ELOC(u_midHalfLen,  "u_midHalfLen");
    ELOC(u_midHW,       "u_midHW");
    ELOC(u_bendAlpha,   "u_bendAlpha");
    ELOC(u_midAlpha,    "u_midAlpha");
    ELOC(u_blueBlur,    "u_blueBlur");
    ELOC(u_sideDist,    "u_sideDist");
    ELOC(u_sideHalfLen, "u_sideHalfLen");
    ELOC(u_sideStretch, "u_sideStretch");
    ELOC(u_sideHW,      "u_sideHW");
    ELOC(u_sideAlpha,   "u_sideAlpha");
    ELOC(u_smoothK,     "u_smoothK");
    ELOC(u_colorUnify,  "u_colorUnify");
    ELOC(u_rippleAmp,   "u_rippleAmp");
    ELOC(u_colLeft,     "u_colLeft");
    ELOC(u_colMid,      "u_colMid");
    ELOC(u_colRight,    "u_colRight");
    ELOC(u_colFinal,    "u_colFinal");
    ELOC(u_glowGain,    "u_glowGain");
    ELOC(u_rangeScale,  "u_rangeScale");
    ELOC(u_breath,      "u_breath");
    ELOC(u_demoId,      "u_demoId");
    ELOC(u_flashAmp,    "u_flashAmp");
    ELOC(u_flashProg,   "u_flashProg");
    ELOC(u_fluidTime,   "u_fluidTime");
    ELOC(u_fluidAmp,    "u_fluidAmp");
    ELOC(u_causticOpt,  "u_causticOpt");
#undef ELOC

#define WLOC(field, name) r->field = r->gl.GetUniformLocation(r->prog_wordmark, (name))
    WLOC(w_ndcRect,   "u_ndcRect");
    WLOC(w_uvRect,    "u_uvRect");
    WLOC(w_atlas,     "u_atlas");
    WLOC(w_spreadUpm, "u_spreadUpm");
    WLOC(w_pxUpm,     "u_pxUpm");
    WLOC(w_blurUpm,   "u_blurUpm");
    WLOC(w_alpha,     "u_alpha");
#undef WLOC

    return r;
}

void uniohos_gles_clear_black(uniohos_gles_renderer_t *r, int width, int height)
{
    if (!r || width <= 0 || height <= 0) return;
    r->gl.Viewport(0, 0, width, height);
    r->gl.Disable(GL_BLEND);
    r->gl.Disable(GL_DEPTH_TEST);
    r->gl.Disable(GL_CULL_FACE);
    r->gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    r->gl.Clear(GL_COLOR_BUFFER_BIT);
}

void uniohos_gles_render(uniohos_gles_renderer_t *r,
                         int width,
                         int height,
                         const uniohos_scene_state_t *st,
                         const uniohos_wordmark_atlas_t *atlas)
{
    if (!r || !st || !atlas || width <= 0 || height <= 0) return;

    const float fw = (float)width;
    const float fh = (float)height;
    const float min_dim = fw < fh ? fw : fh;
    const float scale = min_dim / 900.0f;
    const float px = 1.0f / (scale > 0.05f ? scale : 0.05f);

    r->gl.Viewport(0, 0, width, height);
    r->gl.Disable(GL_DEPTH_TEST);
    r->gl.Disable(GL_CULL_FACE);
    r->gl.Disable(GL_BLEND);
    r->gl.BindVertexArray(r->vao);

    /* Pass 1: Full-screen locked OLED SDF emblem */
    r->gl.UseProgram(r->prog_emblem);
    r->gl.Uniform2f(r->u_res, fw, fh);
    r->gl.Uniform1f(r->u_scale, scale);
    r->gl.Uniform1f(r->u_px, px);

    r->gl.Uniform2f(r->u_ringCenter, 0.0f, st->ring_center_y);
    r->gl.Uniform1f(r->u_ringRadius, st->ring_radius);
    r->gl.Uniform1f(r->u_ringHW, st->ring_hw);
    r->gl.Uniform1f(r->u_ringAlpha, st->ring_alpha);
    r->gl.Uniform1f(r->u_ringBlur, st->ring_blur);

    r->gl.Uniform1f(r->u_yBot, st->y_bot);
    r->gl.Uniform1f(r->u_midHalfLen, st->mid_half_len);
    r->gl.Uniform1f(r->u_midHW, st->mid_hw);
    r->gl.Uniform1f(r->u_bendAlpha, st->bend_alpha);
    r->gl.Uniform1f(r->u_midAlpha, st->mid_alpha);
    r->gl.Uniform1f(r->u_blueBlur, st->blue_blur);

    r->gl.Uniform1f(r->u_sideDist, st->side_dist);
    r->gl.Uniform1f(r->u_sideHalfLen, st->side_half_len);
    r->gl.Uniform1f(r->u_sideStretch, st->side_stretch);
    r->gl.Uniform1f(r->u_sideHW, st->side_hw);
    r->gl.Uniform1f(r->u_sideAlpha, st->side_alpha);
    r->gl.Uniform1f(r->u_smoothK, st->smooth_k);
    r->gl.Uniform1f(r->u_colorUnify, st->color_unify);
    r->gl.Uniform1f(r->u_rippleAmp, st->ripple_amp);

    r->gl.Uniform3fv(r->u_colLeft,  1, st->col_left);
    r->gl.Uniform3fv(r->u_colMid,   1, st->col_mid);
    r->gl.Uniform3fv(r->u_colRight, 1, st->col_right);
    r->gl.Uniform3fv(r->u_colFinal, 1, st->col_final);

    r->gl.Uniform1f(r->u_glowGain, st->glow_gain);
    r->gl.Uniform1f(r->u_rangeScale, st->range_scale);
    r->gl.Uniform1f(r->u_breath, st->breath);

    r->gl.Uniform1i(r->u_demoId, st->demo_id);
    r->gl.Uniform1f(r->u_flashAmp, st->flash_amp);
    r->gl.Uniform1f(r->u_flashProg, st->flash_prog);

    r->gl.Uniform1f(r->u_fluidTime, st->fluid_time);
    r->gl.Uniform1f(r->u_fluidAmp, st->fluid_amp);
    r->gl.Uniform1f(r->u_causticOpt, st->caustic_opt);

    r->gl.DrawArrays(GL_TRIANGLES, 0, 3);

    /* Pass 2: Per-letter Zero-Jitter Pure-White SDF Wordmark */
    int any_glyph = 0;
    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        if (st->glyphs[i].alpha > 0.001f) {
            any_glyph = 1;
            break;
        }
    }
    if (!any_glyph) return;

    const float unit_px = (58.0f * scale) / 1000.0f;
    const float px_upm  = 1.0f / (unit_px > 1e-4f ? unit_px : 1e-4f);
    const float cx_px   = 0.5f * fw;
    const float cy_px   = 0.5f * fh + (st->word_y + st->exit_lift) * scale;

    r->gl.Enable(GL_BLEND);
    r->gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    r->gl.UseProgram(r->prog_wordmark);
    r->gl.ActiveTexture(GL_TEXTURE0);
    r->gl.BindTexture(GL_TEXTURE_2D, r->tex_wordmark);
    r->gl.Uniform1i(r->w_atlas, 0);
    r->gl.Uniform1f(r->w_spreadUpm, atlas->spread_upm);
    r->gl.Uniform1f(r->w_pxUpm, px_upm);

    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        const uniohos_glyph_pose_t *gp = &st->glyphs[i];
        if (gp->alpha <= 0.001f) continue;

        const uniohos_glyph_desc_t *gd = &atlas->glyphs[i];
        const float gx = cx_px + gp->dx_upm * unit_px;
        const float gy = cy_px - gp->dy_upm * unit_px;

        const float px_l = gx + gd->x0_upm * unit_px;
        const float px_r = gx + gd->x1_upm * unit_px;
        const float px_t = gy - gd->y0_upm * unit_px;
        const float px_b = gy - gd->y1_upm * unit_px;

        const float ndc_x0 = (px_l / fw) * 2.0f - 1.0f;
        const float ndc_x1 = (px_r / fw) * 2.0f - 1.0f;
        const float ndc_y0 = (px_b / fh) * 2.0f - 1.0f;
        const float ndc_y1 = (px_t / fh) * 2.0f - 1.0f;

        r->gl.Uniform4f(r->w_ndcRect, ndc_x0, ndc_y0, ndc_x1, ndc_y1);
        r->gl.Uniform4f(r->w_uvRect, gd->u0, gd->v0, gd->u1, gd->v1);
        r->gl.Uniform1f(r->w_blurUpm, gp->blur_upm);
        r->gl.Uniform1f(r->w_alpha, gp->alpha);

        r->gl.DrawArrays(GL_TRIANGLES, 0, 6);
    }

    r->gl.Disable(GL_BLEND);
}

void uniohos_gles_destroy(uniohos_gles_renderer_t *r)
{
    if (!r) return;
    if (r->tex_wordmark && r->gl.DeleteTextures) r->gl.DeleteTextures(1, &r->tex_wordmark);
    if (r->vao && r->gl.DeleteVertexArrays) r->gl.DeleteVertexArrays(1, &r->vao);
    if (r->prog_emblem && r->gl.DeleteProgram) r->gl.DeleteProgram(r->prog_emblem);
    if (r->prog_wordmark && r->gl.DeleteProgram) r->gl.DeleteProgram(r->prog_wordmark);
    free(r);
}

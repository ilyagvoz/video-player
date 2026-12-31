// Renders video frames whose planes are rectangle textures, as mpv's
// VideoToolbox interop on macOS hands them to libplacebo
// (GL_TEXTURE_RECTANGLE: video/out/hwdec/hwdec_mac_gl.c, wrapped by
// pl_opengl_wrap() in video/out/gpu_next/context.c), and the same frames from
// ordinary 2D textures, with mpv's default scalers, and compares the two.
//
// The context is made like the Mac's: OpenGL core, GLSL capped at 4.10
// (macOS's highest), no compute shaders (macOS's OpenGL has none). Here it is
// Mesa's software renderer, through EGL without a window.
//
//   rect_check            every case; exit 0 if all pass
//   rect_check --list     the cases' names
//
// A case passes when, from rectangle textures:
//   - no shader fails to compile and libplacebo logs no error,
//   - the renderer turns nothing off (pl_renderer_get_errors() is empty),
//   - the picture is the one the same frame gives from 2D textures, to within
//     one step of 8 bits in every channel, and that picture isn't flat.
//
// Exit codes: 0 every case passed; 1 a case failed (each failure says why);
// 2 the check couldn't run (no EGL, no OpenGL 4.1 core, libplacebo refused).

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>

// The few OpenGL calls this file makes itself, loaded through EGL.
#define GL_TEXTURE_2D        0x0DE1
#define GL_TEXTURE_RECTANGLE 0x84F5
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S    0x2802
#define GL_TEXTURE_WRAP_T    0x2803
#define GL_LINEAR            0x2601
#define GL_CLAMP_TO_EDGE     0x812F
#define GL_UNPACK_ALIGNMENT  0x0CF5
#define GL_R16               0x822A
#define GL_RG16              0x822C
#define GL_RED               0x1903
#define GL_RG                0x8227
#define GL_UNSIGNED_SHORT    0x1403
#define GL_VERSION           0x1F02
#define GL_RENDERER          0x1F01

typedef void (*PFN_GenTextures)(int, unsigned *);
typedef void (*PFN_DeleteTextures)(int, const unsigned *);
typedef void (*PFN_BindTexture)(unsigned, unsigned);
typedef void (*PFN_TexParameteri)(unsigned, unsigned, int);
typedef void (*PFN_PixelStorei)(unsigned, int);
typedef void (*PFN_TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
typedef const unsigned char *(*PFN_GetString)(unsigned);

static struct {
    PFN_GenTextures GenTextures;
    PFN_DeleteTextures DeleteTextures;
    PFN_BindTexture BindTexture;
    PFN_TexParameteri TexParameteri;
    PFN_PixelStorei PixelStorei;
    PFN_TexImage2D TexImage2D;
    PFN_GetString GetString;
} gl;

// --- what libplacebo logs ------------------------------------------------------

static int g_errors;             // libplacebo's error lines in the current case
static bool g_rect_size_fault;   // one of them is the Mac's textureSize() fault
static bool g_rect_fetch_fault;  // one of them is texelFetch() on a rectangle
static bool g_quiet;

static void log_cb(void *priv, enum pl_log_level level, const char *msg)
{
    (void) priv;
    if (level > PL_LOG_ERR)
        return;
    g_errors++;
    if (strstr(msg, "textureSize") && strstr(msg, "sampler2DRect"))
        g_rect_size_fault = true;
    if (strstr(msg, "texelFetch") && strstr(msg, "sampler2DRect"))
        g_rect_fetch_fault = true;
    // The first messages say what failed; the shader's source that follows
    // is long. A compiler's message can run over many lines: its first says
    // what it is.
    if (!g_quiet && g_errors <= 4)
        printf("    libplacebo: %.*s\n", (int) strcspn(msg, "\n"), msg);
}

// --- the frames ------------------------------------------------------------------

enum layout { YUV420, YUV422 };

struct frame_spec {
    enum layout layout;
    int w, h;              // the luma plane
};

// Test pattern with detail at every scale (a fine checker, diagonal lines and
// smooth ramps), so any difference between the two scaling paths shows.
static uint16_t pattern(int plane, int comp, int x, int y, int w, int h)
{
    double fx = (double) x / w, fy = (double) y / h;
    double v;
    switch (plane * 2 + comp) {
    case 0:  // luma
        v = 0.5 + 0.25 * sin(fx * 40.0 + fy * 13.0) + 0.15 * (((x / 3) ^ (y / 2)) & 1 ? 1 : -1)
            + 0.08 * cos(fx * fy * 300.0);
        break;
    case 2:  // Cb
        v = 0.5 + 0.35 * sin(fx * 23.0 - fy * 7.0) + 0.1 * ((x + y) % 5 == 0 ? 1 : -1);
        break;
    default: // Cr
        v = 0.5 + 0.35 * cos(fx * 5.0 + fy * 29.0) + 0.1 * ((x * 3 + y) % 7 < 3 ? 1 : -1);
        break;
    }
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    // P010: ten bits in the top of a 16-bit word, limited range.
    unsigned ten = plane == 0 ? 64 + (unsigned) lrint(v * (940 - 64))
                              : 64 + (unsigned) lrint(v * (960 - 64));
    return (uint16_t) (ten << 6);
}

// One plane as an OpenGL texture of `target`, wrapped for libplacebo.
static pl_tex make_plane(pl_gpu gpu, unsigned target, int plane, int w, int h,
                         int lw, int lh, unsigned *out_name)
{
    const int comps = plane == 0 ? 1 : 2;
    uint16_t *data = malloc((size_t) w * h * comps * sizeof(uint16_t));
    if (!data)
        return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            for (int c = 0; c < comps; c++)
                data[(y * w + x) * comps + c] = pattern(plane, c, x * lw / w, y * lh / h, lw, lh);
        }
    }

    unsigned name = 0;
    gl.GenTextures(1, &name);
    gl.BindTexture(target, name);
    gl.TexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(target, 0, comps == 1 ? GL_R16 : GL_RG16, w, h, 0,
                  comps == 1 ? GL_RED : GL_RG, GL_UNSIGNED_SHORT, data);
    gl.BindTexture(target, 0);
    free(data);

    *out_name = name;
    return pl_opengl_wrap(gpu, pl_opengl_wrap_params(
        .texture = name,
        .target  = target,
        .width   = w,
        .height  = h,
        .iformat = comps == 1 ? GL_R16 : GL_RG16,
    ));
}

// --- the cases ---------------------------------------------------------------------

struct check_case {
    const char *name;
    const char *why;
    struct frame_spec frame;
    int out_w, out_h;
    const struct pl_filter_config *scale, *cscale;
    bool film_grain;
};

// mpv's defaults (video/out/gpu/video.c): scale=lanczos, dscale=hermite, and
// cscale inherits scale. The player sets none of them.
static const struct check_case cases[] = {
    { "420-up", "4:2:0 (VideoToolbox's p010, which the player asks for), window larger than the video",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_lanczos, false },
    { "420-down", "4:2:0, window smaller than the video",
      {YUV420, 320, 180}, 200, 112, &pl_filter_lanczos, &pl_filter_lanczos, false },
    { "420-same", "4:2:0, the video at its own size",
      {YUV420, 320, 180}, 320, 180, &pl_filter_lanczos, &pl_filter_lanczos, false },
    { "422-up", "4:2:2 (ProRes, cameras' 10-bit video, if VideoToolbox handed it over as it is)",
      {YUV422, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_lanczos, false },
    { "420-polar", "4:2:0 with a polar scaler (ewa_lanczos) for the chroma",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_ewa_lanczos, false },
    { "420-bicubic", "4:2:0 with the GPU's fast bicubic for the chroma",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_bicubic, false },
    // libplacebo's other fast scalers, which it takes for scaling up only
    // (sample_src_info in its renderer.c): the chroma is always scaled up.
    { "420-hermite", "4:2:0 with the fast Hermite for the chroma",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_hermite, false },
    { "420-gaussian", "4:2:0 with the fast Gaussian for the chroma",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_gaussian, false },
    { "420-oversample", "4:2:0 with oversample for the chroma",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_oversample, false },
    { "420-av1-grain", "4:2:0 with AV1 film grain (only if mpv hands the grain over: vd-lavc-film-grain=gpu)",
      {YUV420, 320, 180}, 640, 360, &pl_filter_lanczos, &pl_filter_lanczos, true },
};

// These values are libplacebo's own test grain (src/tests/utils.h), under the
// GNU Lesser General Public License, version 2.1 or later, not the MIT licence
// of the rest of this file.
static const struct pl_av1_grain_data av1_grain = {
    .num_points_y = 6,
    .points_y = {{0, 4}, {27, 33}, {54, 55}, {67, 61}, {108, 71}, {255, 72}},
    .num_points_uv = {2, 2},
    .points_uv = {{{0, 64}, {255, 64}}, {{0, 64}, {255, 64}}},
    .scaling_shift = 11,
    .ar_coeff_lag = 3,
    .ar_coeffs_y = {4, 1, 3, 0, 1, -3, 8, -3, 7, -23, 1, -25,
                    0, -10, 6, -17, -4, 53, 36, 5, -5, -17, 8, 66},
    .ar_coeffs_uv = {
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 127},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 127},
    },
    .ar_coeff_shift = 7,
    .uv_mult_luma = {64, 64},
};

struct result {
    bool rendered;
    int log_errors;
    enum pl_render_error render_errors;
    uint8_t *pixels;       // out_w * out_h * 4
};

// Renders the case's frame from planes of `target` into a fresh RGBA8 texture
// with a fresh renderer, and reads it back.
static struct result render_case(pl_log log, pl_gpu gpu, const struct check_case *cc,
                                 unsigned target)
{
    struct result res = {0};
    g_errors = 0;

    const int lw = cc->frame.w, lh = cc->frame.h;
    const int cw = lw / 2, ch = cc->frame.layout == YUV420 ? lh / 2 : lh;
    unsigned names[2] = {0};
    pl_tex planes[2] = {
        make_plane(gpu, target, 0, lw, lh, lw, lh, &names[0]),
        make_plane(gpu, target, 1, cw, ch, lw, lh, &names[1]),
    };
    pl_tex out = pl_tex_create(gpu, pl_tex_params(
        .w = cc->out_w, .h = cc->out_h,
        .format = pl_find_named_fmt(gpu, "rgba8"),
        .renderable = true, .host_readable = true,
    ));
    pl_renderer rr = pl_renderer_create(log, gpu);
    if (!planes[0] || !planes[1] || !out || !rr) {
        printf("    could not create the textures or the renderer\n");
        goto done;
    }

    struct pl_frame image = {
        .num_planes = 2,
        .planes = {
            { .texture = planes[0], .components = 1, .component_mapping = {0} },
            { .texture = planes[1], .components = 2, .component_mapping = {1, 2} },
        },
        .repr = {
            .sys    = PL_COLOR_SYSTEM_BT_709,
            .levels = PL_COLOR_LEVELS_LIMITED,
            .alpha  = PL_ALPHA_NONE,
            .bits   = { .sample_depth = 16, .color_depth = 10, .bit_shift = 6 },
        },
        .color = pl_color_space_bt709,
        .crop = { 0, 0, lw, lh },
    };
    pl_frame_set_chroma_location(&image, PL_CHROMA_LEFT);
    if (cc->film_grain) {
        image.film_grain.type = PL_FILM_GRAIN_AV1;
        image.film_grain.seed = 7391;
        image.film_grain.params.av1 = av1_grain;
    }

    struct pl_frame dst = {
        .num_planes = 1,
        .planes = {{ .texture = out, .components = 4, .component_mapping = {0, 1, 2, 3} }},
        .repr = pl_color_repr_rgb,
        .color = pl_color_space_srgb,
        .crop = { 0, 0, cc->out_w, cc->out_h },
    };

    struct pl_render_params params = pl_render_default_params;
    params.upscaler = cc->scale;
    params.downscaler = &pl_filter_hermite;
    params.plane_upscaler = cc->cscale;
    params.plane_downscaler = &pl_filter_hermite;
    params.dither_params = NULL;     // nothing random between the two runs
    params.peak_detect_params = NULL;

    res.rendered = pl_render_image(rr, &image, &dst, &params);
    res.render_errors = pl_renderer_get_errors(rr).errors;

    res.pixels = calloc((size_t) cc->out_w * cc->out_h, 4);
    if (res.pixels && !pl_tex_download(gpu, pl_tex_transfer_params(
            .tex = out, .ptr = res.pixels))) {
        printf("    could not read the picture back\n");
        free(res.pixels);
        res.pixels = NULL;
    }

done:
    res.log_errors = g_errors;
    pl_renderer_destroy(&rr);
    pl_tex_destroy(gpu, &out);
    for (int i = 0; i < 2; i++) {
        pl_tex_destroy(gpu, &planes[i]);
        if (names[i])
            gl.DeleteTextures(1, &names[i]);
    }
    return res;
}

static bool check_one(pl_log log, pl_gpu gpu, const struct check_case *cc)
{
    printf("%s: %s\n", cc->name, cc->why);

    g_quiet = true;
    struct result ref = render_case(log, gpu, cc, GL_TEXTURE_2D);
    g_quiet = false;
    if (!ref.rendered || ref.log_errors || ref.render_errors || !ref.pixels) {
        printf("    FAIL: the frame from 2D textures already fails (rendered %d, %d log errors, "
               "renderer errors 0x%x): nothing to compare with\n",
               ref.rendered, ref.log_errors, (unsigned) ref.render_errors);
        free(ref.pixels);
        return false;
    }

    struct result rect = render_case(log, gpu, cc, GL_TEXTURE_RECTANGLE);
    bool ok = true;
    if (!rect.rendered) {
        printf("    FAIL: pl_render_image() failed for the frame from rectangle textures\n");
        ok = false;
    }
    if (rect.log_errors) {
        printf("    FAIL: libplacebo logged %d error lines (shader source included)\n", rect.log_errors);
        ok = false;
    }
    if (rect.render_errors) {
        printf("    FAIL: the renderer turned off: 0x%x%s%s\n", (unsigned) rect.render_errors,
               rect.render_errors & PL_RENDER_ERR_SAMPLING ? " (SAMPLING: every scaler is plain bilinear from here on)" : "",
               rect.render_errors & PL_RENDER_ERR_FILM_GRAIN ? " (FILM_GRAIN: no grain from here on)" : "");
        ok = false;
    }

    const size_t n = (size_t) cc->out_w * cc->out_h * 4;
    int maxdiff = 0;
    size_t off = 0;
    if (rect.pixels) {
        for (size_t i = 0; i < n; i++) {
            int d = abs((int) rect.pixels[i] - (int) ref.pixels[i]);
            if (d > maxdiff) {
                maxdiff = d;
                off = i;
            }
        }
    }
    // The 2D picture must have detail, or equal pictures would prove nothing.
    int lo = 255, hi = 0;
    for (size_t i = 0; i < n; i += 4) {
        if (ref.pixels[i] < lo) lo = ref.pixels[i];
        if (ref.pixels[i] > hi) hi = ref.pixels[i];
    }
    if (hi - lo < 64) {
        printf("    FAIL: the reference picture is nearly flat (red %d..%d)\n", lo, hi);
        ok = false;
    }
    if (!rect.pixels) {
        ok = false;
    } else if (maxdiff > 1) {
        size_t px = off / 4;
        printf("    FAIL: the picture differs from the 2D textures' by up to %d of 255 "
               "(first at x=%zu y=%zu)\n", maxdiff, px % cc->out_w, px / cc->out_w);
        ok = false;
    }

    if (ok)
        printf("    PASS: no errors; the same picture as from 2D textures (largest difference %d of 255)\n", maxdiff);
    // The 2D textures' picture, for check.sh to compare with and without the
    // patches: they must not change what ordinary textures give.
    uint32_t hash = 2166136261u;   // FNV-1a
    for (size_t i = 0; i < n; i++)
        hash = (hash ^ ref.pixels[i]) * 16777619u;
    printf("2d-picture %s %08x\n", cc->name, (unsigned) hash);
    free(ref.pixels);
    free(rect.pixels);
    return ok;
}

// --- EGL, OpenGL, libplacebo ------------------------------------------------------------

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--list")) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            printf("%s\n", cases[i].name);
        return 0;
    }

    PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC) eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = get_platform_display
        ? get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL)
        : EGL_NO_DISPLAY;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL)) {
        printf("error: no EGL display without a window (Mesa's surfaceless platform)\n");
        return 2;
    }
    if (!eglBindAPI(EGL_OPENGL_API)) {
        printf("error: EGL can't make OpenGL contexts here\n");
        return 2;
    }
    const EGLint ctx_attrs[] = {
        EGL_CONTEXT_MAJOR_VERSION, 4,
        EGL_CONTEXT_MINOR_VERSION, 1,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE,
    };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attrs);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
        printf("error: no OpenGL 4.1 core context (EGL error 0x%x)\n", eglGetError());
        return 2;
    }

    gl.GenTextures = (PFN_GenTextures) eglGetProcAddress("glGenTextures");
    gl.DeleteTextures = (PFN_DeleteTextures) eglGetProcAddress("glDeleteTextures");
    gl.BindTexture = (PFN_BindTexture) eglGetProcAddress("glBindTexture");
    gl.TexParameteri = (PFN_TexParameteri) eglGetProcAddress("glTexParameteri");
    gl.PixelStorei = (PFN_PixelStorei) eglGetProcAddress("glPixelStorei");
    gl.TexImage2D = (PFN_TexImage2D) eglGetProcAddress("glTexImage2D");
    gl.GetString = (PFN_GetString) eglGetProcAddress("glGetString");
    if (!gl.GenTextures || !gl.DeleteTextures || !gl.BindTexture || !gl.TexParameteri ||
        !gl.PixelStorei || !gl.TexImage2D || !gl.GetString) {
        printf("error: OpenGL functions missing\n");
        return 2;
    }
    printf("OpenGL: %s, %s\n", gl.GetString(GL_VERSION), gl.GetString(GL_RENDERER));

    pl_log log = pl_log_create(PL_API_VER, pl_log_params(
        .log_cb = log_cb,
        .log_level = PL_LOG_ERR,
    ));
    pl_opengl pgl = pl_opengl_create(log, pl_opengl_params(
        .get_proc_addr = (pl_voidfunc_t (*)(const char *)) eglGetProcAddress,
        .allow_software = true,       // Mesa's llvmpipe
        .max_glsl_version = 410,      // as macOS's OpenGL 4.1
        .no_compute = true,           // macOS's OpenGL has no compute shaders
        .egl_display = dpy,
        .egl_context = ctx,
    ));
    if (!pgl) {
        printf("error: libplacebo can't use this OpenGL context\n");
        return 2;
    }
    pl_gpu gpu = pgl->gpu;
    printf("libplacebo %s, GLSL %d%s, compute shaders: %s\n", pl_version(),
           gpu->glsl.version, gpu->glsl.gles ? " ES" : "", gpu->glsl.compute ? "yes" : "no");
    if (gpu->glsl.version != 410 || gpu->glsl.compute) {
        printf("error: the context isn't like the Mac's (GLSL 410, no compute)\n");
        return 2;
    }

    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        g_rect_size_fault = g_rect_fetch_fault = false;
        const bool ok = check_one(log, gpu, &cases[i]);
        if (!ok)
            failed++;
        if (g_rect_size_fault)
            printf("    fault: textureSize() asked of a rectangle texture, as on the Mac\n");
        if (g_rect_fetch_fault)
            printf("    fault: texelFetch() with a level, on a rectangle texture\n");
        // One line per case for check.sh: the result and the faults seen.
        printf("result %s %s%s%s\n", cases[i].name, ok ? "pass" : "fail",
               g_rect_size_fault ? " textureSize-rect" : "",
               g_rect_fetch_fault ? " texelFetch-rect" : "");
    }

    pl_opengl_destroy(&pgl);
    pl_log_destroy(&log);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);

    printf("%d of %zu cases passed\n", (int) (sizeof(cases) / sizeof(cases[0])) - failed,
           sizeof(cases) / sizeof(cases[0]));
    return failed ? 1 : 0;
}

#include "plib/gnw/gl_shader_presenter.h"

#include <algorithm>
#include <cmath>
#include <stddef.h>
#include <stdio.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "plib/gnw/png_decoder.h"

#if defined(_WIN32)
#define FO_GL_APIENTRY __stdcall
#else
#define FO_GL_APIENTRY
#endif

namespace fallout {

namespace {

// Minimal Khronos OpenGL 3.3 Core types & constants (zero external GL headers required).
using GLenum = unsigned int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLint = int;
using GLsizei = int;
using GLuint = unsigned int;
using GLfloat = float;
using GLchar = char;

constexpr GLenum kGL_FALSE = 0;
constexpr GLenum kGL_TRIANGLES = 0x0004;
constexpr GLenum kGL_DEPTH_TEST = 0x0B71;
constexpr GLenum kGL_BLEND = 0x0BE2;
constexpr GLenum kGL_CULL_FACE = 0x0B44;
constexpr GLenum kGL_TEXTURE_2D = 0x0DE1;
constexpr GLenum kGL_UNSIGNED_BYTE = 0x1401;
constexpr GLenum kGL_RGB = 0x1907;
constexpr GLenum kGL_RGBA = 0x1908;
constexpr GLenum kGL_NEAREST = 0x2600;
constexpr GLenum kGL_LINEAR = 0x2601;
constexpr GLenum kGL_TEXTURE_MAG_FILTER = 0x2800;
constexpr GLenum kGL_TEXTURE_MIN_FILTER = 0x2801;
constexpr GLenum kGL_TEXTURE_WRAP_S = 0x2802;
constexpr GLenum kGL_TEXTURE_WRAP_T = 0x2803;
constexpr GLenum kGL_CLAMP_TO_EDGE = 0x812F;
constexpr GLenum kGL_UNPACK_ROW_LENGTH = 0x0CF2;
constexpr GLenum kGL_UNPACK_ALIGNMENT = 0x0CF5;
constexpr GLenum kGL_MAX_TEXTURE_SIZE = 0x0D33;
constexpr GLenum kGL_RGBA8 = 0x8058;
constexpr GLenum kGL_RGB8 = 0x8051;
constexpr GLenum kGL_TEXTURE0 = 0x84C0;
constexpr GLenum kGL_TEXTURE1 = 0x84C1;
constexpr GLenum kGL_TEXTURE2 = 0x84C2;
constexpr GLenum kGL_FRAGMENT_SHADER = 0x8B30;
constexpr GLenum kGL_VERTEX_SHADER = 0x8B31;
constexpr GLenum kGL_COMPILE_STATUS = 0x8B81;
constexpr GLenum kGL_LINK_STATUS = 0x8B82;
constexpr GLenum kGL_FRAMEBUFFER = 0x8D40;
constexpr GLenum kGL_COLOR_ATTACHMENT0 = 0x8CE0;
constexpr GLenum kGL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GLbitfield kGL_COLOR_BUFFER_BIT = 0x00004000;

struct GlProcs {
    void(FO_GL_APIENTRY* GetIntegerv)(GLenum pname, GLint* data) = NULL;
    void(FO_GL_APIENTRY* Viewport)(GLint x, GLint y, GLsizei w, GLsizei h) = NULL;
    void(FO_GL_APIENTRY* ClearColor)(GLfloat r, GLfloat g, GLfloat b, GLfloat a) = NULL;
    void(FO_GL_APIENTRY* Clear)(GLbitfield mask) = NULL;
    void(FO_GL_APIENTRY* Disable)(GLenum cap) = NULL;
    void(FO_GL_APIENTRY* PixelStorei)(GLenum pname, GLint param) = NULL;
    void(FO_GL_APIENTRY* DrawArrays)(GLenum mode, GLint first, GLsizei count) = NULL;

    void(FO_GL_APIENTRY* GenTextures)(GLsizei n, GLuint* textures) = NULL;
    void(FO_GL_APIENTRY* DeleteTextures)(GLsizei n, const GLuint* textures) = NULL;
    void(FO_GL_APIENTRY* BindTexture)(GLenum target, GLuint texture) = NULL;
    void(FO_GL_APIENTRY* ActiveTexture)(GLenum texture) = NULL;
    void(FO_GL_APIENTRY* TexParameteri)(GLenum target, GLenum pname, GLint param) = NULL;
    void(FO_GL_APIENTRY* TexImage2D)(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels) = NULL;
    void(FO_GL_APIENTRY* TexSubImage2D)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels) = NULL;

    void(FO_GL_APIENTRY* GenVertexArrays)(GLsizei n, GLuint* arrays) = NULL;
    void(FO_GL_APIENTRY* DeleteVertexArrays)(GLsizei n, const GLuint* arrays) = NULL;
    void(FO_GL_APIENTRY* BindVertexArray)(GLuint array) = NULL;

    void(FO_GL_APIENTRY* GenFramebuffers)(GLsizei n, GLuint* framebuffers) = NULL;
    void(FO_GL_APIENTRY* DeleteFramebuffers)(GLsizei n, const GLuint* framebuffers) = NULL;
    void(FO_GL_APIENTRY* BindFramebuffer)(GLenum target, GLuint framebuffer) = NULL;
    void(FO_GL_APIENTRY* FramebufferTexture2D)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) = NULL;
    GLenum(FO_GL_APIENTRY* CheckFramebufferStatus)(GLenum target) = NULL;

    GLuint(FO_GL_APIENTRY* CreateShader)(GLenum type) = NULL;
    void(FO_GL_APIENTRY* DeleteShader)(GLuint shader) = NULL;
    void(FO_GL_APIENTRY* ShaderSource)(GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length) = NULL;
    void(FO_GL_APIENTRY* CompileShader)(GLuint shader) = NULL;
    void(FO_GL_APIENTRY* GetShaderiv)(GLuint shader, GLenum pname, GLint* params) = NULL;
    void(FO_GL_APIENTRY* GetShaderInfoLog)(GLuint shader, GLsizei bufSize, GLsizei* length, GLchar* infoLog) = NULL;

    GLuint(FO_GL_APIENTRY* CreateProgram)() = NULL;
    void(FO_GL_APIENTRY* DeleteProgram)(GLuint program) = NULL;
    void(FO_GL_APIENTRY* AttachShader)(GLuint program, GLuint shader) = NULL;
    void(FO_GL_APIENTRY* LinkProgram)(GLuint program) = NULL;
    void(FO_GL_APIENTRY* GetProgramiv)(GLuint program, GLenum pname, GLint* params) = NULL;
    void(FO_GL_APIENTRY* GetProgramInfoLog)(GLuint program, GLsizei bufSize, GLsizei* length, GLchar* infoLog) = NULL;
    void(FO_GL_APIENTRY* UseProgram)(GLuint program) = NULL;

    GLint(FO_GL_APIENTRY* GetUniformLocation)(GLuint program, const GLchar* name) = NULL;
    void(FO_GL_APIENTRY* Uniform1i)(GLint location, GLint v0) = NULL;
    void(FO_GL_APIENTRY* Uniform1f)(GLint location, GLfloat v0) = NULL;
    void(FO_GL_APIENTRY* Uniform2f)(GLint location, GLfloat v0, GLfloat v1) = NULL;
    void(FO_GL_APIENTRY* Uniform3f)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2) = NULL;
    void(FO_GL_APIENTRY* Uniform4f)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) = NULL;
};

template <typename Fn>
bool loadProc(Fn& out, const char* name)
{
    void* ptr = SDL_GL_GetProcAddress(name);
    if (ptr == NULL) {
        return false;
    }
    out = reinterpret_cast<Fn>(ptr);
    return true;
}

bool loadAllGlProcs(GlProcs& gl)
{
    return loadProc(gl.GetIntegerv, "glGetIntegerv")
        && loadProc(gl.Viewport, "glViewport")
        && loadProc(gl.ClearColor, "glClearColor")
        && loadProc(gl.Clear, "glClear")
        && loadProc(gl.Disable, "glDisable")
        && loadProc(gl.PixelStorei, "glPixelStorei")
        && loadProc(gl.DrawArrays, "glDrawArrays")
        && loadProc(gl.GenTextures, "glGenTextures")
        && loadProc(gl.DeleteTextures, "glDeleteTextures")
        && loadProc(gl.BindTexture, "glBindTexture")
        && loadProc(gl.ActiveTexture, "glActiveTexture")
        && loadProc(gl.TexParameteri, "glTexParameteri")
        && loadProc(gl.TexImage2D, "glTexImage2D")
        && loadProc(gl.TexSubImage2D, "glTexSubImage2D")
        && loadProc(gl.GenVertexArrays, "glGenVertexArrays")
        && loadProc(gl.DeleteVertexArrays, "glDeleteVertexArrays")
        && loadProc(gl.BindVertexArray, "glBindVertexArray")
        && loadProc(gl.GenFramebuffers, "glGenFramebuffers")
        && loadProc(gl.DeleteFramebuffers, "glDeleteFramebuffers")
        && loadProc(gl.BindFramebuffer, "glBindFramebuffer")
        && loadProc(gl.FramebufferTexture2D, "glFramebufferTexture2D")
        && loadProc(gl.CheckFramebufferStatus, "glCheckFramebufferStatus")
        && loadProc(gl.CreateShader, "glCreateShader")
        && loadProc(gl.DeleteShader, "glDeleteShader")
        && loadProc(gl.ShaderSource, "glShaderSource")
        && loadProc(gl.CompileShader, "glCompileShader")
        && loadProc(gl.GetShaderiv, "glGetShaderiv")
        && loadProc(gl.GetShaderInfoLog, "glGetShaderInfoLog")
        && loadProc(gl.CreateProgram, "glCreateProgram")
        && loadProc(gl.DeleteProgram, "glDeleteProgram")
        && loadProc(gl.AttachShader, "glAttachShader")
        && loadProc(gl.LinkProgram, "glLinkProgram")
        && loadProc(gl.GetProgramiv, "glGetProgramiv")
        && loadProc(gl.GetProgramInfoLog, "glGetProgramInfoLog")
        && loadProc(gl.UseProgram, "glUseProgram")
        && loadProc(gl.GetUniformLocation, "glGetUniformLocation")
        && loadProc(gl.Uniform1i, "glUniform1i")
        && loadProc(gl.Uniform1f, "glUniform1f")
        && loadProc(gl.Uniform2f, "glUniform2f")
        && loadProc(gl.Uniform3f, "glUniform3f")
        && loadProc(gl.Uniform4f, "glUniform4f");
}

// Non-flipping fullscreen-triangle vertex shader for FBO-to-FBO bloom passes (row 0 -> row 0).
const char* kBloomVertSrc = R"GLSL(
#version 330 core
out vec2 vUv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
    vUv = 0.5 * pos + 0.5;
}
)GLSL";

// Top-down fullscreen-triangle vertex shader for final screen presentation (top of screen -> row 0).
const char* kFullscreenVertSrc = R"GLSL(
#version 330 core
out vec2 vUv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
    vec2 uv = 0.5 * pos + 0.5;
    vUv = vec2(uv.x, 1.0 - uv.y);
}
)GLSL";

// Separable 9-tap Gaussian blur shader for smooth wide emissive bloom.
const char* kBloomBlurFragSrc = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uTex;
uniform vec2 uTexelStep;

void main() {
    vec3 sum = texture(uTex, vUv).rgb * 0.227027;
    sum += (texture(uTex, vUv + uTexelStep * 1.0).rgb + texture(uTex, vUv - uTexelStep * 1.0).rgb) * 0.1945946;
    sum += (texture(uTex, vUv + uTexelStep * 2.0).rgb + texture(uTex, vUv - uTexelStep * 2.0).rgb) * 0.1216216;
    sum += (texture(uTex, vUv + uTexelStep * 3.0).rgb + texture(uTex, vUv - uTexelStep * 3.0).rgb) * 0.0540540;
    sum += (texture(uTex, vUv + uTexelStep * 4.0).rgb + texture(uTex, vUv - uTexelStep * 4.0).rgb) * 0.0162162;
    FragColor = vec4(sum, 1.0);
}
)GLSL";

// Master Native-Resolution Presentation Shader:
// - Map TrueColor pixels (alpha > 0.75): Edge-directed sub-pixel upscale +
//   AMD FidelityFX CAS (clamped, zero halos, auto-faded in smooth shadows) +
//   GPU multi-pass emissive bloom + subtle ACES filmic tone mapping +
//   atmospheric vignette + triangular-PDF sub-LSB dither.
// - UI / text / outlines / cursors (0.25 <= alpha <= 0.75): crisp sharp-pixel
//   filtering with zero bleed from map neighbors and zero color distortion.
// - Punched pixels (alpha < 0.25): seamless native 2K/4K HD GPU backdrop.
const char* kPresentFragSrc = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uSceneTex;
uniform sampler2D uBloomTex;
uniform sampler2D uBackdropTex;

uniform vec2 uLogicalSize;
uniform vec4 uSrcUvRect;       // (u0, v0, uWidth, vHeight)
uniform float uSharpen;        // 0.0 .. 1.0
uniform float uBloomStrength;  // 0.0 .. 1.0
uniform float uToneMap;        // 0.0 .. 0.5
uniform float uVignette;       // 0.0 .. 0.35
uniform float uCrt;            // 0.0 or 1.0
uniform float uNearestMode;    // 1.0 for strict nearest/integer filter

uniform float uHasBackdrop;
uniform float uBackdropReplace;
uniform vec4 uBackdropUvRect;  // (x0, y0, w, h) in normalized logical screen space
uniform vec3 uFadeScale;
uniform vec3 uFadeOffset;

float luma(vec3 c) {
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 pickMap(vec4 s, vec3 fallback) {
    return (s.a > 0.75) ? s.rgb : fallback;
}

vec3 acesFilmic(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// Triangular-PDF sub-LSB dither prevents 8-bit display banding in dark caves.
float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 applyCrt(vec3 col, float scanY, float fwY, float strength) {
    if (uCrt <= 0.5) {
        return col;
    }
    // Analytically band-limited scanlines: integrates -cos(2*pi*y) across the
    // physical pixel footprint fwY so non-integer scales (e.g. 3.2x at 2560x1600)
    // have zero moire/beat banding while centering phosphor beams on texel rows.
    float piFw = 3.14159265 * clamp(fwY, 1e-4, 1.0);
    float aa = clamp(sin(piFw) / piFw, 0.0, 1.0);
    float wave = -cos(scanY * 6.2831853) * aa;

    // Beam bloom: brighter phosphor spots widen, keeping highlights and text luminous.
    float lum = luma(col);
    float depth = strength * (1.0 - 0.42 * lum);
    float scan = (1.0 + 0.35 * depth) + depth * wave;

    // Subtle Trinitron-style aperture-grille subpixel tint (+/-2.2%) at native pixels.
    float sub = mod(floor(gl_FragCoord.x), 3.0);
    vec3 grille = (sub < 0.5)
        ? vec3(1.022, 0.989, 0.989)
        : ((sub < 1.5) ? vec3(0.989, 1.022, 0.989) : vec3(0.989, 0.989, 1.022));
    grille = mix(vec3(1.0), grille, aa);

    return clamp(col * scan * grille, 0.0, 1.0);
}

vec3 sampleBackdrop(vec2 logicalUv) {
    vec2 bUv = (uBackdropReplace > 0.5)
        ? vUv
        : (logicalUv - uBackdropUvRect.xy) / max(uBackdropUvRect.zw, vec2(1e-5));
    vec3 col = texture(uBackdropTex, clamp(bUv, 0.0, 1.0)).rgb;
    return clamp(col * uFadeScale + uFadeOffset, 0.0, 1.0);
}

void main() {
    vec2 logicalUv = uSrcUvRect.xy + vUv * uSrcUvRect.zw;
    vec2 texelPos = logicalUv * uLogicalSize;
    vec2 texelFw = max(fwidth(texelPos), vec2(1e-4));

    if (uHasBackdrop > 0.5 && uBackdropReplace > 0.5) {
        vec3 bg = applyCrt(sampleBackdrop(logicalUv), texelPos.y, texelFw.y, 0.095);
        float d = (hash12(gl_FragCoord.xy) + hash12(gl_FragCoord.xy + 17.3) - 1.0) / 255.0;
        FragColor = vec4(clamp(bg + d, 0.0, 1.0), 1.0);
        return;
    }

    vec2 baseCell = floor(texelPos);
    vec2 f = texelPos - (baseCell + 0.5);
    vec2 invSize = 1.0 / uLogicalSize;
    vec2 centerUv = (baseCell + 0.5) * invSize;

    vec4 center = texture(uSceneTex, centerUv);

    // Punched alpha -> native high-res HD UI backdrop (e.g. mainmenu.png).
    if (center.a < 0.25 && uHasBackdrop > 0.5) {
        vec3 bg = applyCrt(sampleBackdrop(logicalUv), texelPos.y, texelFw.y, 0.095);
        FragColor = vec4(bg, 1.0);
        return;
    }

    // Crisp UI / text / outlines / cursors / emissive sprites: razor-sharp pixel-box sampling.
    if (center.a < 0.75 || uNearestMode > 0.5) {
        vec3 col = center.rgb;
        if (uNearestMode < 0.5 && center.a >= 0.25 && center.a < 0.75) {
            // Subtle sharp-bilinear anti-aliasing strictly between adjacent UI pixels.
            vec2 stepDir = sign(f);
            vec2 af = abs(f);
            vec2 fw = max(texelFw, vec2(0.05));
            vec2 w = clamp((af - (0.5 - 0.5 * fw)) / fw, 0.0, 0.5);
            vec4 nx = texture(uSceneTex, centerUv + vec2(stepDir.x * invSize.x, 0.0));
            vec4 ny = texture(uSceneTex, centerUv + vec2(0.0, stepDir.y * invSize.y));
            if (nx.a >= 0.25 && nx.a < 0.75) {
                col = mix(col, nx.rgb, w.x);
            }
            if (ny.a >= 0.25 && ny.a < 0.75) {
                col = mix(col, ny.rgb, w.y);
            }
        }
        col = applyCrt(col, texelPos.y, texelFw.y, 0.085);
        FragColor = vec4(col, 1.0);
        return;
    }

    // Map TrueColor pixel: 3x3 neighborhood isolated from UI/outline neighbors.
    vec3 c  = center.rgb;
    vec3 n  = pickMap(texture(uSceneTex, centerUv + vec2( 0.0, -invSize.y)), c);
    vec3 s  = pickMap(texture(uSceneTex, centerUv + vec2( 0.0,  invSize.y)), c);
    vec3 w  = pickMap(texture(uSceneTex, centerUv + vec2(-invSize.x,  0.0)), c);
    vec3 e  = pickMap(texture(uSceneTex, centerUv + vec2( invSize.x,  0.0)), c);

    float lumC = luma(c);
    float lumN = luma(n);
    float lumS = luma(s);
    float lumW = luma(w);
    float lumE = luma(e);

    float minLum = min(lumC, min(min(lumN, lumS), min(lumW, lumE)));
    float maxLum = max(lumC, max(max(lumN, lumS), max(lumW, lumE)));
    float contrast = maxLum - minLum;

    // Pick quadrant neighbor according to sub-pixel offset f in [-0.5, +0.5].
    vec2 qDir = vec2(f.x >= 0.0 ? 1.0 : -1.0, f.y >= 0.0 ? 1.0 : -1.0);
    vec2 af = abs(f); // [0..0.5]
    vec3 hNb = (qDir.x > 0.0) ? e : w;
    vec3 vNb = (qDir.y > 0.0) ? s : n;
    vec3 dNb = pickMap(texture(uSceneTex, centerUv + qDir * invSize), c);

    vec3 upscaled;
    if (contrast <= 0.04) {
        // Low-contrast shadow/penumbra: pure smooth bilinear interpolation (zero banding/aliasing).
        vec3 top = mix(c, hNb, af.x);
        vec3 bot = mix(vNb, dNb, af.x);
        upscaled = mix(top, bot, af.y);
    } else {
        // Edge-directed sub-pixel interpolation: blend preferentially along diagonal edges.
        float lumH = luma(hNb);
        float lumV = luma(vNb);
        float lumD = luma(dNb);
        float gradMain = abs(lumC - lumD);
        float gradAnti = abs(lumH - lumV);

        vec3 top = mix(c, hNb, af.x);
        vec3 bot = mix(vNb, dNb, af.x);
        vec3 bilin = mix(top, bot, af.y);

        float diagBias = clamp((gradAnti - gradMain) * 3.0, -1.0, 1.0);
        vec3 edgeGuide = (diagBias > 0.0)
            ? mix(c, dNb, 0.5 * (af.x + af.y))
            : mix(hNb, vNb, 0.5);
        upscaled = mix(bilin, edgeGuide, abs(diagBias) * 0.35 * (af.x + af.y));

        // Halo-free AMD FidelityFX CAS sharpening, ramped smoothly by texture contrast.
        if (uSharpen > 0.001) {
            float ramp = clamp((contrast - 0.03) / 0.10, 0.0, 1.0);
            float casAmt = uSharpen * 0.85 * ramp;
            vec3 minC = min(c, min(min(n, s), min(w, e)));
            vec3 maxC = max(c, max(max(n, s), max(w, e)));
            vec3 avgNb = 0.25 * (n + s + w + e);
            vec3 sharpened = upscaled + (c - avgNb) * casAmt;
            upscaled = clamp(sharpened, minC, maxC);
        }
    }

    // Additive multi-pass GPU emissive bloom (fires, monitors, slime, alarms), scaled by active fade.
    if (uBloomStrength > 0.001) {
        vec3 glow = texture(uBloomTex, logicalUv).rgb * uFadeScale;
        upscaled = min(upscaled + glow * uBloomStrength, vec3(1.0));
    }

    // Subtle filmic ACES tone mapping for rich cinematic depth without altering Fallout's palette.
    if (uToneMap > 0.001) {
        vec3 filmic = acesFilmic(upscaled * 1.08);
        upscaled = mix(upscaled, filmic, uToneMap);
    }

    // Subtle atmospheric vignette on map viewport.
    if (uVignette > 0.001) {
        vec2 dv = vUv - 0.5;
        float vig = 1.0 - dot(dv, dv) * uVignette * 2.2;
        upscaled *= clamp(vig, 0.72, 1.0);
    }

    // Optional band-limited retro CRT scanline + subtle aperture grille warmth.
    upscaled = applyCrt(upscaled, texelPos.y, texelFw.y, 0.13);

    // Triangular-PDF sub-LSB dither eliminates 8-bit panel banding in dark caves.
    float dither = (hash12(gl_FragCoord.xy) + hash12(gl_FragCoord.xy + 19.7) - 1.0) / 255.0;
    FragColor = vec4(clamp(upscaled + dither, 0.0, 1.0), 1.0);
}
)GLSL";

GLuint compileShader(const GlProcs& gl, GLenum type, const char* src)
{
    GLuint sh = gl.CreateShader(type);
    if (sh == 0) {
        return 0;
    }
    gl.ShaderSource(sh, 1, &src, NULL);
    gl.CompileShader(sh);
    GLint ok = 0;
    gl.GetShaderiv(sh, kGL_COMPILE_STATUS, &ok);
    if (ok == 0) {
        char log[512];
        GLsizei len = 0;
        gl.GetShaderInfoLog(sh, sizeof(log), &len, log);
        fprintf(stderr, "GlShaderPresenter shader compile error: %s\n", log);
        gl.DeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint linkProgram(const GlProcs& gl, const char* vertSrc, const char* fragSrc)
{
    GLuint vs = compileShader(gl, kGL_VERTEX_SHADER, vertSrc);
    if (vs == 0) {
        return 0;
    }
    GLuint fs = compileShader(gl, kGL_FRAGMENT_SHADER, fragSrc);
    if (fs == 0) {
        gl.DeleteShader(vs);
        return 0;
    }
    GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);

    GLint ok = 0;
    gl.GetProgramiv(prog, kGL_LINK_STATUS, &ok);
    if (ok == 0) {
        char log[512];
        GLsizei len = 0;
        gl.GetProgramInfoLog(prog, sizeof(log), &len, log);
        fprintf(stderr, "GlShaderPresenter link error: %s\n", log);
        gl.DeleteProgram(prog);
        return 0;
    }
    return prog;
}

} // namespace

struct GlShaderPresenter::Impl {
    SDL_Window* window = NULL;
    SDL_GLContext context = NULL;
    GlProcs gl;
    bool active = false;
    bool vsyncActive = false;
    int maxTexSize = 4096;
    int logicalW = 0;
    int logicalH = 0;
    GlShaderParams params;

    GLuint vao = 0;
    GLuint sceneTex = 0;
    GLuint emissiveTex = 0;
    int emissiveW = 0;
    int emissiveH = 0;
    bool hasEmissive = false;
    bool emissiveDirty = false;

    GLuint bloomFbo[2] = { 0, 0 };
    GLuint bloomTex[2] = { 0, 0 };
    int bloomW = 0;
    int bloomH = 0;

    GLuint bloomProg = 0;
    GLint uBloomTexLoc = -1;
    GLint uBloomStepLoc = -1;

    GLuint presentProg = 0;
    GLint uSceneLoc = -1;
    GLint uPresentBloomLoc = -1;
    GLint uBackdropLoc = -1;
    GLint uLogicalSizeLoc = -1;
    GLint uSrcUvRectLoc = -1;
    GLint uSharpenLoc = -1;
    GLint uBloomStrengthLoc = -1;
    GLint uToneMapLoc = -1;
    GLint uVignetteLoc = -1;
    GLint uCrtLoc = -1;
    GLint uNearestModeLoc = -1;
    GLint uHasBackdropLoc = -1;
    GLint uBackdropReplaceLoc = -1;
    GLint uBackdropUvRectLoc = -1;
    GLint uFadeScaleLoc = -1;
    GLint uFadeOffsetLoc = -1;

    std::unordered_map<std::string, GLuint> backdropCache;
    std::vector<std::string> backdropOrder;

    GLuint getOrLoadBackdropTex(const char* nativePath)
    {
        if (nativePath == NULL || nativePath[0] == '\0') {
            return 0;
        }
        std::string key(nativePath);
        auto it = backdropCache.find(key);
        if (it != backdropCache.end()) {
            return it->second;
        }

        PngImage img;
        if (!pngDecodeFile(nativePath, &img) || img.width <= 0 || img.height <= 0) {
            return 0;
        }

        // Keep at most 8 native HD backdrops in VRAM.
        if (backdropOrder.size() >= 8) {
            std::string oldest = backdropOrder.front();
            backdropOrder.erase(backdropOrder.begin());
            auto oit = backdropCache.find(oldest);
            if (oit != backdropCache.end()) {
                gl.DeleteTextures(1, &oit->second);
                backdropCache.erase(oit);
            }
        }

        GLuint tex = 0;
        gl.GenTextures(1, &tex);
        gl.BindTexture(kGL_TEXTURE_2D, tex);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MIN_FILTER, kGL_LINEAR);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MAG_FILTER, kGL_LINEAR);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_S, kGL_CLAMP_TO_EDGE);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_T, kGL_CLAMP_TO_EDGE);
        gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 4);
        gl.PixelStorei(kGL_UNPACK_ROW_LENGTH, 0);
        gl.TexImage2D(kGL_TEXTURE_2D, 0, kGL_RGBA8, img.width, img.height, 0, kGL_RGBA, kGL_UNSIGNED_BYTE, img.rgba.data());

        backdropCache[key] = tex;
        backdropOrder.push_back(key);
        return tex;
    }

    void runBloomPasses()
    {
        if (!hasEmissive || !emissiveDirty || bloomProg == 0 || bloomW <= 0 || bloomH <= 0) {
            return;
        }
        emissiveDirty = false;

        gl.UseProgram(bloomProg);
        gl.Uniform1i(uBloomTexLoc, 0);
        gl.Viewport(0, 0, bloomW, bloomH);
        gl.BindVertexArray(vao);
        gl.ActiveTexture(kGL_TEXTURE0);

        // Pass 1H: emissiveTex -> bloomFbo[0]
        gl.BindFramebuffer(kGL_FRAMEBUFFER, bloomFbo[0]);
        gl.BindTexture(kGL_TEXTURE_2D, emissiveTex);
        gl.Uniform2f(uBloomStepLoc, 1.0f / static_cast<float>(bloomW), 0.0f);
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);

        // Pass 1V: bloomTex[0] -> bloomFbo[1]
        gl.BindFramebuffer(kGL_FRAMEBUFFER, bloomFbo[1]);
        gl.BindTexture(kGL_TEXTURE_2D, bloomTex[0]);
        gl.Uniform2f(uBloomStepLoc, 0.0f, 1.0f / static_cast<float>(bloomH));
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);

        // Pass 2H: wider smooth halo bloomTex[1] -> bloomFbo[0]
        gl.BindFramebuffer(kGL_FRAMEBUFFER, bloomFbo[0]);
        gl.BindTexture(kGL_TEXTURE_2D, bloomTex[1]);
        gl.Uniform2f(uBloomStepLoc, 1.75f / static_cast<float>(bloomW), 0.0f);
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);

        // Pass 2V: bloomTex[0] -> bloomFbo[1] (final silky bloom result)
        gl.BindFramebuffer(kGL_FRAMEBUFFER, bloomFbo[1]);
        gl.BindTexture(kGL_TEXTURE_2D, bloomTex[0]);
        gl.Uniform2f(uBloomStepLoc, 0.0f, 1.75f / static_cast<float>(bloomH));
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);

        gl.BindFramebuffer(kGL_FRAMEBUFFER, 0);
    }
};

GlShaderPresenter::GlShaderPresenter()
    : _impl(new Impl())
{
}

GlShaderPresenter::~GlShaderPresenter()
{
    shutdown();
    delete _impl;
}

void GlShaderPresenter::configureWindowAttributes()
{
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
}

bool GlShaderPresenter::init(SDL_Window* window, int logicalW, int logicalH, bool vsync, const GlShaderParams& params)
{
    shutdown();
    if (window == NULL || logicalW <= 0 || logicalH <= 0) {
        return false;
    }

    _impl->window = window;
    _impl->logicalW = logicalW;
    _impl->logicalH = logicalH;
    _impl->params = params;

    _impl->context = SDL_GL_CreateContext(window);
    if (_impl->context == NULL) {
        return false;
    }
    if (SDL_GL_MakeCurrent(window, _impl->context) != 0) {
        shutdown();
        return false;
    }

    if (!loadAllGlProcs(_impl->gl)) {
        shutdown();
        return false;
    }

    GlProcs& gl = _impl->gl;
    gl.GetIntegerv(kGL_MAX_TEXTURE_SIZE, &_impl->maxTexSize);
    if (_impl->maxTexSize <= 0) {
        _impl->maxTexSize = 4096;
    }

    if (vsync) {
        _impl->vsyncActive = (SDL_GL_SetSwapInterval(1) == 0);
    } else {
        SDL_GL_SetSwapInterval(0);
        _impl->vsyncActive = false;
    }

    _impl->bloomProg = linkProgram(gl, kBloomVertSrc, kBloomBlurFragSrc);
    _impl->presentProg = linkProgram(gl, kFullscreenVertSrc, kPresentFragSrc);
    if (_impl->bloomProg == 0 || _impl->presentProg == 0) {
        shutdown();
        return false;
    }

    _impl->uBloomTexLoc = gl.GetUniformLocation(_impl->bloomProg, "uTex");
    _impl->uBloomStepLoc = gl.GetUniformLocation(_impl->bloomProg, "uTexelStep");

    _impl->uSceneLoc = gl.GetUniformLocation(_impl->presentProg, "uSceneTex");
    _impl->uPresentBloomLoc = gl.GetUniformLocation(_impl->presentProg, "uBloomTex");
    _impl->uBackdropLoc = gl.GetUniformLocation(_impl->presentProg, "uBackdropTex");
    _impl->uLogicalSizeLoc = gl.GetUniformLocation(_impl->presentProg, "uLogicalSize");
    _impl->uSrcUvRectLoc = gl.GetUniformLocation(_impl->presentProg, "uSrcUvRect");
    _impl->uSharpenLoc = gl.GetUniformLocation(_impl->presentProg, "uSharpen");
    _impl->uBloomStrengthLoc = gl.GetUniformLocation(_impl->presentProg, "uBloomStrength");
    _impl->uToneMapLoc = gl.GetUniformLocation(_impl->presentProg, "uToneMap");
    _impl->uVignetteLoc = gl.GetUniformLocation(_impl->presentProg, "uVignette");
    _impl->uCrtLoc = gl.GetUniformLocation(_impl->presentProg, "uCrt");
    _impl->uNearestModeLoc = gl.GetUniformLocation(_impl->presentProg, "uNearestMode");
    _impl->uHasBackdropLoc = gl.GetUniformLocation(_impl->presentProg, "uHasBackdrop");
    _impl->uBackdropReplaceLoc = gl.GetUniformLocation(_impl->presentProg, "uBackdropReplace");
    _impl->uBackdropUvRectLoc = gl.GetUniformLocation(_impl->presentProg, "uBackdropUvRect");
    _impl->uFadeScaleLoc = gl.GetUniformLocation(_impl->presentProg, "uFadeScale");
    _impl->uFadeOffsetLoc = gl.GetUniformLocation(_impl->presentProg, "uFadeOffset");

    gl.GenVertexArrays(1, &_impl->vao);

    // 1x logical RGBA8 scene texture (4x smaller than CPU 2x texture).
    std::vector<uint32_t> zeros(static_cast<size_t>(logicalW) * static_cast<size_t>(logicalH), 0u);
    gl.GenTextures(1, &_impl->sceneTex);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->sceneTex);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MIN_FILTER, kGL_NEAREST);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MAG_FILTER, kGL_NEAREST);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_S, kGL_CLAMP_TO_EDGE);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_T, kGL_CLAMP_TO_EDGE);
    gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(kGL_UNPACK_ROW_LENGTH, 0);
    gl.TexImage2D(kGL_TEXTURE_2D, 0, kGL_RGBA8, logicalW, logicalH, 0, kGL_RGBA, kGL_UNSIGNED_BYTE, zeros.data());

    // Half-res emissive input texture.
    _impl->emissiveW = std::max(1, (logicalW + 1) / 2);
    _impl->emissiveH = std::max(1, (logicalH + 1) / 2);
    std::vector<unsigned char> zeroRgb(static_cast<size_t>(_impl->emissiveW) * static_cast<size_t>(_impl->emissiveH) * 3u, 0);
    gl.GenTextures(1, &_impl->emissiveTex);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->emissiveTex);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MIN_FILTER, kGL_LINEAR);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MAG_FILTER, kGL_LINEAR);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_S, kGL_CLAMP_TO_EDGE);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_T, kGL_CLAMP_TO_EDGE);
    gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(kGL_TEXTURE_2D, 0, kGL_RGB8, _impl->emissiveW, _impl->emissiveH, 0, kGL_RGB, kGL_UNSIGNED_BYTE, zeroRgb.data());

    // 1/4-res ping-pong FBOs for silky multi-pass GPU bloom.
    _impl->bloomW = std::max(1, (logicalW + 3) / 4);
    _impl->bloomH = std::max(1, (logicalH + 3) / 4);
    gl.GenFramebuffers(2, _impl->bloomFbo);
    gl.GenTextures(2, _impl->bloomTex);
    for (int i = 0; i < 2; ++i) {
        gl.BindTexture(kGL_TEXTURE_2D, _impl->bloomTex[i]);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MIN_FILTER, kGL_LINEAR);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MAG_FILTER, kGL_LINEAR);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_S, kGL_CLAMP_TO_EDGE);
        gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_T, kGL_CLAMP_TO_EDGE);
        gl.TexImage2D(kGL_TEXTURE_2D, 0, kGL_RGB8, _impl->bloomW, _impl->bloomH, 0, kGL_RGB, kGL_UNSIGNED_BYTE, NULL);
        gl.BindFramebuffer(kGL_FRAMEBUFFER, _impl->bloomFbo[i]);
        gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0, kGL_TEXTURE_2D, _impl->bloomTex[i], 0);
        if (gl.CheckFramebufferStatus(kGL_FRAMEBUFFER) != kGL_FRAMEBUFFER_COMPLETE) {
            gl.BindFramebuffer(kGL_FRAMEBUFFER, 0);
            shutdown();
            return false;
        }
    }
    gl.BindFramebuffer(kGL_FRAMEBUFFER, 0);

    gl.Disable(kGL_DEPTH_TEST);
    gl.Disable(kGL_CULL_FACE);
    gl.Disable(kGL_BLEND);

    _impl->active = true;
    return true;
}

void GlShaderPresenter::shutdown()
{
    if (_impl->context != NULL) {
        if (_impl->window != NULL) {
            SDL_GL_MakeCurrent(_impl->window, _impl->context);
        }
        GlProcs& gl = _impl->gl;
        for (auto& kv : _impl->backdropCache) {
            if (kv.second != 0 && gl.DeleteTextures != NULL) {
                gl.DeleteTextures(1, &kv.second);
            }
        }
        _impl->backdropCache.clear();
        _impl->backdropOrder.clear();

        if (gl.DeleteFramebuffers != NULL) {
            if (_impl->bloomFbo[0] != 0 || _impl->bloomFbo[1] != 0) {
                gl.DeleteFramebuffers(2, _impl->bloomFbo);
                _impl->bloomFbo[0] = 0;
                _impl->bloomFbo[1] = 0;
            }
        }
        if (gl.DeleteTextures != NULL) {
            if (_impl->bloomTex[0] != 0 || _impl->bloomTex[1] != 0) {
                gl.DeleteTextures(2, _impl->bloomTex);
                _impl->bloomTex[0] = 0;
                _impl->bloomTex[1] = 0;
            }
            if (_impl->emissiveTex != 0) {
                gl.DeleteTextures(1, &_impl->emissiveTex);
                _impl->emissiveTex = 0;
            }
            if (_impl->sceneTex != 0) {
                gl.DeleteTextures(1, &_impl->sceneTex);
                _impl->sceneTex = 0;
            }
        }
        if (gl.DeleteVertexArrays != NULL && _impl->vao != 0) {
            gl.DeleteVertexArrays(1, &_impl->vao);
            _impl->vao = 0;
        }
        if (gl.DeleteProgram != NULL) {
            if (_impl->bloomProg != 0) {
                gl.DeleteProgram(_impl->bloomProg);
                _impl->bloomProg = 0;
            }
            if (_impl->presentProg != 0) {
                gl.DeleteProgram(_impl->presentProg);
                _impl->presentProg = 0;
            }
        }
        SDL_GL_DeleteContext(_impl->context);
        _impl->context = NULL;
    }

    _impl->window = NULL;
    _impl->active = false;
    _impl->vsyncActive = false;
    _impl->hasEmissive = false;
    _impl->emissiveDirty = false;
}

bool GlShaderPresenter::isActive() const
{
    return _impl->active;
}

bool GlShaderPresenter::isVsyncActive() const
{
    return _impl->vsyncActive;
}

int GlShaderPresenter::maxTextureSize() const
{
    return _impl->maxTexSize;
}

void GlShaderPresenter::setParams(const GlShaderParams& params)
{
    _impl->params = params;
}

void GlShaderPresenter::uploadSceneRect(int x, int y, int w, int h, const uint32_t* rgbaPixels, int stridePixels)
{
    if (!_impl->active || rgbaPixels == NULL || w <= 0 || h <= 0) {
        return;
    }
    GlProcs& gl = _impl->gl;
    gl.ActiveTexture(kGL_TEXTURE0);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->sceneTex);
    gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(kGL_UNPACK_ROW_LENGTH, stridePixels);
    gl.TexSubImage2D(kGL_TEXTURE_2D, 0, x, y, w, h, kGL_RGBA, kGL_UNSIGNED_BYTE, rgbaPixels);
    gl.PixelStorei(kGL_UNPACK_ROW_LENGTH, 0);
}

void GlShaderPresenter::uploadEmissiveMap(int w, int h, const unsigned char* rgb24, bool hasEmissive)
{
    if (!_impl->active) {
        return;
    }
    _impl->hasEmissive = hasEmissive && rgb24 != NULL && w == _impl->emissiveW && h == _impl->emissiveH;
    if (!_impl->hasEmissive) {
        return;
    }
    GlProcs& gl = _impl->gl;
    gl.ActiveTexture(kGL_TEXTURE1);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->emissiveTex);
    gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 1);
    gl.PixelStorei(kGL_UNPACK_ROW_LENGTH, 0);
    gl.TexSubImage2D(kGL_TEXTURE_2D, 0, 0, 0, w, h, kGL_RGB, kGL_UNSIGNED_BYTE, rgb24);
    _impl->emissiveDirty = true;
}

void GlShaderPresenter::present(
    const SDL_Rect& srcRect,
    int outW,
    int outH,
    const char* backdropNativePath,
    int backdropX,
    int backdropY,
    int backdropW,
    int backdropH,
    bool backdropReplaceScreen,
    const TrueColorFadeTransform& fade)
{
    if (!_impl->active || outW <= 0 || outH <= 0 || srcRect.w <= 0 || srcRect.h <= 0) {
        return;
    }

    GlProcs& gl = _impl->gl;

    const bool useBloom = _impl->params.bloomEnabled && _impl->hasEmissive;
    if (useBloom) {
        _impl->runBloomPasses();
    }

    // Compute aspect-preserving letterbox/pillarbox destination viewport.
    SDL_Rect destRect;
    if (_impl->params.scaleFilter == VIDEO_SCALE_FILTER_INTEGER) {
        int k = std::min(outW / srcRect.w, outH / srcRect.h);
        if (k < 1) {
            k = 1;
        }
        destRect.w = srcRect.w * k;
        destRect.h = srcRect.h * k;
        destRect.x = (outW - destRect.w) / 2;
        destRect.y = (outH - destRect.h) / 2;
    } else {
        double scaleX = static_cast<double>(outW) / static_cast<double>(srcRect.w);
        double scaleY = static_cast<double>(outH) / static_cast<double>(srcRect.h);
        double scale = std::min(scaleX, scaleY);
        destRect.w = std::max(1, static_cast<int>(std::lround(srcRect.w * scale)));
        destRect.h = std::max(1, static_cast<int>(std::lround(srcRect.h * scale)));
        destRect.x = (outW - destRect.w) / 2;
        destRect.y = (outH - destRect.h) / 2;
    }

    gl.BindFramebuffer(kGL_FRAMEBUFFER, 0);
    gl.Viewport(0, 0, outW, outH);
    gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl.Clear(kGL_COLOR_BUFFER_BIT);

    // OpenGL viewport origin is bottom-left.
    gl.Viewport(destRect.x, outH - (destRect.y + destRect.h), destRect.w, destRect.h);

    GLuint backdropTex = _impl->getOrLoadBackdropTex(backdropNativePath);

    gl.UseProgram(_impl->presentProg);
    gl.ActiveTexture(kGL_TEXTURE0);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->sceneTex);
    gl.Uniform1i(_impl->uSceneLoc, 0);

    gl.ActiveTexture(kGL_TEXTURE1);
    gl.BindTexture(kGL_TEXTURE_2D, _impl->bloomTex[1]);
    gl.Uniform1i(_impl->uPresentBloomLoc, 1);

    gl.ActiveTexture(kGL_TEXTURE2);
    gl.BindTexture(kGL_TEXTURE_2D, backdropTex != 0 ? backdropTex : _impl->sceneTex);
    gl.Uniform1i(_impl->uBackdropLoc, 2);

    float lw = static_cast<float>(_impl->logicalW);
    float lh = static_cast<float>(_impl->logicalH);
    gl.Uniform2f(_impl->uLogicalSizeLoc, lw, lh);
    gl.Uniform4f(
        _impl->uSrcUvRectLoc,
        static_cast<float>(srcRect.x) / lw,
        static_cast<float>(srcRect.y) / lh,
        static_cast<float>(srcRect.w) / lw,
        static_cast<float>(srcRect.h) / lh);

    float sharp = static_cast<float>(std::clamp(_impl->params.sharpenStrength, 0, 100)) / 100.0f;
    gl.Uniform1f(_impl->uSharpenLoc, sharp);
    gl.Uniform1f(_impl->uBloomStrengthLoc, useBloom ? 0.85f : 0.0f);
    gl.Uniform1f(_impl->uToneMapLoc, _impl->params.filmicToneMap ? 0.30f : 0.0f);
    gl.Uniform1f(_impl->uVignetteLoc, _impl->params.vignetteEnabled ? 0.16f : 0.0f);
    gl.Uniform1f(_impl->uCrtLoc, _impl->params.crtEffect ? 1.0f : 0.0f);
    gl.Uniform1f(
        _impl->uNearestModeLoc,
        (_impl->params.scaleFilter == VIDEO_SCALE_FILTER_NEAREST
            || _impl->params.scaleFilter == VIDEO_SCALE_FILTER_INTEGER)
            ? 1.0f
            : 0.0f);

    gl.Uniform1f(_impl->uHasBackdropLoc, backdropTex != 0 ? 1.0f : 0.0f);
    gl.Uniform1f(_impl->uBackdropReplaceLoc, (backdropTex != 0 && backdropReplaceScreen) ? 1.0f : 0.0f);
    gl.Uniform4f(
        _impl->uBackdropUvRectLoc,
        static_cast<float>(backdropX) / lw,
        static_cast<float>(backdropY) / lh,
        static_cast<float>(std::max(1, backdropW)) / lw,
        static_cast<float>(std::max(1, backdropH)) / lh);
    gl.Uniform3f(
        _impl->uFadeScaleLoc,
        static_cast<float>(fade.scaleR) / 256.0f,
        static_cast<float>(fade.scaleG) / 256.0f,
        static_cast<float>(fade.scaleB) / 256.0f);
    gl.Uniform3f(
        _impl->uFadeOffsetLoc,
        static_cast<float>(fade.offsetR) / 255.0f,
        static_cast<float>(fade.offsetG) / 255.0f,
        static_cast<float>(fade.offsetB) / 255.0f);

    gl.BindVertexArray(_impl->vao);
    gl.DrawArrays(kGL_TRIANGLES, 0, 3);

    SDL_GL_SwapWindow(_impl->window);
}

} // namespace fallout

// Presentation of the PS2 frame on the host window.
//
// The runtime hands us the latched PS2 display buffer (typically 640x448 or
// 640x512 for PAL) and we draw it into the window:
//
//   aspect  original -> 4:3 pillarbox (the image the PS2 sends to a TV)
//           stretch  -> fill the window
//           integer  -> largest whole-number multiple, square pixels
//   filter  nearest / bilinear / fsr1
//
// FSR 1 runs two passes: EASU (edge-adaptive upscale to the output rectangle)
// then RCAS (contrast-adaptive sharpening). This is a spatial upscaler working
// on the final image only; it improves clarity but cannot add real detail. True
// high internal resolution (4K rendering) needs the GPU GS renderer described
// in docs/ROADMAP.md, and FSR then becomes the final scaling step.
#include "video.h"
#include "frame_gen.h"
#include "input.h"
#include "overlay.h"

#include "rlgl.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace gow2::video
{
    namespace
    {
        // Shared vertex stage is raylib's default; only fragment shaders here.
        // GLSL 330 matches raylib's desktop OpenGL 3.3 backend.
        constexpr const char *kEasuFs = R"(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec2 srcSize;   // valid region of the source, in texels
out vec4 finalColor;

ivec2 clampTap(ivec2 p) { return clamp(p, ivec2(0), ivec2(srcSize) - 1); }
vec3 tap(ivec2 base, int x, int y) { return texelFetch(texture0, clampTap(base + ivec2(x, y)), 0).rgb; }
float luma(vec3 c) { return c.g + 0.5 * (c.r + c.b); }

// Accumulates gradient direction and edge "length" for one corner of the 2x2 quad.
void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e) {
    float dc = d - c, cb = c - b;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 0.0 ? 1.0 / lenX : 0.0;
    float dirX = d - b;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    dir.x += dirX * w;
    len += lenX * lenX * w;

    float ec = e - c, ca = c - a;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 0.0 ? 1.0 / lenY : 0.0;
    float dirY = e - a;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    dir.y += dirY * w;
    len += lenY * lenY * w;
}

// Lanczos-2-like lobe, stretched along the detected edge.
void accumulate(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c) {
    vec2 v = vec2(dot(off, dir), dot(off, vec2(-dir.y, dir.x))) * len2;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 1.5625 * wB - 0.5625;
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main() {
    vec2 pp = fragTexCoord * vec2(textureSize(texture0, 0)) - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
    ivec2 base = ivec2(fp);

    //    b c
    //  e f g h
    //  i j k l
    //    n o
    vec3 b = tap(base, 0, -1), c = tap(base, 1, -1);
    vec3 e = tap(base, -1, 0), f = tap(base, 0, 0), g = tap(base, 1, 0), h = tap(base, 2, 0);
    vec3 i = tap(base, -1, 1), j = tap(base, 0, 1), k = tap(base, 1, 1), l = tap(base, 2, 1);
    vec3 n = tap(base, 0, 2), o = tap(base, 1, 2);

    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);
    float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    edge(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    edge(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);

    float dirR = dot(dir, dir);
    bool isFlat = dirR < (1.0 / 32768.0);
    dir = isFlat ? vec2(1.0, 0.0) : dir * inversesqrt(dirR);

    len = len * 0.5;
    len *= len;
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    accumulate(aC, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    accumulate(aC, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    accumulate(aC, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
    accumulate(aC, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    accumulate(aC, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    accumulate(aC, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    accumulate(aC, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    accumulate(aC, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    accumulate(aC, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    accumulate(aC, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    accumulate(aC, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    accumulate(aC, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);

    // De-ring: never leave the range of the four nearest texels.
    vec3 mn = min(min(f, g), min(j, k));
    vec3 mx = max(max(f, g), max(j, k));
    vec3 color = clamp(aC / max(aW, 1e-5), mn, mx);
    finalColor = vec4(color, 1.0);
}
)";

        constexpr const char *kRcasFs = R"(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform float sharpness; // exp2(-stops), 1.0 = maximum
out vec4 finalColor;

void main() {
    ivec2 size = textureSize(texture0, 0);
    ivec2 p = ivec2(fragTexCoord * vec2(size));
    p = clamp(p, ivec2(0), size - 1);
    //   b
    // d e f
    //   h
    vec3 b = texelFetch(texture0, clamp(p + ivec2(0, -1), ivec2(0), size - 1), 0).rgb;
    vec3 d = texelFetch(texture0, clamp(p + ivec2(-1, 0), ivec2(0), size - 1), 0).rgb;
    vec3 e = texelFetch(texture0, p, 0).rgb;
    vec3 f = texelFetch(texture0, clamp(p + ivec2(1, 0), ivec2(0), size - 1), 0).rgb;
    vec3 h = texelFetch(texture0, clamp(p + ivec2(0, 1), ivec2(0), size - 1), 0).rgb;

    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    // Largest negative lobe that keeps the result inside [0, 1] per channel.
    vec3 hitMin = mn4 / max(4.0 * mx4, 1e-5);
    vec3 hitMax = (1.0 - mx4) / min(4.0 * mn4 - 4.0, -1e-5);
    vec3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-0.1875, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * sharpness;
    vec3 color = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    finalColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
)";

        struct State
        {
            Settings settings;
            Shader easu{};
            Shader rcas{};
            int easuSrcSizeLoc = -1;
            int rcasSharpnessLoc = -1;
            bool shadersReady = false;
            RenderTexture2D upscaled{};
            int upscaledW = 0, upscaledH = 0;
        };

        State g;

        Rectangle destinationRect(float srcW, float srcH)
        {
            const float sw = float(GetScreenWidth());
            const float sh = float(GetScreenHeight());
            float dw = sw, dh = sh;
            switch (g.settings.aspect)
            {
            case AspectMode::Stretch:
                break;
            case AspectMode::Integer:
            {
                const float scale = std::max(1.0f, std::floor(std::min(sw / srcW, sh / srcH)));
                dw = srcW * scale;
                dh = srcH * scale;
                break;
            }
            case AspectMode::Original:
            default:
            {
                // The PS2 always fills a 4:3 TV picture, whatever its framebuffer size.
                constexpr float kAspect = 4.0f / 3.0f;
                if (sw / sh > kAspect)
                {
                    dh = sh;
                    dw = sh * kAspect;
                }
                else
                {
                    dw = sw;
                    dh = sw / kAspect;
                }
                break;
            }
            }
            dw = std::round(dw);
            dh = std::round(dh);
            return Rectangle{std::round((sw - dw) * 0.5f), std::round((sh - dh) * 0.5f), dw, dh};
        }

        void ensureUpscaleTarget(int w, int h)
        {
            if (g.upscaledW == w && g.upscaledH == h && g.upscaled.id != 0)
                return;
            if (g.upscaled.id != 0)
                UnloadRenderTexture(g.upscaled);
            g.upscaled = LoadRenderTexture(w, h);
            SetTextureFilter(g.upscaled.texture, TEXTURE_FILTER_POINT);
            g.upscaledW = w;
            g.upscaledH = h;
        }
    }

    void configure(const Settings &settings) { g.settings = settings; }

    void onWindowCreated(void * /*user*/)
    {
        if (g.settings.fullscreen && !IsWindowFullscreen())
            ToggleBorderlessWindowed();

        g.easu = LoadShaderFromMemory(nullptr, kEasuFs);
        g.rcas = LoadShaderFromMemory(nullptr, kRcasFs);
        g.shadersReady = IsShaderValid(g.easu) && IsShaderValid(g.rcas);
        if (g.shadersReady)
        {
            g.easuSrcSizeLoc = GetShaderLocation(g.easu, "srcSize");
            g.rcasSharpnessLoc = GetShaderLocation(g.rcas, "sharpness");
        }
        else if (g.settings.filter == UpscaleFilter::Fsr1)
        {
            TraceLog(LOG_WARNING, "GOW2: FSR shaders failed to compile, falling back to bilinear");
        }
    }

    namespace
    {
        void drawFrame(const Texture2D &frame, float srcW, float srcH);
    }

    bool present(const Texture2D &frame, float srcW, float srcH, void * /*user*/)
    {
        // Runs on the main thread every host frame, so input is polled here too.
        input::update();

        // The runtime opens the audio device with the window; apply [audio] master_volume once it exists.
        static bool s_volumeApplied = false;
        if (!s_volumeApplied && IsAudioDeviceReady())
        {
            SetMasterVolume(g.settings.masterVolume);
            s_volumeApplied = true;
        }

        // Alt+Enter / F11 toggle fullscreen.
        if (IsKeyPressed(KEY_F11) || ((IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) && IsKeyPressed(KEY_ENTER)))
            ToggleBorderlessWindowed();
        // F3: performance monitor. F4: frame generation off / 2x / 3x.
        if (IsKeyPressed(KEY_F3))
            overlay::toggle();
        if (IsKeyPressed(KEY_F4))
            framegen::cycleMultiplier();

        // GOW2_SCREENSHOT=<folder>: dump the raw PS2 frame every 5 s (bring-up aid:
        // lets a headless test run show what the game is drawing).
        // GOW2_SCREENSHOT_WINDOW=1 saves the whole window too (overlays included).
        static const char *s_shotDir = std::getenv("GOW2_SCREENSHOT");
        static const bool s_shotWindow = std::getenv("GOW2_SCREENSHOT_WINDOW") != nullptr;
        bool shot = false;
        static int s_shotIndex = 0;
        if (s_shotDir)
        {
            static double s_nextShot = 2.0;
            if (GetTime() >= s_nextShot)
            {
                shot = true;
                s_nextShot = GetTime() + 5.0;
                Image img = LoadImageFromTexture(frame);
                ImageCrop(&img, Rectangle{0, 0, srcW, srcH});
                const std::string file = std::string(s_shotDir) + "/frame_" + std::to_string(s_shotIndex++) + ".png";
                ExportImage(img, file.c_str());
                UnloadImage(img);
            }
        }

        drawFrame(framegen::frameToShow(frame, static_cast<int>(srcW), static_cast<int>(srcH)), srcW, srcH);
        overlay::draw();
        if (shot && s_shotWindow)
        {
            rlDrawRenderBatchActive();
            Image window = LoadImageFromScreen();
            const std::string file = std::string(s_shotDir) + "/window_" + std::to_string(s_shotIndex - 1) + ".png";
            ExportImage(window, file.c_str());
            UnloadImage(window);
        }
        return true;
    }

    namespace
    {
    void drawFrame(const Texture2D &frame, float srcW, float srcH)
    {
        const Rectangle dst = destinationRect(srcW, srcH);
        const Rectangle src{0.0f, 0.0f, srcW, srcH};

        const bool useFsr = g.settings.filter == UpscaleFilter::Fsr1 && g.shadersReady &&
                            (dst.width > srcW || dst.height > srcH);
        if (!useFsr)
        {
            SetTextureFilter(frame, g.settings.filter == UpscaleFilter::Nearest ? TEXTURE_FILTER_POINT
                                                                                 : TEXTURE_FILTER_BILINEAR);
            DrawTexturePro(frame, src, dst, Vector2{0, 0}, 0.0f, WHITE);
            return;
        }

        // Pass 1: EASU, source region -> output-sized target. We are inside the
        // runtime's BeginDrawing(), so close that batch, draw off-screen, resume.
        ensureUpscaleTarget(int(dst.width), int(dst.height));
        const float srcSize[2] = {srcW, srcH};
        SetShaderValue(g.easu, g.easuSrcSizeLoc, srcSize, SHADER_UNIFORM_VEC2);
        BeginTextureMode(g.upscaled);
        ClearBackground(BLACK);
        BeginShaderMode(g.easu);
        DrawTexturePro(frame, src, Rectangle{0, 0, dst.width, dst.height}, Vector2{0, 0}, 0.0f, WHITE);
        EndShaderMode();
        EndTextureMode();

        // Pass 2: RCAS straight to the window. Render textures are stored
        // bottom-up, hence the negative source height.
        const float sharpness = std::exp2(-g.settings.fsrSharpness);
        SetShaderValue(g.rcas, g.rcasSharpnessLoc, &sharpness, SHADER_UNIFORM_FLOAT);
        BeginShaderMode(g.rcas);
        DrawTexturePro(g.upscaled.texture, Rectangle{0, 0, dst.width, -dst.height}, dst, Vector2{0, 0}, 0.0f, WHITE);
        EndShaderMode();
    }
    }

    void onShutdown(void * /*user*/)
    {
        framegen::shutdown();
        if (g.upscaled.id != 0)
            UnloadRenderTexture(g.upscaled);
        if (g.shadersReady)
        {
            UnloadShader(g.easu);
            UnloadShader(g.rcas);
        }
        g = State{};
    }
}

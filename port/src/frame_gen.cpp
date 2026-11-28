// Frame generation by motion-compensated interpolation of the finished PS2 frames, on the GPU.
//
// Playback: the game thread stamps each new display frame. The main thread keeps the last few and shows the
// game a short, steady time behind: for every picture it takes the game moment `delay` before the picture
// appears and makes it from the two frames around that moment. Pictures come at an even rate (60 a second, or
// up to the monitor's refresh rate) however unevenly the game finishes frames, so motion keeps a constant
// speed. The delay follows recent frame times (about one slow frame plus a margin) and is nudged so that real
// frames land exactly on a picture. If a frame is later than the delay allows, motion is carried on briefly.
//
// Motion: bilateral block matching on a luma pyramid, coarse to fine. For each point of the in-between
// picture it finds the motion v for which the previous frame at -v/2 matches the next at +v/2, so the warped
// picture has no holes. A 3x3 median removes stray vectors after each level. Where the two warped samples
// still disagree (something appeared or disappeared, or a camera cut) the nearer real frame is shown.
#include "frame_gen.h"

#include "rlgl.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <utility>

namespace gow2::framegen
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using Ms = std::chrono::duration<double, std::milli>;

        constexpr int kBuffer = 5;                  // game frames kept, the newest included
        constexpr double kPrepareMs = 3.0;          // time to make a picture ahead of its slot
        constexpr double kStartDelayMs = 40.0;
        constexpr double kMinDelayMs = 20.0, kMaxDelayMs = 60.0;
        constexpr double kMaxAhead = 0.35;          // how far past the newest frame motion is carried on (frames)
        constexpr double kNoGameFramesMs = 100.0;   // this long without one: a screen outside the game's loop
        constexpr double kSnap = 0.08;              // this close to a real frame, show the real one

        // GLSL 330, matching raylib's desktop OpenGL 3.3. Every pass addresses pixels by gl_FragCoord, so the
        // textures keep the upload's layout (first row = top of the picture) from end to end.
        constexpr const char *kCopyFs = R"(#version 330
uniform sampler2D source;
out vec4 finalColor;
void main() { finalColor = vec4(texelFetch(source, ivec2(gl_FragCoord.xy), 0).rgb, 1.0); }
)";

        // Halves a picture to a luma level: each output pixel is the average of a 2x2 block.
        constexpr const char *kHalveFs = R"(#version 330
uniform sampler2D source;
uniform vec2 sourceSize;
out vec4 finalColor;
void main() {
    vec3 c = texture(source, gl_FragCoord.xy * 2.0 / sourceSize).rgb;
    float l = dot(c, vec3(0.299, 0.587, 0.114));
    finalColor = vec4(l, l, l, 1.0);
}
)";

        constexpr const char *kMatchFs = R"(#version 330
uniform sampler2D previousLuma;
uniform sampler2D currentLuma;
uniform sampler2D coarseFlow; // motion from the previous to the current frame, in full-size pixels
uniform vec2 levelSize;
uniform float scale;          // full-size pixels per pixel of this level
uniform int radius;
uniform int hasCoarse;
out vec4 finalColor;

float mismatch(vec2 q, vec2 v) {
    vec2 h = 0.5 * v / scale;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec2 o = vec2(x, y);
            sum += abs(texture(previousLuma, (q - h + o) / levelSize).r - texture(currentLuma, (q + h + o) / levelSize).r);
        }
    return sum / 9.0;
}

void consider(vec2 q, vec2 v, float penalty, inout vec2 best, inout float bestScore) {
    float score = mismatch(q, v) + penalty;
    if (score < bestScore) { bestScore = score; best = v; }
}

void main() {
    vec2 q = gl_FragCoord.xy;
    vec2 uv = q / levelSize;
    vec2 predicted = hasCoarse != 0 ? texture(coarseFlow, uv).xy : vec2(0.0);
    vec2 best = predicted;
    float bestScore = mismatch(q, predicted);
    // No motion, slightly favoured: the HUD and still scenery must not drift.
    consider(q, vec2(0.0), -0.004, best, bestScore);
    if (hasCoarse != 0) {
        // Motion found one coarse pixel away, so a good estimate spreads into its surroundings.
        vec2 step = 2.0 / levelSize;
        consider(q, texture(coarseFlow, uv + vec2(step.x, 0.0)).xy, 0.002, best, bestScore);
        consider(q, texture(coarseFlow, uv - vec2(step.x, 0.0)).xy, 0.002, best, bestScore);
        consider(q, texture(coarseFlow, uv + vec2(0.0, step.y)).xy, 0.002, best, bestScore);
        consider(q, texture(coarseFlow, uv - vec2(0.0, step.y)).xy, 0.002, best, bestScore);
    }
    for (int y = -radius; y <= radius; ++y)
        for (int x = -radius; x <= radius; ++x)
            if (x != 0 || y != 0)
                consider(q, predicted + vec2(x, y) * scale, 0.0025 * length(vec2(x, y)), best, bestScore);

    // Sub-pixel position from a parabola through the neighbouring scores.
    float centre = mismatch(q, best);
    float left = mismatch(q, best - vec2(scale, 0.0)), right = mismatch(q, best + vec2(scale, 0.0));
    float up = mismatch(q, best - vec2(0.0, scale)), down = mismatch(q, best + vec2(0.0, scale));
    vec2 offset = vec2(0.0);
    float curveX = left - 2.0 * centre + right, curveY = up - 2.0 * centre + down;
    if (curveX > 1e-4) offset.x = clamp(0.5 * (left - right) / curveX, -0.5, 0.5);
    if (curveY > 1e-4) offset.y = clamp(0.5 * (up - down) / curveY, -0.5, 0.5);
    finalColor = vec4(best + offset * scale, centre, 1.0);
}
)";

        // Per-component 3x3 median of the motion field (McGuire's sorting network).
        constexpr const char *kMedianFs = R"(#version 330
uniform sampler2D source;
out vec4 finalColor;
#define s2(a, b) t = a; a = min(a, b); b = max(t, b);
#define mn3(a, b, c) s2(a, b); s2(a, c);
#define mx3(a, b, c) s2(b, c); s2(a, c);
#define mnmx3(a, b, c) mx3(a, b, c); s2(a, b);
#define mnmx4(a, b, c, d) s2(a, b); s2(c, d); s2(a, c); s2(b, d);
#define mnmx5(a, b, c, d, e) s2(a, b); s2(c, d); mn3(a, c, e); mx3(b, d, e);
#define mnmx6(a, b, c, d, e, f) s2(a, d); s2(b, e); s2(c, f); mn3(a, b, c); mx3(d, e, f);
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 last = textureSize(source, 0) - 1;
    vec2 v[9];
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            v[y * 3 + x] = texelFetch(source, clamp(p + ivec2(x - 1, y - 1), ivec2(0), last), 0).xy;
    vec2 t;
    mnmx6(v[0], v[1], v[2], v[3], v[4], v[5]);
    mnmx5(v[1], v[2], v[3], v[4], v[6]);
    mnmx4(v[2], v[3], v[4], v[7]);
    mnmx3(v[3], v[4], v[8]);
    finalColor = vec4(v[4], texelFetch(source, p, 0).z, 1.0);
}
)";

        constexpr const char *kBlendFs = R"(#version 330
uniform sampler2D previousFrame;
uniform sampler2D currentFrame;
uniform sampler2D flow;
uniform vec2 frameSize;
uniform float phase; // 0 = previous frame, 1 = current, above 1 = carried on past it
out vec4 finalColor;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// Edges measured on the strongest channel, so dim red HUD digits count too.
float strongest(sampler2D t, vec2 p) { vec3 c = texture(t, p / frameSize).rgb; return max(c.r, max(c.g, c.b)); }
vec2 edgeAt(sampler2D t, vec2 p) {
    return vec2(strongest(t, p + vec2(1.0, 0.0)) - strongest(t, p - vec2(1.0, 0.0)),
                strongest(t, p + vec2(0.0, 1.0)) - strongest(t, p - vec2(0.0, 1.0)));
}
// 1 where the same edge sits in the same place in both frames: something drawn over the moving scene, mainly
// the HUD, whose see-through pixels would otherwise be moved along with the background behind them.
float pinnedAt(vec2 p) {
    vec2 a = edgeAt(previousFrame, p), b = edgeAt(currentFrame, p);
    float la = length(a), lb = length(b);
    return smoothstep(0.10, 0.22, min(la, lb)) * (1.0 - smoothstep(0.15, 0.40, length(a - b) / max(max(la, lb), 1e-4)));
}
float pinned(vec2 p) {
    float m = pinnedAt(p);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (x != 0 || y != 0)
                m = max(m, pinnedAt(p + vec2(x, y) * ((x == 0 || y == 0) ? 2.0 : 1.0)));
    return m;
}

void main() {
    vec2 q = gl_FragCoord.xy;
    vec2 uv = q / frameSize;
    vec2 v = texture(flow, uv).xy;
    vec3 previousHere = texture(previousFrame, uv).rgb;
    vec3 currentHere = texture(currentFrame, uv).rgb;
    vec3 color;
    if (phase > 1.0) {
        color = texture(currentFrame, (q - v * (phase - 1.0)) / frameSize).rgb;
    } else {
        vec3 a = texture(previousFrame, (q - v * phase) / frameSize).rgb;
        vec3 b = texture(currentFrame, (q + v * (1.0 - phase)) / frameSize).rgb;
        vec3 moved = mix(a, b, phase);
        vec3 nearest = phase < 0.5 ? previousHere : currentHere;
        // The warped samples disagree where something appears or disappears: show the nearer real frame there.
        color = mix(moved, nearest, smoothstep(0.10, 0.30, luma(abs(a - b))));
    }
    // Pixels that didn't change at all (still scenery) and pinned overlays (the HUD) stay as they are.
    float change = max(max(abs(previousHere.r - currentHere.r), abs(previousHere.g - currentHere.g)),
                       abs(previousHere.b - currentHere.b));
    color = mix(currentHere, color, smoothstep(2.0 / 255.0, 8.0 / 255.0, change));
    color = mix(color, currentHere, pinned(q));
    finalColor = vec4(color, 1.0);
}
)";

        // Matching levels, coarsest first: full-size pixels per level pixel, and the search radius there.
        struct LevelSetup
        {
            int scale;
            int radius;
        };
        constexpr std::array<LevelSetup, 4> kLevels{{{16, 4}, {8, 2}, {4, 2}, {2, 1}}};
        constexpr size_t kLevelCount = kLevels.size();
        constexpr size_t kFinest = kLevelCount - 1;

        struct FrameImages
        {
            RenderTexture2D color{};
            std::array<RenderTexture2D, kLevelCount> luma{}; // same order as kLevels
        };

        struct GameFrame
        {
            FrameImages images;
            RenderTexture2D flow{}; // motion from the frame buffered before it, in full-size pixels
            bool hasFlow = false;
            Clock::time_point time{}; // when the game finished it
        };

        struct Pass
        {
            Shader shader{};
            int location(const char *name) const { return GetShaderLocation(shader, name); }
        };

        enum class Step
        {
            Play,        // show the game moment due for this picture
            NewFrame,    // the game finished a frame; take it in first
            Passthrough, // no game frames lately: show what the runtime uploads
        };

        struct State
        {
            Pass copy, halve, match, median, blend;
            bool shadersTried = false;
            bool shadersReady = false;
            int width = 0, height = 0;
            std::array<GameFrame, kBuffer> frames{};
            int newest = 0;
            int count = 0; // buffered frames
            std::array<RenderTexture2D, kLevelCount> rawFlow{};
            std::array<RenderTexture2D, kLevelCount> smoothFlow{}; // the finest goes to the frame's own flow
            RenderTexture2D output{};

            Step step = Step::Play;
            uint64_t seenSerial = 0;
            int appliedTargetFps = -2;

            // Picture slots.
            double outputFps = 60.0;
            bool pacedBySwap = false; // vsync at the output rate: the buffer swap does the timing
            Clock::time_point rateChecked{};
            Clock::time_point nextSlot{};
            Clock::time_point lastGameFrame{}; // when the last game frame was taken in
            Clock::time_point displayClock{};  // when swap-paced pictures appear, one refresh apart

            // Playback.
            double delayMs = kStartDelayMs;
            Clock::time_point playhead{}; // the game moment last shown
            std::array<double, 30> periods{};
            size_t periodCount = 0, periodNext = 0;

            // Pictures in the last whole second, for the monitor.
            Clock::time_point statsStart{};
            int shown = 0, generated = 0, gameFrames = 0;
            int lastShown = 0, lastGenerated = 0, lastGameFrames = 0;

            std::FILE *presentLog = nullptr, *detailLog = nullptr;
            bool logsTried = false;
            Clock::time_point logOrigin{}, logLast{};
            double lastAdvanceMs = 0.0, lastPhase = 1.0;
            Clock::time_point nextDump{};
            int dumpIndex = 0;
        };

        State g;
        std::atomic<uint64_t> g_serial{0};
        std::atomic<Clock::rep> g_signalTime{0};
        int g_multiplier = kOff;
        int g_fpsCap = 60;

        Clock::duration toDuration(double ms) { return std::chrono::duration_cast<Clock::duration>(Ms(ms)); }
        double toMs(Clock::duration d) { return Ms(d).count(); }

        bool loadShaders()
        {
            if (g.shadersTried)
                return g.shadersReady;
            g.shadersTried = true;
            g.copy.shader = LoadShaderFromMemory(nullptr, kCopyFs);
            g.halve.shader = LoadShaderFromMemory(nullptr, kHalveFs);
            g.match.shader = LoadShaderFromMemory(nullptr, kMatchFs);
            g.median.shader = LoadShaderFromMemory(nullptr, kMedianFs);
            g.blend.shader = LoadShaderFromMemory(nullptr, kBlendFs);
            // A failed compile leaves raylib's default shader, which has no uniforms of ours.
            g.shadersReady = g.copy.location("source") >= 0 && g.halve.location("sourceSize") >= 0 &&
                             g.match.location("levelSize") >= 0 && g.median.location("source") >= 0 &&
                             g.blend.location("phase") >= 0;
            if (!g.shadersReady)
                TraceLog(LOG_WARNING, "GOW2: frame generation shaders failed to compile; it stays off");
            return g.shadersReady;
        }

        void clampAndFilter(Texture2D texture)
        {
            SetTextureFilter(texture, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(texture, TEXTURE_WRAP_CLAMP);
        }

        RenderTexture2D makeColorTarget(int width, int height)
        {
            RenderTexture2D target = LoadRenderTexture(width, height);
            clampAndFilter(target.texture);
            return target;
        }

        // A half-float target for motion vectors (raylib's render textures are 8 bits per channel).
        RenderTexture2D makeFlowTarget(int width, int height)
        {
            RenderTexture2D target{};
            target.id = rlLoadFramebuffer();
            target.texture.id = rlLoadTexture(nullptr, width, height, RL_PIXELFORMAT_UNCOMPRESSED_R16G16B16A16, 1);
            target.texture.width = width;
            target.texture.height = height;
            target.texture.mipmaps = 1;
            target.texture.format = PIXELFORMAT_UNCOMPRESSED_R16G16B16A16;
            rlFramebufferAttach(target.id, target.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
            if (!rlFramebufferComplete(target.id))
                g.shadersReady = false;
            clampAndFilter(target.texture);
            return target;
        }

        void freeTarget(RenderTexture2D &target)
        {
            if (target.id != 0)
                UnloadRenderTexture(target);
            target = {};
        }

        void resetPlayback()
        {
            g.count = 0;
            g.playhead = {};
            g.displayClock = {};
            g.periodCount = g.periodNext = 0;
            g.delayMs = kStartDelayMs;
        }

        void freeTargets()
        {
            for (GameFrame &frame : g.frames)
            {
                freeTarget(frame.images.color);
                for (RenderTexture2D &level : frame.images.luma)
                    freeTarget(level);
                freeTarget(frame.flow);
            }
            for (size_t i = 0; i < kLevelCount; ++i)
            {
                freeTarget(g.rawFlow[i]);
                freeTarget(g.smoothFlow[i]);
            }
            freeTarget(g.output);
            g.width = g.height = 0;
            resetPlayback();
        }

        void ensureTargets(int width, int height)
        {
            if (g.width == width && g.height == height)
                return;
            freeTargets();
            g.width = width;
            g.height = height;
            auto levelSize = [&](size_t i, int &w, int &h)
            {
                w = (width + kLevels[i].scale - 1) / kLevels[i].scale;
                h = (height + kLevels[i].scale - 1) / kLevels[i].scale;
            };
            int w = 0, h = 0;
            for (GameFrame &frame : g.frames)
            {
                frame.images.color = makeColorTarget(width, height);
                for (size_t i = 0; i < kLevelCount; ++i)
                {
                    levelSize(i, w, h);
                    frame.images.luma[i] = makeColorTarget(w, h);
                }
                levelSize(kFinest, w, h);
                frame.flow = makeFlowTarget(w, h);
            }
            for (size_t i = 0; i < kLevelCount; ++i)
            {
                levelSize(i, w, h);
                g.rawFlow[i] = makeFlowTarget(w, h);
                g.smoothFlow[i] = makeFlowTarget(w, h);
            }
            g.output = makeColorTarget(width, height);
        }

        void setInt(const Pass &pass, const char *name, int value)
        {
            SetShaderValue(pass.shader, pass.location(name), &value, SHADER_UNIFORM_INT);
        }
        void setFloat(const Pass &pass, const char *name, float value)
        {
            SetShaderValue(pass.shader, pass.location(name), &value, SHADER_UNIFORM_FLOAT);
        }
        void setSize(const Pass &pass, const char *name, const Texture2D &texture)
        {
            const float size[2] = {static_cast<float>(texture.width), static_cast<float>(texture.height)};
            SetShaderValue(pass.shader, pass.location(name), size, SHADER_UNIFORM_VEC2);
        }

        // Runs `pass` over every pixel of `target` with the given textures bound by name.
        template <size_t N>
        void run(const Pass &pass, RenderTexture2D &target, const std::pair<const char *, Texture2D> (&textures)[N])
        {
            BeginTextureMode(target);
            BeginShaderMode(pass.shader);
            for (const auto &[name, texture] : textures)
                SetShaderValueTexture(pass.shader, pass.location(name), texture);
            DrawRectangle(0, 0, target.texture.width, target.texture.height, WHITE);
            EndShaderMode();
            EndTextureMode();
        }

        void uploadImages(FrameImages &frame, const Texture2D &latched)
        {
            const std::pair<const char *, Texture2D> source[] = {{"source", latched}};
            run(g.copy, frame.color, source);
            clampAndFilter(frame.color.texture); // drawing may have switched it to point sampling
            // Luma levels from the finest (last in kLevels) to the coarsest, each half the one before.
            const Texture2D *input = &frame.color.texture;
            for (size_t i = kLevelCount; i-- > 0;)
            {
                setSize(g.halve, "sourceSize", *input);
                const std::pair<const char *, Texture2D> from[] = {{"source", *input}};
                run(g.halve, frame.luma[i], from);
                input = &frame.luma[i].texture;
            }
        }

        void computeFlow(const GameFrame &before, GameFrame &after)
        {
            for (size_t i = 0; i < kLevelCount; ++i)
            {
                setSize(g.match, "levelSize", g.rawFlow[i].texture);
                setFloat(g.match, "scale", static_cast<float>(kLevels[i].scale));
                setInt(g.match, "radius", kLevels[i].radius);
                setInt(g.match, "hasCoarse", i > 0 ? 1 : 0);
                // The coarsest level has no coarser motion; any texture other than its target satisfies the sampler.
                const Texture2D coarse = i > 0 ? g.smoothFlow[i - 1].texture : g.smoothFlow[1].texture;
                const std::pair<const char *, Texture2D> inputs[] = {{"previousLuma", before.images.luma[i].texture},
                                                                     {"currentLuma", after.images.luma[i].texture},
                                                                     {"coarseFlow", coarse}};
                run(g.match, g.rawFlow[i], inputs);
                const std::pair<const char *, Texture2D> raw[] = {{"source", g.rawFlow[i].texture}};
                run(g.median, i == kFinest ? after.flow : g.smoothFlow[i], raw);
            }
        }

        // The delay follows the slower recent game frames, with a margin; it moves quickly up, slowly down.
        void notePeriod(double ms)
        {
            g.periods[g.periodNext] = ms;
            g.periodNext = (g.periodNext + 1) % g.periods.size();
            g.periodCount = std::min(g.periodCount + 1, g.periods.size());
            std::array<double, 30> sorted = g.periods;
            std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(g.periodCount));
            const double slow = sorted[(g.periodCount - 1) * 9 / 10];
            const double target = std::clamp(slow + 3.0, kMinDelayMs, kMaxDelayMs);
            if (g.delayMs < target - 4.0)
                g.delayMs += std::min(target - g.delayMs, 3.0);
            else if (g.delayMs > target + 8.0)
                g.delayMs -= 0.5;
        }

        void takeGameFrame(const Texture2D &latched)
        {
            const Clock::time_point time{Clock::duration(g_signalTime.load(std::memory_order_acquire))};
            const int slot = (g.newest + 1) % kBuffer;
            GameFrame &frame = g.frames[slot];
            const GameFrame *previous = g.count > 0 ? &g.frames[g.newest] : nullptr;
            uploadImages(frame.images, latched);
            frame.time = time;
            frame.hasFlow = false;
            if (previous)
            {
                const double period = toMs(time - previous->time);
                if (period > 0.0 && period < kNoGameFramesMs)
                {
                    notePeriod(period);
                    computeFlow(*previous, frame);
                    frame.hasFlow = true;
                }
            }
            g.newest = slot;
            g.count = std::min(g.count + 1, kBuffer);
            ++g.gameFrames;
        }

        // GOW2_FRAMEGEN_DUMP=<folder>: every 5 s, save the two frames around a generated picture and the
        // picture itself, to judge the interpolation.
        void maybeDump(const GameFrame &before, const GameFrame &after)
        {
            static const char *folder = std::getenv("GOW2_FRAMEGEN_DUMP");
            if (!folder || Clock::now() < g.nextDump)
                return;
            g.nextDump = Clock::now() + std::chrono::seconds(5);
            const std::pair<const char *, const Texture2D *> images[] = {{"a_previous", &before.images.color.texture},
                                                                         {"b_generated", &g.output.texture},
                                                                         {"c_current", &after.images.color.texture}};
            for (const auto &[name, texture] : images)
            {
                Image image = LoadImageFromTexture(*texture);
                ExportImage(image, TextFormat("%s/fg_%03d_%s.png", folder, g.dumpIndex, name));
                UnloadImage(image);
            }
            ++g.dumpIndex;
        }

        const Texture2D &interpolate(const GameFrame &before, const GameFrame &after, float phase)
        {
            clampAndFilter(before.images.color.texture);
            clampAndFilter(after.images.color.texture);
            setSize(g.blend, "frameSize", g.output.texture);
            setFloat(g.blend, "phase", phase);
            const std::pair<const char *, Texture2D> inputs[] = {{"previousFrame", before.images.color.texture},
                                                                 {"currentFrame", after.images.color.texture},
                                                                 {"flow", after.flow.texture}};
            run(g.blend, g.output, inputs);
            maybeDump(before, after);
            return g.output.texture;
        }

        // GOW2_PRESENTLOG=<file>: "seconds,ms since the last picture" per picture (framestats.py reads it).
        // GOW2_FRAMEGEN_LOG=<file>: "seconds,ms on screen after the last,game ms advanced,delay ms,phase" per
        // picture; motion is smooth where the game time advances by about the time on screen.
        void logPicture(Clock::time_point now)
        {
            if (!g.logsTried)
            {
                g.logsTried = true;
                if (const char *path = std::getenv("GOW2_PRESENTLOG"))
                    g.presentLog = std::fopen(path, "w");
                if (const char *path = std::getenv("GOW2_FRAMEGEN_LOG"))
                    g.detailLog = std::fopen(path, "w");
                g.logOrigin = now;
            }
            if (g.logLast.time_since_epoch().count() != 0)
            {
                const double seconds = toMs(now - g.logOrigin) / 1000.0, interval = toMs(now - g.logLast);
                // With the swap pacing, pictures appear one refresh apart whenever they were made.
                const double shownAfter = g.pacedBySwap ? 1000.0 / g.outputFps : interval;
                if (g.presentLog)
                    std::fprintf(g.presentLog, "%.3f,%.3f\n", seconds, interval);
                if (g.detailLog)
                    std::fprintf(g.detailLog, "%.3f,%.2f,%.2f,%.2f,%.3f\n", seconds, shownAfter, g.lastAdvanceMs,
                                 g.delayMs, g.lastPhase);
                static int unflushed = 0;
                if (++unflushed >= 60)
                {
                    unflushed = 0;
                    if (g.presentLog)
                        std::fflush(g.presentLog);
                    if (g.detailLog)
                        std::fflush(g.detailLog);
                }
            }
            g.logLast = now;
        }

        void countPicture(bool made)
        {
            const Clock::time_point now = Clock::now();
            logPicture(now);
            if (now - g.statsStart >= std::chrono::seconds(1))
            {
                g.lastShown = g.shown;
                g.lastGenerated = g.generated;
                g.lastGameFrames = g.gameFrames;
                g.shown = g.generated = g.gameFrames = 0;
                g.statsStart = now;
            }
            ++g.shown;
            if (made)
                ++g.generated;
        }

        void updateOutputRate()
        {
            const Clock::time_point now = Clock::now();
            if (now - g.rateChecked < std::chrono::seconds(1))
                return;
            g.rateChecked = now;
            const int refresh = GetMonitorRefreshRate(GetCurrentMonitor());
            double rate = g_fpsCap > 0 ? g_fpsCap : (refresh > 0 ? refresh : 60);
            if (refresh > 0)
                rate = std::min<double>(rate, refresh);
            g.outputFps = std::max(30.0, rate);
            g.pacedBySwap = IsWindowState(FLAG_VSYNC_HINT) && refresh > 0 && g.outputFps >= refresh - 1;
        }

        // Waits for the next picture slot, keeping an even grid.
        void waitForSlot()
        {
            if (g.pacedBySwap)
                return;
            const Clock::duration interval = toDuration(1000.0 / g.outputFps);
            Clock::time_point now = Clock::now();
            if (now < g.nextSlot)
            {
                if (g.nextSlot - now > std::chrono::milliseconds(2))
                    std::this_thread::sleep_until(g.nextSlot - std::chrono::microseconds(1500));
                while (Clock::now() < g.nextSlot)
                    std::this_thread::yield();
                now = Clock::now();
            }
            // Fallen more than a slot behind: start a new grid from here rather than catching up in a burst.
            g.nextSlot = now - g.nextSlot > interval ? now + interval : g.nextSlot + interval;
        }

        GameFrame &buffered(int index) // 0 = oldest
        {
            return g.frames[(g.newest - (g.count - 1 - index) + kBuffer) % kBuffer];
        }

        // When the picture being made will appear. With the swap pacing the driver queues pictures, so they are
        // made at uneven moments although they appear one refresh apart: count refreshes instead, drifting gently
        // towards the clock.
        Clock::time_point appearanceTime(double intervalMs)
        {
            const Clock::time_point now = Clock::now();
            if (!g.pacedBySwap)
                return now;
            const Clock::time_point expected = now + toDuration(intervalMs);
            g.displayClock += toDuration(intervalMs);
            const double error = toMs(expected - g.displayClock);
            if (std::abs(error) > 3.0 * intervalMs)
                g.displayClock = expected;
            else
                g.displayClock += toDuration(error * 0.02);
            return g.displayClock;
        }

        // The picture for the game moment `delayMs` before it appears.
        const Texture2D &playbackPicture()
        {
            const double intervalMs = 1000.0 / g.outputFps;
            const double perPicture = intervalMs / (1000.0 / 60.0); // delay corrections are sized for 60 Hz
            Clock::time_point moment = appearanceTime(intervalMs) - toDuration(g.delayMs);
            const bool started = g.playhead.time_since_epoch().count() != 0;
            if (started)
                moment = std::max(moment, g.playhead); // never back in time
            g.lastAdvanceMs = started ? toMs(moment - g.playhead) : 0.0;
            g.playhead = moment;

            int later = 0;
            while (later < g.count && buffered(later).time <= moment)
                ++later;
            if (later == 0 || g.count == 1)
            {
                g.lastPhase = later == 0 ? 0.0 : 1.0;
                countPicture(false);
                return buffered(later == 0 ? 0 : g.count - 1).images.color.texture;
            }

            const bool past = later == g.count; // later than the newest frame: it hasn't arrived yet
            GameFrame &after = buffered(past ? g.count - 1 : later);
            GameFrame &before = buffered(past ? g.count - 2 : later - 1);
            const double periodMs = toMs(after.time - before.time);
            double phase = periodMs > 0.0 ? toMs(moment - before.time) / periodMs : 1.0;
            if (past)
            {
                phase = std::min(phase, 1.0 + kMaxAhead);
                g.delayMs = std::min(kMaxDelayMs, g.delayMs + perPicture); // the delay was too short
            }
            if (!after.hasFlow)
                phase = phase < 0.5 ? 0.0 : 1.0;

            // With a 2x or 3x limit, a long game frame is shown in that many steps at most.
            const double slotsPerFrame = periodMs / intervalMs;
            if (g_multiplier < kMaxMultiplier && slotsPerFrame > g_multiplier + 0.25)
            {
                phase = phase > 1.0 ? 1.0 : std::floor(phase * g_multiplier + 0.5) / g_multiplier;
            }
            else if (!past && after.hasFlow)
            {
                // Nudge the delay so pictures land on the real frames (sharp) and evenly between them.
                const double slots = std::max(1.0, std::round(slotsPerFrame));
                const double errorMs = (phase - std::round(phase * slots) / slots) * periodMs;
                g.delayMs = std::clamp(g.delayMs + std::clamp(errorMs * 0.1, -0.2, 0.2) * perPicture, kMinDelayMs,
                                       kMaxDelayMs);
            }
            g.lastPhase = phase;

            if (std::abs(phase - 1.0) < kSnap)
            {
                countPicture(false);
                return after.images.color.texture;
            }
            if (phase < kSnap)
            {
                countPicture(false);
                return before.images.color.texture;
            }
            countPicture(true);
            return interpolate(before, after, static_cast<float>(phase));
        }
    }

    void setMultiplier(int multiplier)
    {
        multiplier = multiplier > 3 ? kMaxMultiplier : std::max(kOff, multiplier);
        if (multiplier == g_multiplier)
            return;
        g_multiplier = multiplier;
        resetPlayback();
        g.step = Step::Play;
    }

    int multiplier() { return g_multiplier; }

    const char *multiplierName(int multiplier)
    {
        return multiplier <= kOff ? "off" : multiplier == 2 ? "2x" : multiplier == 3 ? "3x" : "max";
    }

    void cycleMultiplier()
    {
        setMultiplier(g_multiplier == kOff ? 2 : g_multiplier == 2 ? 3 : g_multiplier == 3 ? kMaxMultiplier : kOff);
        TraceLog(LOG_INFO, "GOW2: frame generation %s", multiplierName(g_multiplier));
    }

    void setFpsCap(int fps)
    {
        g_fpsCap = std::max(0, fps);
        g.rateChecked = {};
    }

    void gameFramePresented()
    {
        g_signalTime.store(Clock::now().time_since_epoch().count(), std::memory_order_release);
        g_serial.fetch_add(1, std::memory_order_release);
    }

    int pacePresent(void *)
    {
        const bool active = g_multiplier > kOff && (!g.shadersTried || g.shadersReady);
        // While on, the waiting happens here instead of in raylib's frame limiter.
        const int targetFps = active ? 0 : g_fpsCap;
        if (targetFps != g.appliedTargetFps)
        {
            SetTargetFPS(targetFps);
            g.appliedTargetFps = targetFps;
        }
        if (!active)
            return -1;
        updateOutputRate();

        for (;;)
        {
            const uint64_t serial = g_serial.load(std::memory_order_acquire);
            if (serial != g.seenSerial)
            {
                // Take a new game frame in as soon as it exists, ahead of the next slot.
                g.seenSerial = serial;
                g.step = Step::NewFrame;
                return 1;
            }
            const Clock::time_point now = Clock::now();
            if (g.pacedBySwap || now + toDuration(kPrepareMs) >= g.nextSlot)
            {
                const bool noGameFrames = toMs(now - g.lastGameFrame) > kNoGameFramesMs;
                g.step = noGameFrames ? Step::Passthrough : Step::Play;
                return noGameFrames ? -1 : 0;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    }

    const Texture2D &frameToShow(const Texture2D &latched, int width, int height)
    {
        if (g_multiplier <= kOff || width <= 0 || height <= 0 || !loadShaders())
        {
            countPicture(false);
            return latched;
        }
        const Step step = g.step;
        g.step = Step::Play;
        if (step == Step::Passthrough)
        {
            // Loading screens and the like draw without the game's frame loop: show them as they come.
            resetPlayback();
            waitForSlot();
            countPicture(false);
            return latched;
        }
        if (step == Step::NewFrame)
        {
            ensureTargets(width, height);
            if (g.shadersReady)
                takeGameFrame(latched);
            g.lastGameFrame = Clock::now();
        }
        waitForSlot();
        if (g.count == 0 || !g.shadersReady)
        {
            countPicture(false);
            return latched;
        }
        return playbackPicture();
    }

    std::string status()
    {
        if (g_multiplier <= kOff)
            return "Frame generation: off (F4)";
        return TextFormat("Frame generation %s (F4): %d/s on screen of %.0f, %d generated; game %d/s, %.0f ms behind",
                          multiplierName(g_multiplier), g.lastShown, g.outputFps, g.lastGenerated, g.lastGameFrames,
                          g.delayMs);
    }

    void shutdown()
    {
        freeTargets();
        if (g.shadersTried)
        {
            for (Pass *pass : {&g.copy, &g.halve, &g.match, &g.median, &g.blend})
                UnloadShader(pass->shader);
        }
        if (g.presentLog)
            std::fclose(g.presentLog);
        if (g.detailLog)
            std::fclose(g.detailLog);
        g = State{};
    }
}

#include "overlay.h"

#include "perf_stats.h"
#include "frame_gen.h"

#include "raylib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace gow2::overlay
{
    namespace
    {
        constexpr size_t kHistory = 120;
        constexpr double kSampleSeconds = 0.5;
        constexpr float kRateWindowMs = 2000.0f; // the frame rate covers the frames of about this long
        constexpr size_t kVblankSamples = 4;     // the vblank rate covers this many samples (about 2 s)

        bool g_visible = std::getenv("GOW2_OVERLAY") != nullptr;
        const std::atomic<uint64_t> *g_vsync = nullptr;
        std::atomic<const char *> g_renderer{"software"};

        // Written by the game thread only, read by the main thread. A torn read would at worst show one
        // slightly wrong bar, so plain atomics are enough.
        std::atomic<uint64_t> g_flips{0};
        std::array<std::atomic<float>, kHistory> g_frameMs{};
        std::chrono::steady_clock::time_point g_lastFlip{};

        // GOW2_FRAMELOG=<file>: one line per game frame, "<seconds since the first frame>,<frame ms>", for
        // tools/debug/framestats.py. Flushed every second, since runs are often killed rather than closed.
        struct FrameLog
        {
            std::FILE *file = nullptr;
            std::chrono::steady_clock::time_point origin{};
            std::chrono::steady_clock::time_point flushed{};

            FrameLog()
            {
                if (const char *path = std::getenv("GOW2_FRAMELOG"))
                    file = std::fopen(path, "w");
            }

            void add(std::chrono::steady_clock::time_point now, float ms)
            {
                if (!file)
                    return;
                if (origin.time_since_epoch().count() == 0)
                    origin = flushed = now;
                std::fprintf(file, "%.3f,%.3f\n", std::chrono::duration<double>(now - origin).count(), ms);
                if (now - flushed >= std::chrono::seconds(1))
                {
                    std::fflush(file);
                    flushed = now;
                }
            }
        };
        FrameLog g_frameLog;

        struct VblankSample
        {
            std::chrono::steady_clock::time_point time{};
            uint64_t count = 0;
        };

        struct Display
        {
            std::chrono::steady_clock::time_point sampled{};
            uint64_t flips = 0;
            double stalledSeconds = 0.0;
            std::array<VblankSample, kVblankSamples> vblankSamples{};
            size_t nextVblankSample = 0;
            float fps = 0.0f;
            float vblankRate = 0.0f;
            perf::SystemStats stats;
        };
        Display g_display;

        // Frames per second over the most recent frame times. Counting flips per sample would only give steps
        // of 2 fps, far too coarse when the game runs at a few frames per second.
        float recentFrameRate(uint64_t flips)
        {
            float total = 0.0f;
            uint32_t frames = 0;
            for (uint64_t back = 1; back <= std::min<uint64_t>(flips, kHistory) && total < kRateWindowMs; ++back)
            {
                const float ms = g_frameMs[(flips - back) % kHistory].load(std::memory_order_relaxed);
                if (ms <= 0.0f)
                    break;
                total += ms;
                ++frames;
            }
            return total > 0.0f ? 1000.0f * static_cast<float>(frames) / total : 0.0f;
        }

        void resample()
        {
            const auto now = std::chrono::steady_clock::now();
            const double seconds = std::chrono::duration<double>(now - g_display.sampled).count();
            if (g_display.sampled.time_since_epoch().count() != 0 && seconds < kSampleSeconds)
                return;
            const uint64_t flips = g_flips.load(std::memory_order_relaxed);
            const uint64_t vblanks = g_vsync ? g_vsync->load(std::memory_order_relaxed) : 0u;
            const bool continuing = g_display.sampled.time_since_epoch().count() != 0 && seconds < 2.0;
            g_display.stalledSeconds = continuing && flips == g_display.flips ? g_display.stalledSeconds + seconds : 0.0;
            // No new frame for two seconds: the game has stopped.
            g_display.fps = g_display.stalledSeconds < 2.0 ? recentFrameRate(flips) : 0.0f;
            if (!continuing)
            {
                g_display.vblankSamples = {};
                g_display.nextVblankSample = 0;
            }
            VblankSample &oldest = g_display.vblankSamples[g_display.nextVblankSample];
            const VblankSample &first = oldest.time.time_since_epoch().count() != 0
                                            ? oldest
                                            : g_display.vblankSamples[0];
            if (first.time.time_since_epoch().count() != 0)
                g_display.vblankRate = static_cast<float>(
                    (vblanks - first.count) / std::chrono::duration<double>(now - first.time).count());
            oldest = {now, vblanks};
            g_display.nextVblankSample = (g_display.nextVblankSample + 1) % kVblankSamples;
            g_display.sampled = now;
            g_display.flips = flips;
            g_display.stats = perf::sample();
        }

        std::string format(const char *pattern, ...)
        {
            char buffer[256];
            va_list args;
            va_start(args, pattern);
            std::vsnprintf(buffer, sizeof(buffer), pattern, args);
            va_end(args);
            return buffer;
        }

        double toMiB(uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }
        double toGiB(uint64_t bytes) { return toMiB(bytes) / 1024.0; }
    }

    void setVSyncCounter(const std::atomic<uint64_t> *counter) { g_vsync = counter; }

    void setRendererName(const char *name) { g_renderer.store(name, std::memory_order_relaxed); }

    void frameFlipped()
    {
        const auto now = std::chrono::steady_clock::now();
        if (g_lastFlip.time_since_epoch().count() != 0)
        {
            const float ms = std::chrono::duration<float, std::milli>(now - g_lastFlip).count();
            g_frameMs[g_flips.load(std::memory_order_relaxed) % kHistory].store(ms, std::memory_order_relaxed);
            g_frameLog.add(now, ms);
        }
        g_lastFlip = now;
        g_flips.fetch_add(1, std::memory_order_relaxed);
    }

    void toggle() { g_visible = !g_visible; }

    void draw()
    {
        if (!g_visible)
        {
            g_display.sampled = {};
            return;
        }
        resample();
        const perf::SystemStats &s = g_display.stats;

        std::array<float, kHistory> history{};
        const uint64_t flips = g_flips.load(std::memory_order_relaxed);
        float worst = 0.0f, total = 0.0f;
        size_t count = 0;
        for (size_t i = 0; i < kHistory; ++i)
        {
            // Oldest first: the next write position holds the oldest entry.
            history[i] = g_frameMs[(flips + i) % kHistory].load(std::memory_order_relaxed);
            if (history[i] > 0.0f)
            {
                worst = std::max(worst, history[i]);
                total += history[i];
                ++count;
            }
        }
        const float average = count ? total / static_cast<float>(count) : 0.0f;

        std::vector<std::string> lines;
        lines.push_back(format("Game FPS %.1f    vblank %.1f/s    window %d fps", g_display.fps, g_display.vblankRate, GetFPS()));
        lines.push_back(format("Last %zu frames: avg %.1f ms    worst %.1f ms", count, average, worst));
        lines.push_back(format("Renderer: %s", g_renderer.load(std::memory_order_relaxed)));
        lines.push_back(framegen::status());
        lines.push_back(format("CPU %.0f%%    %.2f of %u cores", s.cpuPercent, s.coresBusy, s.logicalCores));
        std::string threads = " ";
        for (size_t i = 0; i < std::min<size_t>(s.threads.size(), 4); ++i)
            threads += format(" %s %.0f%%", s.threads[i].name.c_str(), s.threads[i].cpuPercent);
        lines.push_back(threads);
        lines.push_back(format("RAM %.0f MB    system %.1f / %.1f GB", toMiB(s.ramBytes), toGiB(s.ramSystemUsed),
                               toGiB(s.ramSystemTotal)));
        if (s.gpuName.empty())
            lines.push_back("VRAM unavailable");
        else
        {
            lines.push_back(format("VRAM %.0f MB    budget %.0f MB", toMiB(s.vramBytes), toMiB(s.vramBudget)));
            lines.push_back(" " + s.gpuName);
        }

        const int size = std::max(10, GetScreenHeight() / 48);
        const int step = size + size / 4;
        int width = 0;
        for (const std::string &line : lines)
            width = std::max(width, MeasureText(line.c_str(), size));
        const int graphHeight = size * 3;
        width = std::max(width, static_cast<int>(kHistory) * 2);
        const int margin = size / 2;
        const int panelWidth = width + 2 * margin;
        const int panelHeight = static_cast<int>(lines.size()) * step + graphHeight + 3 * margin;
        DrawRectangle(margin, margin, panelWidth, panelHeight, Color{0, 0, 0, 180});
        int y = 2 * margin;
        for (const std::string &line : lines)
        {
            DrawText(line.c_str(), 2 * margin, y, size, RAYWHITE);
            y += step;
        }

        // Frame-time graph: the last 120 game frames, 0..100 ms, with lines at 20 ms (50 fps) and 40 ms (25 fps).
        const int graphBottom = y + graphHeight;
        const float barWidth = static_cast<float>(width) / static_cast<float>(kHistory);
        for (size_t i = 0; i < kHistory; ++i)
        {
            const float ms = std::min(history[i], 100.0f);
            const int h = static_cast<int>(ms / 100.0f * static_cast<float>(graphHeight));
            const Color color = history[i] <= 20.5f ? GREEN : history[i] <= 40.5f ? YELLOW : RED;
            DrawRectangle(2 * margin + static_cast<int>(static_cast<float>(i) * barWidth), graphBottom - h,
                          std::max(1, static_cast<int>(barWidth)), h, color);
        }
        for (const float ms : {20.0f, 40.0f})
        {
            const int lineY = graphBottom - static_cast<int>(ms / 100.0f * static_cast<float>(graphHeight));
            DrawLine(2 * margin, lineY, 2 * margin + width, lineY, Color{255, 255, 255, 90});
        }
    }
}

#include "overlay.h"

#include "perf_stats.h"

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

        bool g_visible = std::getenv("GOW2_OVERLAY") != nullptr;
        const std::atomic<uint64_t> *g_vsync = nullptr;

        // Written by the game thread only, read by the main thread. A torn read would at worst show one
        // slightly wrong bar, so plain atomics are enough.
        std::atomic<uint64_t> g_flips{0};
        std::array<std::atomic<float>, kHistory> g_frameMs{};
        std::chrono::steady_clock::time_point g_lastFlip{};

        struct Display
        {
            std::chrono::steady_clock::time_point sampled{};
            uint64_t flips = 0;
            uint64_t vblanks = 0;
            float fps = 0.0f;
            float vblankRate = 0.0f;
            perf::SystemStats stats;
        };
        Display g_display;

        void resample()
        {
            const auto now = std::chrono::steady_clock::now();
            const double seconds = std::chrono::duration<double>(now - g_display.sampled).count();
            if (g_display.sampled.time_since_epoch().count() != 0 && seconds < kSampleSeconds)
                return;
            const uint64_t flips = g_flips.load(std::memory_order_relaxed);
            const uint64_t vblanks = g_vsync ? g_vsync->load(std::memory_order_relaxed) : 0u;
            if (g_display.sampled.time_since_epoch().count() != 0 && seconds < 2.0)
            {
                g_display.fps = static_cast<float>((flips - g_display.flips) / seconds);
                g_display.vblankRate = static_cast<float>((vblanks - g_display.vblanks) / seconds);
            }
            g_display.sampled = now;
            g_display.flips = flips;
            g_display.vblanks = vblanks;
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

    void frameFlipped()
    {
        const auto now = std::chrono::steady_clock::now();
        if (g_lastFlip.time_since_epoch().count() != 0)
        {
            const float ms = std::chrono::duration<float, std::milli>(now - g_lastFlip).count();
            g_frameMs[g_flips.load(std::memory_order_relaxed) % kHistory].store(ms, std::memory_order_relaxed);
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
        lines.push_back(format("FPS %.1f    vblank %.1f/s    window %d fps", g_display.fps, g_display.vblankRate, GetFPS()));
        lines.push_back(format("Frame avg %.1f ms    worst %.1f ms", average, worst));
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

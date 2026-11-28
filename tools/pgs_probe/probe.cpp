// pgs_probe: checks that paraLLEl-GS runs on this machine, along the path a game backend needs.
// 1. Creates a Vulkan device (through Granite) and initialises the GS.
// 2. Draws a red sprite with GIF packets and reads it back from PS2 video memory.
// 3. Scans out a frame with vsync() and copies the image back to the CPU, timing it.
// Exit code 0 means every check passed.
#include "buffer.hpp"
#include "context.hpp"
#include "device.hpp"
#include "gs_interface.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace Vulkan;
using namespace ParallelGS;

namespace
{
    // A GIF packet of A+D register writes (PACKED, one register per loop, end of packet).
    struct AdPacket
    {
        std::vector<uint64_t> words{0u, 0xEull};

        void write(uint8_t address, uint64_t value)
        {
            words.push_back(value);
            words.push_back(address);
        }

        void send(GSInterface &gs)
        {
            const uint64_t loops = (words.size() - 2u) / 2u;
            words[0] = loops | (1ull << 15) | (1ull << 60);
            gs.gif_transfer(0, words.data(), words.size() * sizeof(uint64_t));
        }
    };

    constexpr uint32_t kWidth = 640, kHeight = 448;
    constexpr uint32_t kRed = 0x800000FFu; // ABGR: alpha 0x80, red 0xFF

    uint64_t xyz(uint32_t x, uint32_t y) { return static_cast<uint64_t>(x << 4) | (static_cast<uint64_t>(y << 4) << 16); }

    void drawRedSquare(GSInterface &gs)
    {
        AdPacket packet;
        packet.write(0x1A, 1);                                          // PRMODECONT: use PRIM
        packet.write(0x4C, static_cast<uint64_t>(kWidth / 64) << 16);   // FRAME_1: page 0, PSMCT32
        packet.write(0x4E, 1ull << 32);                                 // ZBUF_1: no Z writes
        packet.write(0x18, 0);                                          // XYOFFSET_1
        packet.write(0x40, (static_cast<uint64_t>(kWidth - 1) << 16) |  // SCISSOR_1
                               (static_cast<uint64_t>(kHeight - 1) << 48));
        packet.write(0x47, (1ull << 16) | (1ull << 17));                // TEST_1: Z always passes
        packet.write(0x00, 6);                                          // PRIM: sprite
        packet.write(0x01, kRed | (0x3F800000ull << 32));               // RGBAQ
        packet.write(0x05, xyz(0, 0));                                  // XYZ2
        packet.write(0x05, xyz(256, 128));                              // XYZ2: kicks the sprite
        packet.send(gs);
    }

    void setUpDisplay(GSInterface &gs)
    {
        auto &priv = gs.get_priv_register_state();
        priv.pmode.EN1 = 1;
        priv.pmode.CRTMD = 1;
        priv.pmode.MMOD = 1;
        priv.pmode.ALP = 0xFF;
        priv.smode1.CMOD = 3; // PAL
        priv.smode1.LC = 32;
        priv.smode2.INT = 1;
        priv.dispfb1.FBP = 0;
        priv.dispfb1.FBW = kWidth / 64;
        priv.dispfb1.PSM = 0; // PSMCT32
        priv.display1.DX = 652;
        priv.display1.DY = 72;
        priv.display1.MAGH = 3; // 2560 dots / 4 = 640 pixels
        priv.display1.DW = kWidth * 4 - 1;
        priv.display1.DH = kHeight - 1;
    }

    double millisecondsSince(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
}

int main()
{
    if (!Context::init_loader(nullptr))
    {
        std::fprintf(stderr, "no Vulkan loader\n");
        return 1;
    }
    Context context;
    context.set_num_thread_indices(1);
    if (!context.init_instance_and_device(nullptr, 0, nullptr, 0,
                                          CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
                                              CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
                                              CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT))
    {
        std::fprintf(stderr, "could not create a Vulkan device\n");
        return 1;
    }
    Device device;
    device.set_context(context);
    device.init_frame_contexts(4);
    const VkPhysicalDeviceProperties &gpu = device.get_gpu_properties();
    std::printf("GPU: %s (Vulkan %u.%u.%u)\n", gpu.deviceName, VK_API_VERSION_MAJOR(gpu.apiVersion),
                VK_API_VERSION_MINOR(gpu.apiVersion), VK_API_VERSION_PATCH(gpu.apiVersion));

    GSInterface gs;
    GSOptions options{};
    if (!gs.init(&device, options))
    {
        std::fprintf(stderr, "paraLLEl-GS refused this GPU\n");
        return 1;
    }
    std::printf("paraLLEl-GS initialised\n");

    // 2. Draw and read PS2 video memory. Pixel (0, 0) of a PSMCT32 buffer at page 0 is the first word.
    drawRedSquare(gs);
    gs.flush();
    const auto *vram = static_cast<const uint32_t *>(gs.map_vram_read(0, 8192));
    const uint32_t first = vram ? vram[0] : 0u;
    std::printf("video memory at (0,0): %08x (expected %08x) %s\n", first, kRed, first == kRed ? "OK" : "WRONG");
    bool ok = first == kRed;

    // 3. Scan out and copy the picture back to the CPU.
    setUpDisplay(gs);
    BufferCreateInfo readbackInfo{};
    readbackInfo.domain = BufferDomain::CachedHost;
    readbackInfo.size = 4u * 1920u * 1200u;
    readbackInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    BufferHandle readback = device.create_buffer(readbackInfo);

    double total = 0.0;
    constexpr int kFrames = 120;
    uint32_t width = 0, height = 0, pixel = 0, redPixels = 0;
    for (int frame = 0; frame < kFrames; ++frame)
    {
        const auto start = std::chrono::steady_clock::now();
        drawRedSquare(gs);
        VSyncInfo info{};
        info.phase = static_cast<uint32_t>(frame & 1);
        info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
        info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
        info.force_progressive = true;
        info.anti_blur = true;
        const ScanoutResult scanout = gs.vsync(info);
        if (!scanout.image)
        {
            std::printf("vsync returned no image\n");
            return 1;
        }
        width = scanout.image->get_width();
        height = scanout.image->get_height();
        CommandBufferHandle cmd = device.request_command_buffer();
        cmd->copy_image_to_buffer(*readback, *scanout.image, 0, {}, {width, height, 1u}, 0, 0,
                                  {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
        cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                     VK_ACCESS_2_HOST_READ_BIT);
        Fence fence;
        device.submit(cmd, &fence);
        fence->wait();
        const auto *pixels = static_cast<const uint32_t *>(device.map_host_buffer(*readback, MEMORY_ACCESS_READ_BIT));
        if (frame == kFrames - 1)
        {
            pixel = pixels[32u * width + 32u];
            for (uint32_t k = 0; k < width * height; ++k)
                redPixels += (pixels[k] & 0x00FFFFFFu) == 0x0000FFu;
        }
        device.unmap_host_buffer(*readback, MEMORY_ACCESS_READ_BIT);
        device.next_frame_context();
        total += millisecondsSince(start);
    }
    // The 256x128 square covers 32768 pixels of the 640x448 picture; filtering may soften its edges.
    const bool picture = (pixel & 0x00FFFFFFu) == 0x0000FFu && redPixels > 28000u && redPixels < 38000u;
    std::printf("scanout %ux%u, pixel (32,32) %08x, red pixels %u %s\n", width, height, pixel, redPixels,
                picture ? "OK" : "WRONG");
    std::printf("draw + scanout + copy to CPU: %.2f ms per frame (average of %d)\n", total / kFrames, kFrames);
    ok = ok && picture;

    device.wait_idle();
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

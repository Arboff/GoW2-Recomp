#include "gs_gpu.h"

#include "runtime/gs/gs_backend.h"

#if GOW2_HAS_PARALLEL_GS

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/ps2_memory.h"

#include "buffer.hpp"
#include "context.hpp"
#include "device.hpp"
#include "gs_interface.hpp"
#include "thread_id.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace gow2::gpu
{
    namespace
    {
        // The runtime's host frame: 640x512 RGBA, whatever the visible size.
        constexpr uint32_t kHostWidth = 640u;
        constexpr uint32_t kHostHeight = 512u;
        constexpr size_t kVramBytes = 4u * 1024u * 1024u;

        constexpr uint8_t kSignal = 0x60u, kFinish = 0x61u, kLabel = 0x62u;

        // Granite keys its per-thread pools on an index; every call is serialized, so all threads share one.
        void registerThread()
        {
            thread_local const bool registered = (Util::register_thread_index(0u), true);
            (void)registered;
        }

        void warnOnce(bool &warned, const char *what)
        {
            if (!warned)
                std::fprintf(stderr, "[gpu] %s\n", what);
            warned = true;
        }

        // Offsets of the privileged registers from GS_BASE (0x12000000). Each has a 16-byte slot, which is
        // how paraLLEl-GS lays out PrivRegisterState::qwords_lo.
        enum PrivRegister : uint32_t
        {
            kPmode = 0x00,
            kSmode1 = 0x10,
            kSmode2 = 0x20,
            kDispfb1 = 0x70,
            kDisplay1 = 0x80,
            kDispfb2 = 0x90,
            kDisplay2 = 0xA0,
            kBgcolor = 0xE0,
        };

        class ParallelGsBackend final : public GSRasterBackend, private ParallelGS::SignalInterface
        {
        public:
            explicit ParallelGsBackend(const GSRegisters *privRegs) : m_privRegs(privRegs) {}

            ~ParallelGsBackend() override
            {
                if (m_started)
                {
                    registerThread();
                    m_device.wait_idle();
                }
            }

            bool start(std::string &error)
            {
                registerThread();
                if (!Vulkan::Context::init_loader(nullptr))
                {
                    error = "no Vulkan loader";
                    return false;
                }
                m_context.set_num_thread_indices(1);
                if (!m_context.init_instance_and_device(nullptr, 0, nullptr, 0,
                                                        Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
                                                            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
                                                            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT))
                {
                    error = "could not create a Vulkan device";
                    return false;
                }
                m_device.set_context(m_context);
                m_device.init_frame_contexts(4);
                ParallelGS::GSOptions options{};
                if (!m_gs.init(&m_device, options))
                {
                    error = "this GPU lacks features paraLLEl-GS needs";
                    return false;
                }
                m_gs.set_signal_interface(this);
                Vulkan::BufferCreateInfo readback{};
                readback.domain = Vulkan::BufferDomain::CachedHost;
                readback.size = kHostWidth * kHostHeight * 4u;
                readback.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                m_readback = m_device.create_buffer(readback);
                if (!m_readback)
                {
                    error = "could not create the readback buffer";
                    return false;
                }
                m_started = true;
                std::fprintf(stderr, "[gpu] paraLLEl-GS on %s\n", m_device.get_gpu_properties().deviceName);
                return true;
            }

            void Initialize(uint8_t *vram, uint32_t vramSize) override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                if (!vram || vramSize < kVramBytes)
                    return;
                void *mapped = m_gs.map_vram_write(0, kVramBytes);
                std::memcpy(mapped, vram, kVramBytes);
                m_gs.end_vram_write(0, kVramBytes);
            }

            void Reset() override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                m_gs.reset_context_state();
            }

            bool UsesRawGif() const override { return true; }

            void ProcessGif(uint32_t path, const uint8_t *data, uint32_t sizeBytes) override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                const uint32_t index = std::min(path, 3u);
                m_gs.gif_transfer(index, data, sizeBytes & ~15u);
                if (m_log)
                    logPacket(index, data, sizeBytes);
            }

            void WriteRegister(uint8_t address, uint64_t value) override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                m_gs.write_register(static_cast<ParallelGS::RegisterAddr>(address), value);
            }

            void SetGifEventHandler(GifEventFn handler) override { m_events = std::move(handler); }

            // The front end decodes nothing for a raw-GIF backend, so these are never called.
            void Submit(const GSPrimitiveBatch &) override {}
            void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
            void BeginTransfer(const GSTransferCommand &) override {}
            void UploadImage(const uint8_t *, uint32_t) override {}
            void TextureFlush() override {}
            void Sync(GSSyncReason) override {}
            GSTransferSnapshot GetTransferSnapshot() const override { return {}; }

            void Flush() override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                m_gs.flush();
            }

            PresentationFrame Present(const GSPresentationRequest &request) override;

            bool ClearFramebuffer(const GSContext &, uint32_t) override
            {
                warnOnce(m_warnedClear, "ClearFramebuffer is not implemented by the GPU renderer");
                return false;
            }

            uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                const uint32_t quadwords = maxBytes / 16u;
                if (dst && quadwords != 0u)
                    m_gs.read_transfer_fifo(dst, quadwords);
                return quadwords * 16u;
            }

            uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                // The CPU backend knows the PS2 memory layouts; point it at the GPU's copy of video memory.
                const void *vram = m_gs.map_vram_read(0, kVramBytes);
                m_layout.Initialize(static_cast<uint8_t *>(const_cast<void *>(vram)), kVramBytes);
                return m_layout.ReadVram(psm, base, bw, x, y);
            }

            void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                warnOnce(m_warnedWrite, "single-pixel VRAM writes are slow on the GPU renderer");
                m_gs.map_vram_read(0, kVramBytes); // bring the host copy up to date before writing it back
                void *vram = m_gs.map_vram_write(0, kVramBytes);
                m_layout.Initialize(static_cast<uint8_t *>(vram), kVramBytes);
                m_layout.WriteVram(psm, base, bw, x, y, value);
                m_layout.Flush();
                m_gs.end_vram_write(0, kVramBytes);
            }

            void SnapshotVram(std::vector<uint8_t> &out) const override
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                registerThread();
                const auto *vram = static_cast<const uint8_t *>(m_gs.map_vram_read(0, kVramBytes));
                out.assign(vram, vram + kVramBytes);
            }

        private:
            bool on_signal(uint64_t payload) override { return event(kSignal, payload, false); }
            bool on_finish(uint64_t payload) override { return event(kFinish, payload, true); }
            bool on_label(uint64_t payload) override { return event(kLabel, payload, false); }

            // Called from inside gif_transfer; returning true makes paraLLEl-GS flush.
            bool event(uint8_t reg, uint64_t payload, bool flush)
            {
                if (m_log && reg == kFinish && (++m_finishes % 500u) == 1u)
                    std::fprintf(stderr, "[gpu] FINISH #%llu\n", static_cast<unsigned long long>(m_finishes));
                if (m_events)
                    m_events(reg, payload);
                return flush;
            }

            // GOW2_GPU_LOG=1: report packets that leave a GIF path in the middle of a tag (later data is read as
            // its continuation), and count FINISH events.
            void logPacket(uint32_t path, const uint8_t *data, uint32_t sizeBytes)
            {
                const ParallelGS::GIFPath &state = m_gs.get_gif_path(path);
                if (state.loop == state.tag.NLOOP || m_partials >= 200u)
                    return;
                ++m_partials;
                uint64_t first = 0;
                std::memcpy(&first, data, sizeof(first));
                std::fprintf(stderr,
                             "[gpu] PATH%u left mid-tag after %u bytes (first qword %016llx): flg=%u nloop=%u loop=%u nreg=%u\n",
                             path + 1u, sizeBytes, static_cast<unsigned long long>(first),
                             static_cast<unsigned>(state.tag.FLG), static_cast<unsigned>(state.tag.NLOOP), state.loop,
                             static_cast<unsigned>(state.tag.NREG));
            }

            const bool m_log = std::getenv("GOW2_GPU_LOG") != nullptr;
            uint32_t m_partials = 0;
            uint64_t m_finishes = 0;
            const GSRegisters *m_privRegs = nullptr;
            GifEventFn m_events;
            mutable std::mutex m_mutex;
            // Declared in dependency order: the buffer and the GS go before the device, the device before
            // the context.
            Vulkan::Context m_context;
            mutable Vulkan::Device m_device;
            mutable ParallelGS::GSInterface m_gs;
            Vulkan::BufferHandle m_readback;
            mutable GSCpuBackend m_layout;
            bool m_started = false;
            bool m_warnedClear = false;
            bool m_warnedWrite = false;
        };

        PresentationFrame ParallelGsBackend::Present(const GSPresentationRequest &request)
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            registerThread();

            ParallelGS::PrivRegisterState &priv = m_gs.get_priv_register_state();
            const auto setRegister = [&priv](PrivRegister at, uint64_t value) { priv.qwords_lo[at / 8u] = value; };
            setRegister(kPmode, request.pmode);
            setRegister(kSmode2, request.smode2);
            setRegister(kDispfb1, request.dispfb1);
            setRegister(kDisplay1, request.display1);
            setRegister(kDispfb2, request.dispfb2);
            setRegister(kDisplay2, request.display2);
            setRegister(kBgcolor, request.bgcolor);
            uint64_t smode1 = m_privRegs ? m_privRegs->smode1 : 0u;
            if (((smode1 >> 13) & 3u) == 0u)
                smode1 = (3ull << 13) | (32ull << 3); // the game's PAL timing: CMOD = PAL, LC = 32
            setRegister(kSmode1, smode1);

            ParallelGS::VSyncInfo info{};
            info.phase = static_cast<uint32_t>(request.vsyncTick & 1u);
            info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
            info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
            info.force_progressive = true;
            info.anti_blur = true;
            info.adapt_to_internal_horizontal_resolution = true;
            info.raw_circuit_scanout = true;

            const ParallelGS::ScanoutResult scanout = m_gs.vsync(info);
            if (!scanout.image)
                return {};
            const uint32_t width = std::min(scanout.image->get_width(), kHostWidth);
            const uint32_t height = std::min(scanout.image->get_height(), kHostHeight);

            Vulkan::CommandBufferHandle cmd = m_device.request_command_buffer();
            cmd->copy_image_to_buffer(*m_readback, *scanout.image, 0, {}, {width, height, 1u}, kHostWidth, 0,
                                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
            cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                         VK_ACCESS_2_HOST_READ_BIT);
            Vulkan::Fence fence;
            m_device.submit(cmd, &fence);
            // Granite's next frame waits for every command buffer to be submitted. It must run here, while
            // nothing is open: paraLLEl-GS opens one with the game's next packet and submits it only later,
            // which needs this lock.
            m_device.next_frame_context();
            lock.unlock(); // the game keeps sending graphics while the GPU finishes
            fence->wait();
            lock.lock();

            PresentationFrame frame{};
            frame.pixels.assign(kHostWidth * kHostHeight * 4u, 0u);
            const auto *pixels =
                static_cast<const uint32_t *>(m_device.map_host_buffer(*m_readback, Vulkan::MEMORY_ACCESS_READ_BIT));
            auto *out = reinterpret_cast<uint32_t *>(frame.pixels.data());
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                    out[y * kHostWidth + x] = pixels[y * kHostWidth + x] | 0xFF000000u;
            m_device.unmap_host_buffer(*m_readback, Vulkan::MEMORY_ACCESS_READ_BIT);

            frame.width = width;
            frame.height = height;
            const uint64_t shown = (request.pmode & 1u) != 0u ? request.dispfb1 : request.dispfb2;
            frame.displayFbp = static_cast<uint32_t>(shown & 0x1FFu);
            frame.sourceFbp = frame.displayFbp;
            return frame;
        }
    }

    std::unique_ptr<GSRasterBackend> createBackend(const GSRegisters *privRegs, std::string &error)
    {
        auto backend = std::make_unique<ParallelGsBackend>(privRegs);
        if (!backend->start(error))
            return nullptr;
        return backend;
    }
}

#else // !GOW2_HAS_PARALLEL_GS

namespace gow2::gpu
{
    std::unique_ptr<GSRasterBackend> createBackend(const GSRegisters *, std::string &error)
    {
        error = "this build has no GPU renderer (configure with -DGOW2_PARALLEL_GS=ON)";
        return nullptr;
    }
}

#endif

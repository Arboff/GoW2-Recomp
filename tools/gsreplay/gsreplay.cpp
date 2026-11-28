// Offline replayer for PS2X_GS_RECORD captures: feeds the recorded GIF stream through the same GS frontend and
// CPU rasterizer as the game, in seconds instead of minutes, with switches to isolate rendering bugs.
//
// usage: gsreplay <capture.bin> <out_dir> [options]
//   --serial              single-threaded, synchronous rasterization (rules out threading bugs)
//   --stats               print every draw pass (state changes) with its primitive range
//   --every N             also dump the current frame buffer every N primitives
//   --dump-at A,B,...     dump the current frame buffer after primitive A, B, ...
//   --first A --last B    draw only primitives A..B (1-based); others are skipped
//   --only-fbp F          draw only primitives whose frame buffer page is F
//   --skip-tbp-below T    skip textured primitives whose texture base block is below T (render-target and
//                         Z-buffer reads, i.e. post-processing)
//   --no-ztest            depth test always passes
//   --no-zwrite           depth buffer is never written
//   --no-blend            alpha blending off
//   --no-tex              texturing off
//   --no-fog              fogging off
//   --describe A[,B]      print the full state and vertices of primitives A (and B...)
// Output: PPM images. flip_NN.ppm is the displayed buffer at each display flip; end_fbp_F.ppm are the frame
// buffers at the end; prim_K_fbp_F.ppm come from --every / --dump-at.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_record_format.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace
{
    struct Options
    {
        bool cullBehind = false, cullCrossing = false;
        bool serial = false, stats = false, noZTest = false, noZWrite = false, noBlend = false, noTex = false, noFog = false;
        uint64_t every = 0, first = 0, last = ~0ull;
        uint64_t largeFrom = ~0ull, largeTo = 0;
        double largeArea = 20000.0;
        long onlyFbp = -1, skipTbpBelow = -1;
        std::set<uint64_t> dumpAt, describe;
        std::string outDir;
    };

    void describePrimitive(uint64_t index, const GSPrimitiveBatch &b)
    {
        const GSDrawState &s = b.state;
        const GSContext &c = s.context;
        std::printf("prim %llu: type=%d iip=%d tme=%d fge=%d abe=%d fst=%d ctxt=%d\n", static_cast<unsigned long long>(index),
                    int(s.prim.type), s.prim.iip, s.prim.tme, s.prim.fge, s.prim.abe, s.prim.fst, s.prim.ctxt);
        std::printf("  frame fbp=%u fbw=%u psm=0x%x fbmsk=%08x | zbuf zbp=%u psm=0x%x zmsk=%d | ofs=%.4f,%.4f sc=%u,%u-%u,%u\n",
                    c.frame.fbp, c.frame.fbw, c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.psm, c.zbuf.zmask,
                    c.xyoffset.ofx / 16.0, c.xyoffset.ofy / 16.0, c.scissor.x0, c.scissor.y0, c.scissor.x1, c.scissor.y1);
        std::printf("  tex0 tbp=%u tbw=%u psm=0x%x tw=%u th=%u tcc=%u tfx=%u cbp=%u cpsm=0x%x csm=%u csa=%u cld=%u\n",
                    c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, c.tex0.tw, c.tex0.th, c.tex0.tcc, c.tex0.tfx, c.tex0.cbp,
                    c.tex0.cpsm, c.tex0.csm, c.tex0.csa, c.tex0.cld);
        std::printf("  tex1=%llx clamp=%llx alpha=%llx test=%llx fba=%llx miptbp1=%llx colclamp=%llx pabe=%d texa=%u,%d,%u\n",
                    (unsigned long long)c.tex1, (unsigned long long)c.clamp, (unsigned long long)c.alpha,
                    (unsigned long long)c.test, (unsigned long long)c.fba, (unsigned long long)c.miptbp1,
                    (unsigned long long)s.colclamp, s.pabe, s.texa.ta0, s.texa.aem, s.texa.ta1);
        for (uint32_t i = 0; i < b.vertexCount; ++i)
        {
            const GSVertex &v = b.vertices[i];
            std::printf("  v%u xy=%.4f,%.4f z=%.1f rgba=%u,%u,%u,%u stq=%g,%g,%g uv=%u,%u fog=%u\n", i,
                        v.x - c.xyoffset.ofx / 16.0, v.y - c.xyoffset.ofy / 16.0, v.z, v.r, v.g, v.b, v.a, v.s, v.t, v.q,
                        v.u, v.v, v.fog);
        }
    }

    class FilterBackend final : public GSRasterBackend
    {
    public:
        GSCpuBackend cpu;
        Options opt;
        uint64_t prims = 0, drawn = 0;
        uint32_t largeReported = 0;
        // Perspective triangles with Q = 1/w negative on all / some vertices: behind the camera.
        uint64_t behindAll = 0, behindSome = 0, stTriangles = 0;
        std::string passKey;
        uint64_t passStart = 0;
        std::string passText;
        GSFrameReg lastFrame{};
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> frames; // (fbp, psm) drawn into -> fbw

        void Initialize(uint8_t *vram, uint32_t size) override { cpu.Initialize(vram, size); }
        void Reset() override { cpu.Reset(); }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override { cpu.LoadClut(tex0, texclut); }
        void BeginTransfer(const GSTransferCommand &command) override { cpu.BeginTransfer(command); }
        void UploadImage(const uint8_t *data, uint32_t size) override { cpu.UploadImage(data, size); }
        void Flush() override { cpu.Flush(); }
        void TextureFlush() override { cpu.TextureFlush(); }
        void Sync(GSSyncReason reason) override { cpu.Sync(reason); }
        PresentationFrame Present(const GSPresentationRequest &request) override { return cpu.Present(request); }
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override { return cpu.ClearFramebuffer(context, rgba); }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t max) override { return cpu.ConsumeLocalToHostBytes(dst, max); }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            return cpu.ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            cpu.WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override { cpu.SnapshotVram(out); }
        GSTransferSnapshot GetTransferSnapshot() const override { return cpu.GetTransferSnapshot(); }

        // Reads a width x height rectangle of a frame (or depth) buffer and writes it as a PPM.
        void dumpBuffer(const std::string &name, uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t width, uint32_t height,
                        uint32_t x0 = 0, uint32_t y0 = 0)
        {
            cpu.Sync(GSSyncReason::DebugReadback);
            std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3u);
            const bool depth = (psm & 0x30u) == 0x30u;
            const bool sixteen = (psm & 0x7u) == 2u;
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    const uint32_t v = cpu.ReadVram(psm, fbp << 5, fbw ? fbw : 1u, x0 + x, y0 + y);
                    uint8_t *p = &rgb[(static_cast<size_t>(y) * width + x) * 3u];
                    if (depth)
                    {
                        // Show bits 8-15 of the depth value: neighbouring surfaces become visible as bands.
                        const uint8_t g = static_cast<uint8_t>(sixteen ? (v >> 8) : (v >> 12));
                        p[0] = p[1] = p[2] = g;
                    }
                    else if (sixteen)
                    {
                        p[0] = static_cast<uint8_t>((v & 31u) << 3);
                        p[1] = static_cast<uint8_t>(((v >> 5) & 31u) << 3);
                        p[2] = static_cast<uint8_t>(((v >> 10) & 31u) << 3);
                    }
                    else
                    {
                        p[0] = static_cast<uint8_t>(v);
                        p[1] = static_cast<uint8_t>(v >> 8);
                        p[2] = static_cast<uint8_t>(v >> 16);
                    }
                }
            const std::string path = opt.outDir + "/" + name + ".ppm";
            if (FILE *f = std::fopen(path.c_str(), "wb"))
            {
                std::fprintf(f, "P6\n%u %u\n255\n", width, height);
                std::fwrite(rgb.data(), 1, rgb.size(), f);
                std::fclose(f);
            }
        }

        void flushPass()
        {
            if (opt.stats && !passKey.empty())
                std::printf("[%7llu-%7llu] %s\n", static_cast<unsigned long long>(passStart),
                            static_cast<unsigned long long>(prims), passText.c_str());
        }

        void Submit(const GSPrimitiveBatch &batch) override
        {
            ++prims;
            const GSContext &c = batch.state.context;
            if (opt.stats)
            {
                char text[400];
                std::snprintf(text, sizeof(text),
                              "t=%d tme=%d abe=%d fge=%d fb=%u/%u/0x%x msk=%08x z=%u/0x%x zm=%d tex=%u/%u/0x%x %ux%u tfx=%u "
                              "cbp=%u test=%llx alpha=%llx clamp=%llx tex1=%llx",
                              int(batch.state.prim.type), batch.state.prim.tme, batch.state.prim.abe, batch.state.prim.fge,
                              c.frame.fbp, c.frame.fbw, c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.psm, c.zbuf.zmask,
                              batch.state.prim.tme ? c.tex0.tbp0 : 0u, batch.state.prim.tme ? c.tex0.tbw : 0u,
                              batch.state.prim.tme ? c.tex0.psm : 0u, batch.state.prim.tme ? 1u << c.tex0.tw : 0u,
                              batch.state.prim.tme ? 1u << c.tex0.th : 0u, c.tex0.tfx,
                              batch.state.prim.tme ? c.tex0.cbp : 0u, (unsigned long long)c.test,
                              batch.state.prim.abe ? (unsigned long long)c.alpha : 0ull, (unsigned long long)c.clamp,
                              (unsigned long long)c.tex1);
                if (passKey != text)
                {
                    --prims;
                    flushPass();
                    ++prims;
                    passKey = text;
                    passText = text;
                    passStart = prims;
                }
            }
            if (opt.describe.count(prims))
                describePrimitive(prims, batch);
            bool skip = prims < opt.first || prims > opt.last;
            if (opt.onlyFbp >= 0 && c.frame.fbp != static_cast<uint32_t>(opt.onlyFbp))
                skip = true;
            if (opt.skipTbpBelow >= 0 && batch.state.prim.tme && c.tex0.tbp0 < static_cast<uint32_t>(opt.skipTbpBelow))
                skip = true;
            if (batch.vertexCount == 3u && batch.state.prim.tme && !batch.state.prim.fst)
            {
                const int negative = (batch.vertices[0].q < 0.0f) + (batch.vertices[1].q < 0.0f) + (batch.vertices[2].q < 0.0f);
                behindAll += negative == 3;
                behindSome += negative == 1 || negative == 2;
                ++stTriangles;
            }
            lastFrame = c.frame;
            if (batch.vertexCount == 3u && batch.state.prim.tme && !batch.state.prim.fst)
            {
                const int negative = (batch.vertices[0].q < 0.0f) + (batch.vertices[1].q < 0.0f) + (batch.vertices[2].q < 0.0f);
                if ((opt.cullBehind && negative == 3) || (opt.cullCrossing && negative > 0))
                    skip = true;
            }
            frames[{c.frame.fbp, c.frame.psm}] = c.frame.fbw;
            if (!skip)
            {
            if (prims >= opt.largeFrom && prims <= opt.largeTo && largeReported < 24u && batch.vertexCount == 3u)
            {
                // Screen area of the triangle, from its raw vertex positions.
                const GSVertex *v = batch.vertices.data();
                const double area = std::abs((v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y)) / 2.0;
                if (area >= opt.largeArea)
                {
                    ++largeReported;
                    std::printf("--- large triangle, area %.0f px\n", area);
                    describePrimitive(prims, batch);
                }
            }
            }
            if (!skip)
            {
                GSPrimitiveBatch b = batch;
                if (opt.noZTest)
                    b.state.context.test = (b.state.context.test & ~(7ull << 16)) | (1ull << 16) | (1ull << 17);
                if (opt.noZWrite)
                    b.state.context.zbuf.zmask = true;
                if (opt.noBlend)
                    b.state.prim.abe = false;
                if (opt.noTex)
                    b.state.prim.tme = false;
                if (opt.noFog)
                    b.state.prim.fge = false;
                cpu.Submit(b);
                ++drawn;
            }
            if ((opt.every && prims % opt.every == 0u) || opt.dumpAt.count(prims))
            {
                char name[64];
                std::snprintf(name, sizeof(name), "prim_%07llu_fbp_%u", static_cast<unsigned long long>(prims), c.frame.fbp);
                dumpBuffer(name, c.frame.fbp, c.frame.fbw, c.frame.psm,
                           std::min<uint32_t>(c.frame.fbw * 64u, 640u), std::min<uint32_t>(c.scissor.y1 + 1u, 512u));
            }
        }
    };

    void parseList(const char *text, std::set<uint64_t> &out)
    {
        while (text && *text)
        {
            out.insert(std::strtoull(text, nullptr, 10));
            text = std::strchr(text, ',');
            if (text)
                ++text;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: gsreplay <capture.bin> <out_dir> [options] (see gsreplay.cpp)\n");
        return 1;
    }
    Options opt;
    opt.outDir = argv[2];
    for (int i = 3; i < argc; ++i)
    {
        const std::string a = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--cull-behind")
            opt.cullBehind = true; // drop perspective triangles whose vertices all have Q<0
        else if (a == "--cull-crossing")
            opt.cullCrossing = true; // also drop triangles with any Q<0 vertex
        else if (a == "--serial")
            opt.serial = true;
        else if (a == "--stats")
            opt.stats = true;
        else if (a == "--no-ztest")
            opt.noZTest = true;
        else if (a == "--no-zwrite")
            opt.noZWrite = true;
        else if (a == "--no-blend")
            opt.noBlend = true;
        else if (a == "--no-tex")
            opt.noTex = true;
        else if (a == "--no-fog")
            opt.noFog = true;
        else if (a == "--every" && next)
            opt.every = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--first" && next)
            opt.first = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--last" && next)
            opt.last = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--only-fbp" && next)
            opt.onlyFbp = std::atol(argv[++i]);
        else if (a == "--skip-tbp-below" && next)
            opt.skipTbpBelow = std::atol(argv[++i]);
        else if (a == "--dump-at" && next)
            parseList(argv[++i], opt.dumpAt);
        else if (a == "--describe" && next)
            parseList(argv[++i], opt.describe);
        else if (a == "--large" && next)
        {
            // --large FROM,TO[,MIN_AREA]: describe the first 24 triangles in the range above MIN_AREA pixels.
            const char *p = argv[++i];
            opt.largeFrom = std::strtoull(p, nullptr, 10);
            p = std::strchr(p, ',');
            opt.largeTo = p ? std::strtoull(p + 1, nullptr, 10) : ~0ull;
            p = p ? std::strchr(p + 1, ',') : nullptr;
            if (p)
                opt.largeArea = std::atof(p + 1);
        }
        else
        {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 1;
        }
    }
    if (opt.serial)
    {
        _putenv("PS2X_GS_THREADS=1");
        _putenv("PS2X_GS_ASYNC=0");
    }

    FILE *in = std::fopen(argv[1], "rb");
    if (!in)
    {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    char magic[8] = {};
    if (std::fread(magic, 1, 8, in) != 8 || std::memcmp(magic, gsrecord::kMagic, 8) != 0)
    {
        std::fprintf(stderr, "not a GS capture\n");
        return 1;
    }

    std::vector<uint8_t> vram(4u * 1024u * 1024u);
    static GSRegisters priv{};
    auto backendOwner = std::make_unique<FilterBackend>();
    FilterBackend *backend = backendOwner.get();
    backend->opt = opt;
    auto gs = std::make_unique<GS>();
    gs->setRasterBackend(std::move(backendOwner));
    gs->init(vram.data(), static_cast<uint32_t>(vram.size()), &priv);

    auto dumpDisplay = [&](uint32_t flip)
    {
        // Circuit 2 when enabled, else circuit 1.
        const bool second = (priv.pmode & 2u) != 0u;
        const uint64_t dispfb = second ? priv.dispfb2 : priv.dispfb1;
        const uint64_t display = second ? priv.display2 : priv.display1;
        const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
        const uint32_t fbw = static_cast<uint32_t>((dispfb >> 9) & 0x3Fu);
        const uint32_t psm = static_cast<uint32_t>((dispfb >> 15) & 0x1Fu);
        const uint32_t dbx = static_cast<uint32_t>((dispfb >> 32) & 0x7FFu);
        const uint32_t dby = static_cast<uint32_t>((dispfb >> 43) & 0x7FFu);
        const uint32_t magh = static_cast<uint32_t>((display >> 23) & 0xFu) + 1u;
        uint32_t width = (static_cast<uint32_t>((display >> 32) & 0xFFFu) + 1u) / magh;
        uint32_t height = static_cast<uint32_t>((display >> 44) & 0x7FFu) + 1u;
        if (!width || width > 720u)
            width = fbw * 64u ? fbw * 64u : 512u;
        if (!height || height > 576u)
            height = 448u;
        char name[64];
        std::snprintf(name, sizeof(name), "flip_%02u_fbp_%u", flip, fbp);
        backend->dumpBuffer(name, fbp, fbw, psm, width, height, dbx, dby);
        std::printf("flip %u: display fbp=%u fbw=%u psm=0x%x %ux%u at primitive %llu\n", flip, fbp, fbw, psm, width, height,
                    static_cast<unsigned long long>(backend->prims));
    };

    std::vector<uint8_t> payload;
    uint32_t flip = 0;
    bool seenPriv = false;
    for (;;)
    {
        uint32_t header[2];
        if (std::fread(header, 1, sizeof(header), in) != sizeof(header))
            break;
        payload.resize(header[1]);
        if (header[1] && std::fread(payload.data(), 1, header[1], in) != header[1])
            break;
        switch (header[0])
        {
        case gsrecord::Vram:
            std::memcpy(vram.data(), payload.data(), std::min(vram.size(), payload.size()));
            break;
        case gsrecord::State:
            if (!gs->debugLoadState(payload.data(), payload.size()))
            {
                std::fprintf(stderr, "state size mismatch: rebuild gsreplay against the runtime that recorded\n");
                return 1;
            }
            break;
        case gsrecord::Clut:
        {
            std::array<uint16_t, 512> clut{};
            std::array<uint32_t, 2> cbp{};
            std::memcpy(clut.data(), payload.data(), sizeof(clut));
            std::memcpy(cbp.data(), payload.data() + sizeof(clut), sizeof(cbp));
            backend->cpu.DebugSetClut(clut, cbp);
            break;
        }
        case gsrecord::Privileged:
        {
            uint64_t v[5];
            std::memcpy(v, payload.data(), sizeof(v));
            priv.pmode = v[0];
            priv.dispfb1 = v[1];
            priv.display1 = v[2];
            priv.dispfb2 = v[3];
            priv.display2 = v[4];
            if (seenPriv)
                dumpDisplay(flip++);
            seenPriv = true;
            break;
        }
        case gsrecord::GifPacket:
            gs->processGIFPacket(payload.data(), static_cast<uint32_t>(payload.size()));
            break;
        case gsrecord::NativeGifPacket:
            gs->processNativePackedGIFPacket(payload.data(), static_cast<uint32_t>(payload.size()));
            break;
        case gsrecord::NativeImage:
        {
            uint64_t setup[4];
            std::memcpy(setup, payload.data(), sizeof(setup));
            gs->uploadImageNative(setup[0], setup[1], setup[2], setup[3], payload.data() + sizeof(setup),
                                  static_cast<uint32_t>(payload.size() - sizeof(setup)));
            break;
        }
        case gsrecord::RegisterWrite:
        {
            uint64_t v[2];
            std::memcpy(v, payload.data(), sizeof(v));
            gs->writeRegister(static_cast<uint8_t>(v[0]), v[1]);
            break;
        }
        case gsrecord::ClearFramebuffer:
        {
            uint32_t v[2];
            std::memcpy(v, payload.data(), sizeof(v));
            gs->clearFramebufferContext(v[0], v[1]);
            break;
        }
        case gsrecord::ConsumeLocalToHost:
        {
            uint32_t maxBytes;
            std::memcpy(&maxBytes, payload.data(), 4);
            std::vector<uint8_t> sink(maxBytes);
            gs->consumeLocalToHostBytes(sink.data(), maxBytes);
            break;
        }
        case gsrecord::WriteVramPixel:
        {
            uint32_t v[6];
            std::memcpy(v, payload.data(), sizeof(v));
            gs->WriteVram(v[0], v[1], v[2], v[3], v[4], v[5]);
            break;
        }
        default:
            std::fprintf(stderr, "unknown chunk 0x%x\n", header[0]);
            break;
        }
    }
    std::fclose(in);
    backend->flushPass();
    dumpDisplay(flip);
    for (const auto &[key, fbw] : backend->frames)
    {
        char name[64];
        std::snprintf(name, sizeof(name), "end_fbp_%u_psm_%x", key.first, key.second);
        backend->dumpBuffer(name, key.first, fbw, key.second, std::min<uint32_t>(fbw * 64u, 640u), 512u);
    }
    std::printf("replayed %llu primitives (%llu drawn)\n", static_cast<unsigned long long>(backend->prims),
                static_cast<unsigned long long>(backend->drawn));
    std::printf("perspective triangles: %llu, entirely behind the camera (Q<0): %llu, crossing it: %llu\n",
                static_cast<unsigned long long>(backend->stTriangles), static_cast<unsigned long long>(backend->behindAll),
                static_cast<unsigned long long>(backend->behindSome));
    return 0;
}

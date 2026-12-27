// Kernel-side services for the renderer (see renderer.h): guest-capable host
// threads, interrupt delivery and physical-memory write watches.
#include "../game.h"
#include "gpu/renderer.h"
#include "kernel/kernel.h"
#include "kernel/threads.h"
#include "log.h"
#include "memory.h"
#include "os.h"

namespace scc::prompts
{
    void WorldTextureSeen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h, bool tiled,
                          uint32_t endian, uint32_t pitch);
    void FrTextureSeen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h, bool tiled,
                       uint32_t endian, uint32_t pitch);
    void DwTextureSeen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h, bool tiled,
                       uint32_t endian, uint32_t pitch);
}
namespace scc::hdmap
{
    void Seen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian,
              uint32_t pitch);   // qt_hdmap.cpp
}
namespace scc::outfit
{
    void TextureSeen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t baseSize, uint32_t endian,
                     uint32_t mipPhys, uint8_t* mipData, uint32_t mipSize);
}

namespace scc::renderer_host
{
    void StartWatchTrace() { scc::StartWatchTrace(); }
    void StopWatchTrace(const char* path) { scc::StopWatchTrace(path); }
    void TraceEvent(char type, uint32_t a, uint32_t b) { scc::TraceEvent(type, a, b); }

    void StartThread(void (*entry)(void*), void* arg, const char*)
    {
        if (!os::StartThread(entry, arg, 16 << 20))
            LogFatal("Renderer: could not start a thread");
    }

    void* AdoptThread(const char* name)
    {
        PPCContext& ctx = AdoptHostThread(0x40000);
        SetThreadName(0xFFFFFFFF, std::string("GPU: ") + (name && *name ? name : "worker"));
        return &ctx;
    }

    uint64_t CallInterrupt(void* p, uint32_t address, const uint64_t* args, size_t count)
    {
        auto& ctx = *static_cast<PPCContext*>(p);
        GuestThread* t = CurrentThread();
        PPCContext saved = ctx;
        ctx.r1.u64 = t ? t->stackBase - 0x80 : saved.r1.u64 - 0x100;
        if (t)
            ctx.r13.u64 = t->pcr;
        PPCRegister* regs[] = { &ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10 };
        for (size_t i = 0; i < count && i < 8; i++)
            regs[i]->u64 = args[i];
        SetCurrentImport(args && count && args[0] == 0 ? "(vblank interrupt)" : "(graphics interrupt)");
        CallGuest(ctx, address);
        uint64_t r = ctx.r3.u64;
        ctx = saved;
        return r;
    }

    void SetActiveCpu(void*, uint32_t cpu)
    {
        if (GuestThread* t = CurrentThread())
            St8(t->pcr + 0x10C, uint8_t(cpu));
    }

    void Log(const char* text) { scc::Log("%s", text); }
    void ExitProcess() { LogFlush(); os::ExitProcess(0); }

    uint8_t* PhysicalHostView() { return scc::PhysicalHostView(); }
    void WatchPhysical(uint32_t physStart, uint32_t length) { scc::WatchPhysical(physStart, length); }
    void SetPhysicalWriteCallback(void (*callback)(uint32_t, uint32_t)) { scc::SetPhysicalWriteCallback(callback); }
    void UnwatchPhysical(uint32_t start, uint32_t length) { scc::UnwatchPhysical(start, length); }
    void WorldTextureSeen(uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h, bool tiled,
                          uint32_t endian, uint32_t pitch, uint32_t mipPhys, uint8_t* mipData, uint32_t mipSize,
                          uint32_t baseSize)
    {
#if GAME_FR
        // Fracture's button icons (matched by content, redrawn for the input device).
        scc::prompts::FrTextureSeen(phys, data, format, w, h, tiled, endian, pitch);
        // Jet Brody's armour colours (matched by content).
        scc::outfit::TextureSeen(phys, data, format, baseSize, endian, mipPhys, mipData, mipSize);
#endif
#if GAME_JWSH
        scc::prompts::WorldTextureSeen(phys, data, format, w, h, tiled, endian, pitch);   // SCC_DUMP_UI_TEXTURES
#endif
#if GAME_DWG3
        // The button icons in Quantum Theory's interface sheets (matched by content).
        scc::prompts::DwTextureSeen(phys, data, format, w, h, tiled, endian, pitch);
        scc::hdmap::Seen(phys, data, format, w, h, tiled, endian, pitch);
#endif
#if GAME_WET
        // WET's in-world button prompts and Rubi's textures (matched by content).
        scc::prompts::WorldTextureSeen(phys, data, format, w, h, tiled, endian, pitch);
        scc::outfit::TextureSeen(phys, data, format, baseSize, endian, mipPhys, mipData, mipSize);
#endif
    }
}

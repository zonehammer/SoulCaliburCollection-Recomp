// Ultrawide fights in both games.
//
// Every camera (sub_82373400 in SoulCalibur IV, sub_82490530 in V: the same function,
// r3 = the camera, f1 = its view across, in turns) gets its matrix from that view and
// its shape at +32, width by height. For a wider picture both are made wider, so what
// is above and below stays and the sides open up. Afterwards the camera gets its own
// numbers back: the games copy them on and move them step by step.
//
// Only fights are shown wide; menus, films and loading stay 16:9 (DisplayAspect in
// xenia_bridge.cpp). The HUD stays in the middle (FrHudSqueeze in the Xenia patch).
//
// Cameras of another shape (shadows, 1.0) are left alone.
#include "game.h"

#if GAME_SC
#include "gpu/renderer.h"
#include "log.h"
#include "memory.h"
#include "os.h"
#include "ppc_context.h"

#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
    constexpr uint32_t kShape = 32, kView = 944;
    // Whether a fight is on. IV: the stage of the match, beside the round's clock: 6 loaded,
    // 7 the fighters' entrance, 1 "Fight!", 2 fighting, 3 K.O., 5 the result, 0 no fight.
    // Not 829EB4D8 or 829EB514 (they change with the moves, and the picture jumped to 16:9
    // and back) nor 82A2007C (stays set in the menus after a fight is left).
    // V: a value it has from the fight's opening to its end.
    // (The fighters' health stays set after a fight, and the menus' own 3D background uses
    // the same cameras.)
#if GAME_SC4
    constexpr uint32_t kFight = 0x82C34644;
#else
    constexpr uint32_t kFight = 0x82939988;
#endif

    float Read(uint32_t guest)
    {
        uint32_t v;
        std::memcpy(&v, scc::g_mem.base + guest, 4);
        return std::bit_cast<float>(__builtin_bswap32(v));
    }
    void Write(uint32_t guest, float f)
    {
        const uint32_t v = __builtin_bswap32(std::bit_cast<uint32_t>(f));
        std::memcpy(scc::g_mem.base + guest, &v, 4);
    }

    template <class Original> void Camera(PPCContext& ctx, Original original)
    {
        const uint32_t camera = ctx.r3.u32;
        const float shape = Read(camera + kShape), view = float(ctx.f1.f64);
        uint32_t fight;
        std::memcpy(&fight, scc::g_mem.base + kFight, 4);
        // SCC_WIDE_LOG=1: each camera that is, or stops being, shown wide, and gaps between them.
        static const bool s_trace = std::getenv("SCC_WIDE_LOG") != nullptr;
        if (s_trace)
        {
            static uint32_t s_fight = ~0u;
            static uint64_t s_wideNs = 0;
            static float s_oddShape = 0, s_oddView = 0;
            const uint64_t now = scc::os::MonotonicNs();
            const bool shapeOk = std::abs(shape - 16.0f / 9) <= 0.01f, viewOk = view > 0 && view < 0.5f;
            if (fight != s_fight)
                scc::Log("Wide: fight value %08X -> %08X", __builtin_bswap32(s_fight), __builtin_bswap32(fight));
            s_fight = fight;
            if ((!shapeOk || !viewOk) && (std::abs(shape - s_oddShape) > 0.01f || std::abs(view - s_oddView) > 0.02f))
            {
                scc::Log("Wide: camera %08X left alone, shape %.3f view %.4f", camera, shape, view);
                s_oddShape = shape, s_oddView = view;
            }
            if (fight && shapeOk && viewOk)
            {
                if (s_wideNs && now - s_wideNs > 100000000ull)
                    scc::Log("Wide: no fight camera for %.0f ms", double(now - s_wideNs) / 1e6);
                s_wideNs = now;
            }
        }
        if (!fight)
            scc::renderer::EndGameplayView();
        if (!fight || std::abs(shape - 16.0f / 9) > 0.01f || !(view > 0) || view >= 0.5f)
            return original();
        scc::renderer::NoteGameplayView();
        const float wide = scc::renderer::DisplayAspect() / (16.0f / 9);
        static float s_logged = 1;
        if (std::abs(wide - s_logged) > 0.001f)
        {
            s_logged = wide;
            scc::Log("Ultrawide: fights shown %.2f times as wide", wide);
        }
        if (wide < 1.001f)
            return original();
        constexpr double kPi = 3.14159265358979;
        Write(camera + kShape, shape * wide);
        ctx.f1.f64 = float(std::atan(wide * std::tan(view * kPi)) / kPi);
        original();
        Write(camera + kShape, shape);
        Write(camera + kView, view);
    }
}

#if GAME_SC4
extern "C" void __imp__sub_82373400(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_82373400) { Camera(ctx, [&] { __imp__sub_82373400(ctx, base); }); }
#else
extern "C" void __imp__sub_82490530(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_82490530) { Camera(ctx, [&] { __imp__sub_82490530(ctx, base); }); }
#endif
#endif

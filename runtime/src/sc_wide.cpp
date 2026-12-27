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
#include "ppc_context.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace
{
    constexpr uint32_t kShape = 32, kView = 944;
    // The object that runs a fight in IV, and a value V has from the fight's opening to
    // its end: 0 in all menus and story pictures. (The fighters' health stays set after a
    // fight, and the menus' own 3D background uses the same cameras.)
#if GAME_SC4
    constexpr uint32_t kFight = 0x829EB514;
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

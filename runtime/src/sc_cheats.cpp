// SoulCalibur IV and V: cheats. All off unless the player turns them on.
//
// Both games keep the two fighters in one fixed table, laid out alike:
//                          IV          V
//   health of fighter 1    82C5289C    82958F5C    (float, 240 = full; the full value 4 bytes before)
//   the shown copy         + 0xC in both
//   to fighter 2           + 0x5A9D0   + 0x5DB10
//   the round's clock      82C34670    82935A1C    (words: limit, -, -, seconds left, 60ths left, -, frames gone)
// Run on the game's own thread, once a frame, when it reads player 1's controller.
#include "game.h"
#if GAME_SC
#include "log.h"
#include "memory.h"
#include "options.h"

#include <cstring>

namespace scc
{
    namespace
    {
#if GAME_SC4
        constexpr uint32_t kHealth = 0x82C5289C, kNext = 0x5A9D0, kClock = 0x82C34670;
#else
        constexpr uint32_t kHealth = 0x82958F5C, kNext = 0x5DB10, kClock = 0x82935A1C;
#endif
        uint32_t Get(uint32_t a) { uint32_t v; std::memcpy(&v, g_mem.base + a, 4); return __builtin_bswap32(v); }
        void Put(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(g_mem.base + a, &v, 4); }
        float GetF(uint32_t a) { const uint32_t v = Get(a); float f; std::memcpy(&f, &v, 4); return f; }
        void PutF(uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); Put(a, v); }

        void Once(bool& said, const char* what)
        {
            if (!said)
                Log("Cheats: %s", what);
            said = true;
        }
        // Standing (health above nothing) with a sensible full value: a round is on.
        bool Standing(uint32_t health)
        {
            const float full = GetF(health - 4), now = GetF(health);
            return full >= 1.0f && full <= 10000.0f && now > 0.0f && now <= full;
        }
    }

    void CheatsPoll()
    {
        static bool s_god = false, s_hit = false, s_clock = false;
        const uint32_t one = kHealth, two = kHealth + kNext;
        if (options::GodMode() && Standing(one) && GetF(one) < GetF(one - 4))
        {
            const float full = GetF(one - 4);
            PutF(one, full);
            PutF(one + 0xC, full);
            Once(s_god, "player 1's health put back");
        }
        // The next hit finishes the round, as the game itself does it.
        if (options::OneHitKills() && Standing(two) && GetF(two) > 1.0f)
        {
            PutF(two, 1.0f);
            PutF(two + 0xC, 1.0f);
            Once(s_hit, "the other fighter is down to one hit");
        }
        if (options::StopClock())
        {
            const uint32_t limit = Get(kClock), gone = Get(kClock + 24);
            if (limit >= 1 && limit <= 999 && gone > 60 && gone < limit * 60)
            {
                Put(kClock + 24, 60);
                Put(kClock + 12, limit - 1);
                Put(kClock + 16, 0);
                Once(s_clock, "the round's clock stands still");
            }
        }
    }
}
#endif

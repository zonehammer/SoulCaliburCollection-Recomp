// SoulCalibur IV's side select screen shows an Xbox pad for each side. Here it shows what
// the player on that side holds: the game's own picture for an Xbox pad, ours for a
// PlayStation pad or the keyboard (launcher/art_side, made by tools/make_device_art.py).
//
// Both sides draw the same texture, so the texture itself can't be changed. Instead the
// draw is pointed at an address of ours (DrawTexture), and the renderer asks for the
// picture at that address like for any button picture (Picture, from prompts.cpp).
//
// Either player can take either side. The small ring of light beside each player's
// number, which moves along with it, says who is where; it is drawn after the pads, so
// a change shows one picture later. Its Xbox sign becomes a plain button for the others.
//
// SCC_NO_SIDE_PICTURES=1 turns it off; SCC_SIDE_DEVICES=12 shows player 1 with a
// PlayStation pad and player 2 with the keyboard (0 is an Xbox pad).
#include "game.h"

#if GAME_SC4
#include "sc_side.h"

#include "input.h"
#include "log.h"
#include "memory.h"
#include "menu_art.h"
#include "options.h"
#include "prompt_art.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace scc::renderer
{
    bool DecodePng(const std::vector<uint8_t>& png, int& w, int& h, std::vector<uint8_t>& rgba);
}

namespace scc::side
{
    namespace
    {
        constexpr uint32_t kPadW = 280, kPadH = 170, kRing = 64;
        constexpr uint64_t kRings[2] = { 0x13534E56A5AFDDBBull, 0x82D7E1CEDFA763B0ull };   // FNV-1a of the texture as it is in memory
        // Pictures 1 and 2: the PlayStation pad and the keyboard. 3 and 4: the rings of
        // light of players 1 and 2 without the sign. 5 and 6: 1 and 2 dark, for a side
        // nobody has taken yet (NO ENTRY).
        constexpr int kPictures = 6;
        constexpr float kDark = 0.40f;   // measured on the game's own two pads
        constexpr uint32_t kSlot = 0x40000;   // more than either texture takes
        std::atomic<uint32_t> s_block{ 0 };
        std::atomic<const uint8_t*> s_window{ nullptr };   // physical memory as the renderer sees it
        int s_side[2] = { 0, 1 };              // who is on the left and on the right (GPU thread only)

        uint32_t Address(int kind)
        {
            uint32_t block = s_block.load();
            if (!block)
            {
                block = g_mem.physical.Alloc(kSlot * kPictures, 0x10000, 0, 0xFFFFFFFF);
                if (!block)
                {
                    static bool s_told = false;
                    if (!s_told)
                        Log("Side select: no memory for the pictures");
                    s_told = true;
                    return 0;
                }
                const uint32_t view = PhysicalToView(block, 0xA0000000);
                g_mem.Commit(view, kSlot * kPictures);
                std::memset(g_mem.base + view, 0, kSlot * kPictures);
                RegisterPhysicalAllocation(block, kSlot * kPictures, 0xA0000000);
                s_block = block;
            }
            return block + uint32_t(kind - 1) * kSlot;
        }

        // The game has the pad twice: bright (129 of 255 on average) and dark (52).
        bool Dark(uint32_t phys)
        {
            const uint8_t* p = g_mem.base + PhysicalToView(phys, 0xA0000000);
            uint32_t sum = 0, n = 0;
            for (uint32_t i = 0; i < 288 * 160; i += 61, n++)
                sum += p[i * 4 + 2];
            return sum < n * 90;
        }

        // The ring of player 1 or 2 (0, 1); -1: another picture.
        int Ring(uint32_t phys, float x)
        {
            const uint8_t* p = g_mem.base + PhysicalToView(phys, 0xA0000000);
            uint64_t hash = 0xcbf29ce484222325ull;
            for (uint32_t i = 0; i < kRing * kRing; i++)   // DXT5: a byte a texel
                hash = (hash ^ p[i]) * 0x100000001b3ull;
            static const bool s_list = std::getenv("SCC_DUMP_ICONS") != nullptr;
            if (s_list)
                Log("Side select: 64x64 picture %016llX at %.2f", static_cast<unsigned long long>(hash), x);
            return hash == kRings[0] ? 0 : hash == kRings[1] ? 1 : -1;
        }
    }

    uint32_t DrawTexture(uint32_t phys, uint32_t format, uint32_t w, uint32_t h, float x)
    {
        static const bool s_off = std::getenv("SCC_NO_SIDE_PICTURES") != nullptr;
        if (s_off)
            return 0;
        if (format == 6 && w == kPadW && h == kPadH)
        {
            const int side = x < 0 ? 0 : 1, device = PlayerDevice(uint32_t(s_side[side]));
            static int s_logged[2] = { -1, -1 };
            if (s_logged[side] != device)
            {
                static const char* kNames[] = { "an Xbox pad", "a PlayStation pad", "the keyboard" };
                Log("Side select: %s on the %s side (player %d)", kNames[device], side ? "right" : "left", s_side[side] + 1);
                s_logged[side] = device;
            }
            return device ? Address(Dark(phys) ? 4 + device : device) : 0;
        }
        if (format == 20 && w == kRing && h == kRing)
            if (const int player = Ring(phys, x); player >= 0)
            {
                // In the middle nobody has a side yet: player 1 left, player 2 right.
                if (x < -0.2f)
                    s_side[0] = player, s_side[1] = !player;
                else if (x > 0.4f)
                    s_side[1] = player, s_side[0] = !player;
                return PlayerDevice(uint32_t(player)) ? Address(3 + player) : 0;
            }
        return 0;
    }

    void SetWindow(const uint8_t* physical) { s_window = physical; }

    int Ours(const uint8_t* data)
    {
        const uint32_t block = s_block.load();
        if (!block || !data)
            return 0;
        for (int kind = 1; kind <= kPictures; kind++)
            if (data == s_window.load() + block + uint32_t(kind - 1) * kSlot)
                return kind;
        return 0;
    }

    namespace
    {
        // Makes a picture smaller: the average of what each new pixel covers.
        std::vector<uint8_t> Shrink(const std::vector<uint8_t>& in, int w, int h, int ow, int oh)
        {
            std::vector<uint8_t> out(size_t(ow) * oh * 4);
            for (int y = 0; y < oh; y++)
                for (int x = 0; x < ow; x++)
                {
                    const float x0 = float(x) * w / ow, x1 = float(x + 1) * w / ow, y0 = float(y) * h / oh, y1 = float(y + 1) * h / oh;
                    float sum[4] = {}, area = 0;
                    for (int v = int(y0); v < std::min(h, int(std::ceil(y1))); v++)
                        for (int u = int(x0); u < std::min(w, int(std::ceil(x1))); u++)
                        {
                            const float part = (std::min(x1, float(u + 1)) - std::max(x0, float(u))) * (std::min(y1, float(v + 1)) - std::max(y0, float(v)));
                            const uint8_t* s = &in[(size_t(v) * w + u) * 4];
                            const float a = s[3] * part;
                            for (int c = 0; c < 3; c++)
                                sum[c] += s[c] * a;
                            sum[3] += a;
                            area += part;
                        }
                    uint8_t* d = &out[(size_t(y) * ow + x) * 4];
                    for (int c = 0; c < 3; c++)
                        d[c] = uint8_t(sum[3] > 0 ? std::min(255.0f, sum[c] / sum[3] + 0.5f) : 255.0f);
                    d[3] = uint8_t(std::min(255.0f, sum[3] / std::max(area, 1e-6f) + 0.5f));
                }
            return out;
        }

        // A ring of four parts round a plain metal button, the player's part lit.
        std::vector<uint8_t> DrawRing(int player, int size)
        {
            std::vector<uint8_t> out(size_t(size) * size * 4);
            const float k = 64.0f / size;
            auto cover = [&](float d) { return std::clamp(0.5f - d / k, 0.0f, 1.0f); };
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++)
                {
                    const float px = (x + 0.5f) * k - 35.0f, py = (y + 0.5f) * k - 32.0f, r = std::hypot(px, py);
                    float c[3] = { 10, 11, 12 }, a = cover(r - 23.0f);
                    auto over = [&](float m, float cr, float cg, float cb) {
                        c[0] += (cr - c[0]) * m, c[1] += (cg - c[1]) * m, c[2] += (cb - c[2]) * m;
                    };
                    const float gap = std::min(std::abs(px), std::abs(py));
                    const float part = cover(std::abs(r - 18.0f) - 3.2f) * std::clamp((gap - 2.0f) / k + 0.5f, 0.0f, 1.0f);
                    const bool lit = py < 0 && (player == 0 ? px < 0 : px > 0);
                    const float shine = 1.0f - 0.35f * std::abs(r - 18.0f) / 3.2f;
                    if (lit)
                        over(part, 120 * shine, 235 * shine, 40 * shine);
                    else
                        over(part, 78 * shine, 80 * shine, 82 * shine);
                    const float light = std::clamp(0.72f - (px * 0.25f + py * 0.75f) / 24.0f, 0.25f, 1.0f);
                    over(cover(r - 12.8f), 205 * light, 208 * light, 210 * light);
                    uint8_t* d = &out[(size_t(y) * size + x) * 4];
                    for (int i = 0; i < 3; i++)
                        d[i] = uint8_t(std::clamp(c[i], 0.0f, 255.0f));
                    d[3] = uint8_t(a * 255 + 0.5f);
                }
            return out;
        }
    }

    bool Picture(int kind, uint32_t, uint32_t w, uint32_t h, bool, uint32_t, uint32_t, const uint8_t*, uint32_t& scale,
                 std::vector<uint8_t>* rgba)
    {
        const bool pad = kind <= 2 || kind >= 5;
        if (pad ? w != kPadW || h != kPadH : w != kRing || h != kRing)
            return false;
        if (!rgba)
        {
            scale = uint32_t(std::clamp(scc::options::RunningResolutionScale(), 1, 4));
            return true;
        }
        if (!pad)
        {
            *rgba = DrawRing(kind - 3, int(kRing * scale));
            return true;
        }
        const menu_art::File* file = menu_art::Find(kind == 1 || kind == 5 ? "side_playstation" : "side_keyboard");
        int pw = 0, ph = 0;
        std::vector<uint8_t> px;
        if (!file || !renderer::DecodePng(std::vector<uint8_t>(file->data, file->data + file->size), pw, ph, px))
        {
            Log("Side select: picture %d can't be read", kind);
            return false;
        }
        *rgba = Shrink(px, pw, ph, int(w * scale), int(h * scale));
        const float light = kind >= 5 ? kDark : 1.0f;
        for (size_t i = 0; i < rgba->size(); i += 4)
        {
            uint8_t* d = &(*rgba)[i];
            std::swap(d[0], d[2]);   // the game's picture is stored blue first
            for (int c = 0; c < 3; c++)
                d[c] = uint8_t(d[c] * light + 0.5f);
        }
        return true;
    }
}
#endif

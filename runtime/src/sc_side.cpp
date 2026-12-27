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
// a change shows one picture later. It is always ours: the lit quarter stays, the X in
// the middle is a small pad or keyboard. The X on the game's own pad is covered too.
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
        // Our pictures. A player's light is Light + 0 / 1, with the keyboard's sign + 2.
        // The pads come bright, and + 1 dark for a side nobody has taken yet (NO ENTRY).
        enum Kind { None, Light, PlayStation = Light + 4, Keyboard = PlayStation + 2, Xbox = Keyboard + 2, Last = Xbox + 1 };
        constexpr int kPictures = Last;
        constexpr float kDark = 0.40f;   // measured on the game's own two pads
        constexpr uint32_t kSlot = 0x40000;   // more than either texture takes
        std::atomic<uint32_t> s_block{ 0 };
        std::atomic<const uint8_t*> s_window{ nullptr };   // physical memory as the renderer sees it
        std::atomic<uint32_t> s_xbox[2]{};     // where the game has its own pad, bright and dark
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

        // A texel of a tiled 32-bit texture, in bytes.
        uint32_t Tiled(uint32_t x, uint32_t y, uint32_t pitch)
        {
            const uint32_t outer = ((y >> 5) * (pitch >> 5) + (x >> 5)) << 6, inner = (((y >> 1) & 7) << 3) | (x & 7);
            const uint32_t at = (outer | inner) << 2, bank = (y >> 4) & 1, pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
            return ((y & 1) << 4) | (pipe << 6) | (bank << 11) | (at & 15) | (((at >> 4) & 1) << 5) | (((at >> 5) & 7) << 8) | (at >> 8 << 12);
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
            const int dark = Dark(phys);
            if (!device)
                s_xbox[dark] = phys;
            return Address((device == 1 ? PlayStation : device == 2 ? Keyboard : Xbox) + dark);
        }
        if (format == 20 && w == kRing && h == kRing)
            if (const int player = Ring(phys, x); player >= 0)
            {
                // In the middle nobody has a side yet: player 1 left, player 2 right.
                if (x < -0.2f)
                    s_side[0] = player, s_side[1] = !player;
                else if (x > 0.4f)
                    s_side[1] = player, s_side[0] = !player;
                return Address(Light + player + (PlayerDevice(uint32_t(player)) == 2 ? 2 : 0));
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

        // The game's own pad, larger, with a plain button instead of the X.
        std::vector<uint8_t> OwnPad(uint32_t phys, int scale)
        {
            const uint8_t* p = g_mem.base + PhysicalToView(phys, 0xA0000000);
            const int w = int(kPadW), h = int(kPadH), ow = w * scale, oh = h * scale;
            std::vector<float> in(size_t(w) * h * 4);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    const uint8_t* s = p + Tiled(uint32_t(x), uint32_t(y), 288);   // A R G B
                    float* d = &in[(size_t(y) * w + x) * 4];
                    const float a = s[0] / 255.0f;
                    d[0] = s[1] * a, d[1] = s[2] * a, d[2] = s[3] * a, d[3] = a;
                }
            // The maker's name, pressed into the upper edge: smooth from the row above to the one below.
            for (int y = 43; y <= 48; y++)
                for (int x = 125 * 4; x < 160 * 4; x++)
                {
                    const float t = (y - 42) / 7.0f;
                    in[size_t(y) * w * 4 + x] = in[size_t(42) * w * 4 + x] * (1 - t) + in[size_t(49) * w * 4 + x] * t;
                }
            auto weight = [](float t, float* k) {   // Catmull-Rom
                k[0] = t * (-0.5f + t * (1.0f - 0.5f * t)), k[1] = 1 + t * t * (-2.5f + 1.5f * t);
                k[2] = t * (0.5f + t * (2.0f - 1.5f * t)), k[3] = t * t * (-0.5f + 0.5f * t);
            };
            std::vector<uint8_t> out(size_t(ow) * oh * 4);
            // The middle and the half axes of the X, in the game's pixels.
            constexpr float kX = 142.0f, kY = 87.5f, kRx = 14.8f, kRy = 12.9f;
            const float metal = Dark(phys) ? kDark : 1.0f;
            for (int y = 0; y < oh; y++)
                for (int x = 0; x < ow; x++)
                {
                    const float u = (x + 0.5f) / scale - 0.5f, v = (y + 0.5f) / scale - 0.5f;
                    const int iu = int(std::floor(u)), iv = int(std::floor(v));
                    float ku[4], kv[4], c[4] = {};
                    weight(u - iu, ku), weight(v - iv, kv);
                    for (int j = 0; j < 4; j++)
                        for (int i = 0; i < 4; i++)
                        {
                            const float* s = &in[(size_t(std::clamp(iv + j - 1, 0, h - 1)) * w + std::clamp(iu + i - 1, 0, w - 1)) * 4];
                            for (int n = 0; n < 4; n++)
                                c[n] += s[n] * ku[i] * kv[j];
                        }
                    const float a = std::clamp(c[3], 0.0f, 1.0f);
                    for (int n = 0; n < 3; n++)
                        c[n] = a > 0.001f ? std::clamp(c[n] / a, 0.0f, 255.0f) : 255.0f;
                    const float dx = (u + 0.5f - kX) / kRx, dy = (v + 0.5f - kY) / kRy, r = std::sqrt(dx * dx + dy * dy);
                    if (const float m = std::clamp((1 - r) * kRy * scale + 0.5f, 0.0f, 1.0f); m > 0)
                    {
                        const float nz = std::sqrt(std::max(0.0f, 1 - r * r * 0.85f));
                        const float lit = std::clamp(-dx * 0.25f - dy * 0.55f + nz * 0.78f, 0.0f, 1.2f);
                        const float shine = std::pow(std::clamp(-dx * 0.30f - dy * 0.45f + nz * 0.84f, 0.0f, 1.0f), 30.0f) * 40;
                        const float edge = 1 - 0.45f * std::clamp((r - 0.82f) / 0.18f, 0.0f, 1.0f);
                        const float g = std::min(255.0f, (70 + 150 * lit) * edge + shine) * metal;
                        c[0] += (g * 0.98f - c[0]) * m, c[1] += (g - c[1]) * m, c[2] += (std::min(255.0f, g * 1.02f) - c[2]) * m;
                    }
                    uint8_t* d = &out[(size_t(y) * ow + x) * 4];
                    for (int n = 0; n < 3; n++)
                        d[n] = uint8_t(c[n] + 0.5f);
                    d[3] = uint8_t(a * 255 + 0.5f);
                }
            return out;
        }
    }

    bool Picture(int kind, uint32_t, uint32_t w, uint32_t h, bool, uint32_t, uint32_t, const uint8_t*, uint32_t& scale,
                 std::vector<uint8_t>* rgba)
    {
        const bool light = kind < PlayStation;
        if (light ? w != kRing || h != kRing : w != kPadW || h != kPadH)
            return false;
        if (!rgba)
        {
            scale = uint32_t(std::clamp(scc::options::RunningResolutionScale(), 1, 4));
            return true;
        }
        if (kind >= Xbox)
        {
            const uint32_t phys = s_xbox[kind - Xbox];
            if (!phys)
                return false;
            *rgba = OwnPad(phys, int(scale));
        }
        else
        {
            static const char* kLights[] = { "side_light1", "side_light2", "side_light1_keyboard", "side_light2_keyboard" };
            const menu_art::File* file = menu_art::Find(light ? kLights[kind - Light] : kind < Keyboard ? "side_playstation" : "side_keyboard");
            int pw = 0, ph = 0;
            std::vector<uint8_t> px;
            if (!file || !renderer::DecodePng(std::vector<uint8_t>(file->data, file->data + file->size), pw, ph, px))
            {
                Log("Side select: picture %d can't be read", kind);
                return false;
            }
            *rgba = Shrink(px, pw, ph, int(w * scale), int(h * scale));
        }
        if (light)
            return true;
        const float dim = kind == PlayStation + 1 || kind == Keyboard + 1 ? kDark : 1.0f;
        for (size_t i = 0; i < rgba->size(); i += 4)
        {
            uint8_t* d = &(*rgba)[i];
            std::swap(d[0], d[2]);   // the game's picture is stored blue first
            for (int c = 0; c < 3; c++)
                d[c] = uint8_t(d[c] * dim + 0.5f);
        }
        return true;
    }
}
#endif

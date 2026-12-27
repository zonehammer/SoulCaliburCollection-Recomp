// SoulCalibur IV's and V's button pictures, drawn again: sharper for an Xbox pad, and for a
// PlayStation pad or the keyboard. Plain functions with no runtime dependencies but the letters'
// font, so they can be tried without the games (tools/button_sheet.cpp).
//
// Both games have the same 192 x 192 picture of buttons (DXT5), and V a second one of 256 x 144
// with the triggers, stick clicks, Start and Back. They are recognised by a hash of their contents
// (LinearBlocks in prompts.cpp). A picture's red, green and blue are how much is there, its alpha
// how light it is; the games give it its colour: white, or for A, B, X and Y a palette of its own
// (256 x 32, DXT1: dark to light green, red, blue, orange). For the PlayStation signs and the keys
// the palettes are replaced as well (Palette).
//
// Drawn in the materials the games use: glossy glass for the four buttons, worn steel plates with
// white letters in a dark outline for the rest. The console's own logo is a plain controller here.
// Everything is drawn in the picture's own pixels, from the middle of its cell.
#pragma once
#include "scc_letters.h"
#include "prompt_art.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <vector>

namespace scc::icons
{
    using prompt_art::Label;
    using prompt_art::Rgba;
    using prompt_art::Seg;

    enum class Style { Xbox, PlayStation, Keyboard };
    enum class Sheet { None, Pad, More };

    // pad: the button. DPAD: all ways; P1 - P4: which controller.
    struct Button { const char* pad; int x, y, w, h; };
    inline constexpr int kPadSide = 192, kMoreW = 256, kMoreH = 144;
    inline constexpr Button kPad[] = {
        { "A", 0, 0, 64, 32 }, { "B", 64, 0, 64, 32 }, { "X", 128, 0, 64, 32 },
        { "Y", 0, 32, 64, 32 }, { "LB", 64, 32, 64, 32 }, { "RB", 128, 32, 64, 32 },
        { "L", 0, 64, 64, 32 }, { "R", 64, 64, 64, 32 }, { "GUIDE", 128, 64, 64, 32 },
        { "DPAD_UDLR", 0, 96, 64, 32 }, { "DPAD_UD", 64, 96, 64, 32 }, { "DPAD_LR", 128, 96, 64, 32 },
        { "DPAD_U", 0, 128, 64, 32 }, { "DPAD_D", 64, 128, 64, 32 }, { "DPAD_L", 128, 128, 64, 32 },
        { "DPAD_R", 0, 160, 64, 32 }, { "DPAD_", 64, 160, 64, 32 },
    };
    inline constexpr Button kMore[] = {
        { "LT", 0, 0, 64, 48 }, { "RT", 64, 0, 64, 48 }, { "LTHUMB", 128, 0, 64, 48 }, { "RTHUMB", 192, 0, 64, 48 },
        { "START", 0, 48, 64, 48 }, { "BACK", 64, 48, 64, 48 }, { "P1", 128, 48, 64, 48 }, { "P2", 192, 48, 64, 48 },
        { "P3", 0, 96, 64, 48 }, { "P4", 64, 96, 64, 48 },
    };

    struct Canvas
    {
        int w = 0, h = 0;
        std::vector<uint8_t> px;
    };

    // Another picture as the GPU's own filter would enlarge it.
    inline Canvas Enlarge(const std::vector<Rgba>& src, int w, int h, int scale)
    {
        Canvas c{ w * scale, h * scale, {} };
        c.px.resize(size_t(c.w) * c.h * 4);
        for (int y = 0; y < c.h; y++)
        {
            const float fy = (y + 0.5f) / scale - 0.5f;
            const int y0 = int(std::floor(fy));
            const float ty = fy - y0;
            const Rgba *up = &src[size_t(std::clamp(y0, 0, h - 1)) * w], *down = &src[size_t(std::clamp(y0 + 1, 0, h - 1)) * w];
            for (int x = 0; x < c.w; x++)
            {
                const float fx = (x + 0.5f) / scale - 0.5f;
                const int x0 = int(std::floor(fx)), l = std::clamp(x0, 0, w - 1), r = std::clamp(x0 + 1, 0, w - 1);
                const float tx = fx - x0;
                auto mix = [&](uint8_t a, uint8_t b, uint8_t d, uint8_t e) {
                    return uint8_t((a * (1 - tx) + b * tx) * (1 - ty) + (d * (1 - tx) + e * tx) * ty + 0.5f);
                };
                uint8_t* o = &c.px[(size_t(y) * c.w + x) * 4];
                o[0] = mix(up[l].r, up[r].r, down[l].r, down[r].r);
                o[1] = mix(up[l].g, up[r].g, down[l].g, down[r].g);
                o[2] = mix(up[l].b, up[r].b, down[l].b, down[r].b);
                o[3] = mix(up[l].a, up[r].a, down[l].a, down[r].a);
            }
        }
        return c;
    }

    // ---- Drawing: a function gives the colour at a point, in the texture's own pixels ----
    struct Ink
    {
        float r = 0, g = 0, b = 0, a = 0;
        void Over(float r_, float g_, float b_, float a_)
        {
            a_ = std::clamp(a_, 0.0f, 1.0f);
            const float oa = a_ + a * (1 - a_);
            if (oa <= 0)
                return;
            r = (r_ * a_ + r * a * (1 - a_)) / oa;
            g = (g_ * a_ + g * a * (1 - a_)) / oa;
            b = (b_ * a_ + b * a * (1 - a_)) / oa;
            a = oa;
        }
    };
    template <typename F>
    Canvas Paint(int w, int h, float scale, F&& shade)
    {
        Canvas c{ w, h, {} };
        c.px.resize(size_t(w) * h * 4);
        constexpr int kSub = 4;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                float sum[4] = {};
                for (int j = 0; j < kSub; j++)
                    for (int i = 0; i < kSub; i++)
                    {
                        const Ink p = shade((x + (i + 0.5f) / kSub) / scale, (y + (j + 0.5f) / kSub) / scale);
                        sum[0] += p.r * p.a, sum[1] += p.g * p.a, sum[2] += p.b * p.a, sum[3] += p.a;
                    }
                uint8_t* d = &c.px[(size_t(y) * w + x) * 4];
                if (sum[3] <= 0)
                    continue;
                for (int k = 0; k < 3; k++)
                    d[k] = uint8_t(std::clamp(sum[k] / sum[3] + 0.5f, 0.0f, 255.0f));
                d[3] = uint8_t(std::min(255.0f, sum[3] / (kSub * kSub) * 255 + 0.5f));
            }
        return c;
    }
    inline float Step(float a, float b, float v) { const float t = std::clamp((v - a) / (b - a), 0.0f, 1.0f); return t * t * (3 - 2 * t); }
    inline float Mix(float a, float b, float t) { return a + (b - a) * t; }
    inline float RoundBox(float x, float y, float hx, float hy, float r)   // below 0 inside
    {
        const float dx = std::fabs(x) - hx + r, dy = std::fabs(y) - hy + r;
        return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
    }

    // What is on a button: letters or a sign. Dist: how far a point (from the middle) is outside.
    struct Mark
    {
        std::vector<Seg> segs;
        float width = 6, ring = 0;
        std::vector<float> field;   // letters: their distances at kField x kField points
        static constexpr int kField = 256;
        static constexpr float kReach = 60;
        float Dist(float x, float y) const
        {
            if (!field.empty())
            {
                const float k = (kField - 1) / (2 * kReach), fx = std::clamp((x + kReach) * k, 0.0f, kField - 1.001f), fy = std::clamp((y + kReach) * k, 0.0f, kField - 1.001f);
                const int i = int(fx), j = int(fy);
                const float u = fx - i, v = fy - j, *f = &field[size_t(j) * kField + i];
                return (f[0] * (1 - u) + f[1] * u) * (1 - v) + (f[kField] * (1 - u) + f[kField + 1] * u) * v;
            }
            float d = ring > 0 ? std::fabs(std::hypot(x, y) - ring) - width / 2 : 1e9f;
            for (auto& s : segs)
                d = std::min(d, prompt_art::SegDist(x, y, s) - width / 2);
            return d;
        }
        void Outline(const std::vector<Seg>& lines)
        {
            field.resize(size_t(kField) * kField);
            for (int j = 0; j < kField; j++)
                for (int i = 0; i < kField; i++)
                {
                    const float x = (2.0f * i / (kField - 1) - 1) * kReach, y = (2.0f * j / (kField - 1) - 1) * kReach;
                    float d = 1e9f;
                    int turns = 0;
                    for (auto& s : lines)
                    {
                        d = std::min(d, prompt_art::SegDist(x, y, s));
                        if ((s.y0 <= y) != (s.y1 <= y) && s.x0 + (y - s.y0) / (s.y1 - s.y0) * (s.x1 - s.x0) > x)
                            turns += s.y1 > s.y0 ? 1 : -1;
                    }
                    field[size_t(j) * kField + i] = turns ? -d : d;
                }
        }
    };
    // A word no wider and no higher than this, in the middle.
    inline Mark Words(const std::string& text, float wide, float high)
    {
        Mark m;
        if (text.size() == 1 && std::strchr("<>^v", text[0]))   // the arrow keys: a drawn arrow
        {
            const float s = high * 0.5f, k = s * 0.8f;
            const int way = text[0] == '<' ? 0 : text[0] == '>' ? 1 : text[0] == '^' ? 2 : 3;
            auto turned = [&](float a, float b, float c, float d) {   // drawn pointing left
                auto t = [&](float x, float y, float& ox, float& oy) {
                    ox = way == 0 ? x : way == 1 ? -x : y, oy = way < 2 ? y : way == 2 ? x : -x;
                };
                Seg g;
                t(a, b, g.x0, g.y0), t(c, d, g.x1, g.y1);
                m.segs.push_back(g);
            };
            turned(-s, 0, s, 0), turned(-s, 0, -s + k, -k), turned(-s, 0, -s + k, k);
            m.width = high * 0.24f;
            return m;
        }
        if (const auto lines = letters::Word(text, 0, 0, wide, high); !lines.empty())
        {
            m.Outline(lines);
            return m;
        }
        Label l;   // no font on this PC: plain strokes
        l.text = text;
        std::vector<prompt_art::Box> none;
        prompt_art::LabelStrokes(l, 0, 0, wide, high, m.segs, none, m.width);
        return m;
    }
    // A cross, B circle, X square, Y triangle; s: half its size.
    inline Mark Sign(char pad, float s)
    {
        Mark m;
        m.width = s * 0.42f;
        if (pad == 'A')
            m.segs = { { -s * 0.8f, -s * 0.8f, s * 0.8f, s * 0.8f }, { s * 0.8f, -s * 0.8f, -s * 0.8f, s * 0.8f } };
        else if (pad == 'B')
            m.ring = s * 0.92f;
        else if (pad == 'X')
        {
            const float k = s * 0.78f;
            m.segs = { { -k, -k, k, -k }, { k, -k, k, k }, { k, k, -k, k }, { -k, k, -k, -k } };
        }
        else
            m.segs = { { 0, -s * 1.02f, s * 0.98f, s * 0.64f }, { s * 0.98f, s * 0.64f, -s * 0.98f, s * 0.64f }, { -s * 0.98f, s * 0.64f, 0, -s * 1.02f } };
        return m;
    }

    // Soft edge: 1 inside, 0 outside, over a pixel of the game's picture.
    inline float In(float d, float soft = 0.35f) { return 1 - Step(-soft, soft, d); }
    inline void Grey(Ink& p, float v, float a) { p.Over(v, v, v, a); }
    inline void Letters(Ink& p, const Mark& m, float x, float y, float v, float edge = 0)
    {
        const float d = m.Dist(x, y);
        if (edge > 0)
            Grey(p, 14, In(d - edge, 0.6f) * 0.95f);
        Grey(p, v, In(d));
    }
    // An arrow head pointing up, its tip at top, down to foot.
    inline float ArrowUp(float x, float y, float top, float foot, float half)
    {
        return std::max(y - foot, (std::fabs(x) * (foot - top) - (y - top) * half) / std::hypot(foot - top, half));
    }

    // ---- The games' materials (0 - 255: how light) ----
    // Glass: a dark rim, light coming through at the foot, a white shine at the top.
    // dim: for a coloured sign, all of it stays in the palette's grey half (Ramp).
    inline void Orb(Ink& p, float x, float y, float r, bool dim)
    {
        const float d = std::hypot(x, y), in = r * 0.88f;
        Grey(p, 6, In(d - r, 0.5f));
        const float k = std::clamp(d / in, 0.0f, 1.0f);
        float v = dim ? Mix(66, 22, k * k) : Mix(150, 74, k * k);
        v += (dim ? 34 : 70) * Step(0.25f, 0.95f, y / in) * Step(1.0f, 0.62f, k);
        Grey(p, v, In(d - in, 0.6f));
        const float s = std::hypot(x / (in * 0.66f), (y + in * 0.55f) / (in * 0.36f));
        Grey(p, dim ? 108 : 250, (1 - Step(0.35f, 1.05f, s)) * (dim ? 0.75f : 0.92f));
    }
    // Steel; d: how far outside its shape, up: 0 its top, 1 its foot. key: darker, as a key.
    inline void Plate(Ink& p, float d, float up, bool key)
    {
        Grey(p, 8, In(d, 0.5f));
        const float v = key ? Mix(104, 50, Step(0, 1, up)) : Mix(178, 84, Step(0, 1, up));
        Grey(p, v, In(d + 1.3f, 0.5f));
        Grey(p, key ? 176 : 222, In(d + 1.3f, 0.5f) * Step(-3.1f, -1.9f, d) * Step(0.75f, 0.1f, up) * 0.85f);   // its lit upper edge
    }
    // The top of a stick, seen from a little above.
    inline void Stick(Ink& p, float x, float y, float rx, float ry)
    {
        const float d = std::hypot(x / rx, y / ry), up = std::clamp(y / ry * 0.5f + 0.5f, 0.0f, 1.0f);
        Grey(p, 8, In((d - 1) * ry, 0.5f));
        Grey(p, Mix(150, 60, up), In((d - 1) * ry + 1.1f, 0.5f));
        const float e = std::hypot(x / (rx * 0.80f), (y + ry * 0.06f) / (ry * 0.76f));
        Grey(p, Mix(48, 104, up), In((e - 1) * ry, 0.7f));
    }
    // A plain controller, in the place of the console's logo.
    inline float PadShape(float x, float y, float s)
    {
        const float ax = std::fabs(x);
        const float grip = prompt_art::SegDist(ax, y, { 7.2f * s, -1.0f * s, 9.4f * s, 5.0f * s }) - 3.2f * s;
        return std::min(RoundBox(x, y + 1.6f * s, 9.4f * s, 4.4f * s, 4.0f * s), grip);
    }
    inline void Controller(Ink& p, float x, float y, float s)
    {
        const float d = PadShape(x, y, s);
        Grey(p, 10, In(d - 1.2f, 0.6f)), Grey(p, 226, In(d));
        const float cx = x + 5.0f * s, cy = y + 2.2f * s;
        Grey(p, 30, In(std::min(RoundBox(cx, cy, 2.5f * s, 0.8f * s, 0.1f), RoundBox(cx, cy, 0.8f * s, 2.5f * s, 0.1f))));
        for (int i = 0; i < 4; i++)
            Grey(p, 30, In(std::hypot(x - 5.0f * s - (i == 0 ? -1.9f : i == 1 ? 1.9f : 0) * s, cy - (i == 2 ? -1.9f : i == 3 ? 1.9f : 0) * s) - 0.95f * s));
    }

    // What the pad's button is on the keyboard or mouse; false: nothing.
    using Keys = std::function<bool(const char* pad, Label& label)>;

    // One button in its cell, colour and lightness as described at the top.
    inline Canvas Draw(const Button& b, Style style, int scale, const Keys& keys)
    {
        const std::string pad = b.pad;
        const float s = float(scale), cx = b.w / 2.0f, cy = b.h / 2.0f - 0.5f;
        const bool ps = style == Style::PlayStation, key = style == Style::Keyboard, right = pad[0] == 'R';
        auto paint = [&](auto&& f) {
            Canvas c = Paint(b.w * scale, b.h * scale, s, [&](float x, float y) { Ink p; f(p, x - cx, y - cy); return p; });
            for (size_t i = 0; i + 3 < c.px.size(); i += 4)
            {
                const uint8_t light = c.px[i], there = c.px[i + 3];
                c.px[i] = c.px[i + 1] = c.px[i + 2] = there, c.px[i + 3] = light;
            }
            return c;
        };
        const float tall = b.h > 32 ? 14.5f : 13.0f;

        if (pad.rfind("DPAD_", 0) == 0)
        {
            const std::string ways = pad.substr(5);
            return paint([&](Ink& p, float x, float y) {
                const float arm = key ? 11.0f : 13.0f, half = 4.4f;
                if (key)
                    Plate(p, RoundBox(x, y, 14.5f, 14.5f, 3.6f), y / 29 + 0.5f, true);
                else
                {
                    Orb(p, x, y, 15.0f, true);
                    const float d = std::min(RoundBox(x, y, half, arm, 1.2f), RoundBox(x, y, arm, half, 1.2f));
                    Grey(p, 8, In(d - 0.9f, 0.6f) * 0.9f), Grey(p, Mix(96, 58, std::clamp(y / arm * 0.5f + 0.5f, 0.0f, 1.0f)), In(d));
                }
                for (char o : { 'U', 'D', 'L', 'R' })
                {
                    if (ways.find(o) == std::string::npos)
                        continue;
                    const float ax = o == 'U' ? x : o == 'D' ? -x : y, ay = o == 'U' ? y : o == 'D' ? -y : o == 'L' ? x : -x;
                    const float a = ArrowUp(ax, ay, -arm + 0.4f, -arm + 6.2f, 4.6f);
                    Grey(p, 6, In(a - 1.0f, 0.6f) * 0.9f), Grey(p, 255, In(a));
                }
            });
        }
        if (pad == "GUIDE")
            return paint([&](Ink& p, float x, float y) { Controller(p, x, y, 1.12f); });
        if (pad[0] == 'P')   // the four quarters round the logo, the controller's own one lit
        {
            const int n = pad[1] - '1';
            const Mark m = Words(pad.substr(1), 14, 13);
            return paint([&](Ink& p, float x, float y) {
                Orb(p, x, y, 13.5f, true);
                Letters(p, m, x, y, 255, 1.2f);
                const float d = std::hypot(x, y), gap = std::min(std::fabs(x), std::fabs(y));
                const bool mine = (x > 0) == (n & 1) && (y > 0) == (n >= 2);
                const float q = std::max(std::fabs(d - 18.6f) - 2.4f, 2.2f - gap);
                Grey(p, 6, In(q - 1.0f, 0.6f) * 0.9f), Grey(p, mine ? 255 : 54, In(q));
            });
        }
        if (key)
        {
            Label l;
            if (keys(pad == "L" ? "MOVE" : pad == "R" ? "LOOK" : b.pad, l))
            {
                if (l.kind == Label::Kind::Mouse)
                    return paint([&](Ink& p, float x, float y) {
                        const float hy = tall, hx = hy * 0.70f, split = -hy * 0.14f, line = 0.55f;
                        const float d = RoundBox(x, y, hx, hy, hx * 0.92f), in = In(d + 1.6f);
                        Plate(p, d, y / hy * 0.5f + 0.5f, false);
                        if (l.mouseButton == 0 || l.mouseButton == 1)
                            Grey(p, 255, in * In(y - split) * In(l.mouseButton == 0 ? x : -x));
                        Grey(p, 14, in * std::max(In(std::fabs(y - split) - line), In(std::fabs(x) - line) * In(y - split)));
                        const float wheel = RoundBox(x, y + hy * 0.52f, hy * 0.13f, hy * 0.24f, hy * 0.13f);
                        Grey(p, 14, In(wheel - 0.9f)), Grey(p, l.mouseButton == 2 ? 255 : 120, In(wheel));
                    });
                const bool one = l.text.size() == 1, arrow = one && std::strchr("<>^v", l.text[0]);
                const float hy = tall, hx = one ? hy * 1.06f : std::min(cx - 6.0f, hy * (l.text.size() > 3 ? 1.8f : 1.55f));
                const Mark m = Words(l.text, 2 * hx - 6.5f, arrow ? hy * 0.95f : one ? hy * 1.18f : hy * 0.98f);
                return paint([&](Ink& p, float x, float y) {
                    Plate(p, RoundBox(x, y, hx, hy, 3.6f), y / hy * 0.5f + 0.5f, true);
                    Letters(p, m, x, y - 0.4f, 255, 1.2f);
                });
            }
        }
        if (pad.size() == 1 && std::strchr("ABXY", pad[0]))
        {
            const Mark m = ps ? Sign(pad[0], 7.6f) : Words(pad, 19, 14.5f);
            return paint([&](Ink& p, float x, float y) {
                Orb(p, x, y, 15.0f, ps);
                if (ps)
                {
                    const float d = m.Dist(x, y);
                    Grey(p, 4, In(d - 1.2f, 0.7f) * 0.9f), Grey(p, Mix(248, 178, std::clamp(y / 16 + 0.5f, 0.0f, 1.0f)), In(d));
                }
                else
                    Letters(p, m, x, y, 4);
            });
        }
        if (pad == "L" || pad == "R")
        {
            const Mark m = Words(ps ? pad : pad + "S", 25, ps ? 15.0f : 13.5f);
            return paint([&](Ink& p, float x, float y) {
                Stick(p, x, y, 17.4f, 14.4f);
                Letters(p, m, x, y - 1, 255, 1.5f);
            });
        }
        if (pad == "LTHUMB" || pad == "RTHUMB")
        {
            const Mark m = Words(pad.substr(0, 1) + (ps ? "3" : ""), 22, 13.0f);
            return paint([&](Ink& p, float x, float y) {
                Stick(p, x, y - 7, 22.5f, 14.0f);
                Letters(p, m, x, y - 11.5f, 255, 1.5f);
                const float d = std::min(ArrowUp(x, -y, 3.5f, 13.0f, 10.5f), RoundBox(x, y + 16.5f, 3.6f, 5.0f, 0.4f));
                Grey(p, 8, In(d - 1.3f, 0.6f) * 0.95f), Grey(p, 255, In(d));
            });
        }
        if (pad == "START" || pad == "BACK")
        {
            const bool start = pad == "START";
            const Mark word = Words(ps ? (start ? "OPTIONS" : "SHARE") : pad, 56, ps ? 10.5f : 12.0f);
            return paint([&](Ink& p, float x, float y) {
                Letters(p, word, x, y + 15.0f, 255, 1.3f);
                const float py = y - 7.5f;
                Plate(p, RoundBox(x, py, 18.5f, 12.5f, 12.0f), py / 25 + 0.5f, false);
                const float sign = !ps ? ArrowUp(py, start ? -x : x, -8.5f, 6.0f, 7.4f)
                                 : start ? std::min({ RoundBox(x, py + 5, 7.0f, 1.1f, 0.5f), RoundBox(x, py, 7.0f, 1.1f, 0.5f), RoundBox(x, py - 5, 7.0f, 1.1f, 0.5f) })
                                         : std::min(ArrowUp(x, py, -8, -1, 5.6f), RoundBox(x, py - 3, 1.2f, 4.6f, 0.5f));
                Grey(p, 14, In(sign - 1.1f, 0.6f)), Grey(p, 255, In(sign));
            });
        }
        // Shoulder buttons and triggers
        const bool trigger = pad[1] == 'T';
        const std::string name = ps ? pad.substr(0, 1) + (trigger ? "2" : "1") : pad;
        const float hx = trigger ? 14.5f : 20.0f, hy = trigger ? 17.5f : 12.0f;
        const Mark m = Words(name, 27, trigger ? 15.0f : 13.5f);
        return paint([&](Ink& p, float x, float y) {
            const float q = right ? -x : x, up = y / hy * 0.5f + 0.5f;   // q: as the left one
            float d;
            if (trigger)   // wider at its foot, which sweeps outwards
            {
                const float t = std::clamp(up, 0.0f, 1.0f), lean = 5.0f * t * t;
                d = RoundBox(q + lean - 1.5f, y, hx - 2.5f, hy, 4.2f);
            }
            else
            {
                d = RoundBox(x, y, hx, hy, 3.4f);
                const float ex = 15.0f, line = 5.0f, ey = line + hy;   // its outer end falls away in a long curve
                if (q < -hx + ex && y < line)
                    d = std::max(d, (std::hypot((q + hx - ex) / ex, (y - line) / ey) - 1) * ex);
            }
            Plate(p, d, up, false);
            Letters(p, m, x + (trigger ? 0.0f : right ? -1.0f : 1.0f), y, 255, 1.5f);
        });
    }

    // A whole picture for the style in use. game: the game's own.
    inline Canvas DrawSheet(Sheet sheet, Style style, int scale, const std::vector<Rgba>& game, int w, int h, const Keys& keys)
    {
        Canvas out = Enlarge(game, w, h, scale);
        const Button* list = sheet == Sheet::Pad ? kPad : kMore;
        const size_t count = sheet == Sheet::None ? 0 : sheet == Sheet::Pad ? std::size(kPad) : std::size(kMore);
        for (size_t i = 0; i < count; i++)
        {
            const Button& b = list[i];
            const Canvas c = Draw(b, style, scale, keys);
            for (int y = 0; y < c.h; y++)
                std::memcpy(&out.px[(size_t(b.y * scale + y) * out.w + b.x * scale) * 4], &c.px[size_t(y) * c.w * 4], size_t(c.w) * 4);
        }
        return out;
    }

    // ---- The palettes ----
    struct Colour { float r, g, b; };
    // t: 0 dark - 1 light. The PlayStation signs: grey glass below, the sign's colour above.
    inline Colour Ramp(char pad, Style style, float t)
    {
        const int i = pad == 'A' ? 0 : pad == 'B' ? 1 : pad == 'X' ? 2 : 3;
        if (style == Style::Keyboard)   // as the plates, which the games draw a third brighter
        {
            const float v = std::min(255.0f, t * 1.32f * 255);
            return { v, v, v };
        }
        if (style == Style::PlayStation)
        {
            static const Colour k[4] = { { 104, 160, 255 }, { 255, 72, 72 }, { 246, 128, 206 }, { 62, 222, 160 } };
            const Colour c = k[i];
            const float grey = t * 1.32f * 255, on = Step(0.46f, 0.56f, t), light = Mix(0.72f, 1.0f, Step(0.55f, 0.92f, t)), white = 0.30f * Step(0.85f, 1.0f, t);
            auto one = [&](float v) { return Mix(grey, Mix(v * light, 255, white), on); };
            return { one(c.r), one(c.g), one(c.b) };
        }
        static const Colour k[4] = { { 100, 226, 0 }, { 236, 0, 0 }, { 0, 100, 255 }, { 255, 150, 0 } };   // as the games' own
        const Colour c = k[i];
        const float dark = std::min(1.0f, t / 0.62f), white = Step(0.70f, 1.0f, t) * 0.92f;
        return { Mix(c.r * dark, 255, white), Mix(c.g * dark, 255, white), Mix(c.b * dark, 255, white) };
    }
    inline Canvas Palette(char pad, Style style, int w, int h)
    {
        Canvas c{ w, h, std::vector<uint8_t>(size_t(w) * h * 4, 255) };
        for (int x = 0; x < w; x++)
        {
            const Colour v = Ramp(pad, style, float(x) / (w - 1));
            for (int y = 0; y < h; y++)
            {
                uint8_t* o = &c.px[(size_t(y) * w + x) * 4];
                o[0] = uint8_t(v.r + 0.5f), o[1] = uint8_t(v.g + 0.5f), o[2] = uint8_t(v.b + 0.5f);
            }
        }
        return c;
    }

    // A button for the F1 menu, h pixels high: "X" (cross), "O" (circle), "A", "B", or a key with
    // its name ("L1", "LB", "F1").
    inline Canvas ForMenu(const char* name, int h)
    {
        const float s = h / 32.0f;
        if (!name[1])
        {
            const bool ps = *name == 'X' || *name == 'O';
            const char pad = *name == 'X' ? 'A' : *name == 'O' ? 'B' : *name;
            const Mark m = ps ? Sign(pad, 7.6f) : Words(name, 19, 14.5f);
            Canvas c = Paint(h, h, s, [&](float x, float y) {
                Ink p;
                x -= 16, y -= 16;
                Orb(p, x, y, 15.0f, ps);
                if (ps)
                    Grey(p, 4, In(m.Dist(x, y) - 1.2f, 0.7f) * 0.9f), Grey(p, Mix(248, 178, std::clamp(y / 16 + 0.5f, 0.0f, 1.0f)), In(m.Dist(x, y)));
                else
                    Letters(p, m, x, y, 4);
                return p;
            });
            for (size_t i = 0; i + 3 < c.px.size(); i += 4)
            {
                const Colour v = Ramp(pad, ps ? Style::PlayStation : Style::Xbox, c.px[i] / 255.0f);
                c.px[i] = uint8_t(v.r), c.px[i + 1] = uint8_t(v.g), c.px[i + 2] = uint8_t(v.b);
            }
            return c;
        }
        const Mark m = Words(name, 38, 13.5f);
        return Paint(h * 3 / 2, h, s, [&](float x, float y) {
            Ink p;
            x -= 24, y -= 16;
            Plate(p, RoundBox(x, y, 22.5f, 13.0f, 3.6f), y / 26 + 0.5f, true);
            Letters(p, m, x, y - 0.4f, 255, 1.2f);
            return p;
        });
    }
}

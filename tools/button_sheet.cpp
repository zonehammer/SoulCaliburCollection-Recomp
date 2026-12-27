// The button pictures without the games (scc_prompt_icons.h): three rows, Xbox, PlayStation and keyboard,
// each as the games show it, on a grey background.
//   clang++ -std=c++20 -O2 -I runtime/src tools/button_sheet.cpp -o button_sheet
//   button_sheet out.tga
#include "scc_prompt_icons.h"
#include <cstdio>

int main(int argc, char** argv)
{
    using namespace scc::icons;
    if (argc < 2)
        return 1;
    constexpr int kScale = 4, kCols = 9;
    const int cw = 64 * kScale, ch = 48 * kScale, W = cw * kCols, H = ch * 9;
    std::vector<uint8_t> px(size_t(W) * H * 3, 96);
    auto keys = [](const char* pad, Label& l) {
        static const char* k[][2] = { { "A", "ENT" }, { "B", "BKSP" }, { "X", "U" }, { "Y", "I" }, { "LB", "Y" }, { "RB", "O" }, { "LT", "H" }, { "RT", "L" },
                                      { "START", "ESC" }, { "BACK", "TAB" }, { "MOVE", "WASD" }, { "LTHUMB", "V" }, { "RTHUMB", "B" } };
        for (auto& e : k)
            if (!std::strcmp(e[0], pad))
            {
                l.kind = Label::Kind::Text, l.text = e[1];
                return true;
            }
        return false;
    };
    int row = 0;
    for (Style style : { Style::Xbox, Style::PlayStation, Style::Keyboard })
    {
        int n = 0;
        auto put = [&](const Button& b) {
            const Canvas c = Draw(b, style, kScale, keys);
            const bool face = std::strlen(b.pad) == 1 && std::strchr("ABXY", b.pad[0]);
            for (int y = 0; y < c.h; y++)
                for (int x = 0; x < c.w; x++)
                {
                    const uint8_t* s = &c.px[(size_t(y) * c.w + x) * 4];
                    const float a = s[0] / 255.0f, v = std::min(255.0f, s[3] * 1.32f);
                    const Colour t = face ? Ramp(b.pad[0], style, s[3] / 255.0f) : Colour{ v, v, v };
                    uint8_t* d = &px[(size_t((row * 3 + n / kCols) * ch + y) * W + (n % kCols) * cw + x) * 3];
                    d[0] = uint8_t(Mix(d[0], t.b, a)), d[1] = uint8_t(Mix(d[1], t.g, a)), d[2] = uint8_t(Mix(d[2], t.r, a));
                }
            n++;
        };
        for (auto& b : kPad)
            put(b);
        for (auto& b : kMore)
            put(b);
        row++;
    }
    FILE* f = std::fopen(argv[1], "wb");
    if (!f)
        return 1;
    const uint8_t head[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, uint8_t(W), uint8_t(W >> 8), uint8_t(H), uint8_t(H >> 8), 24, 0x20 };
    std::fwrite(head, 1, 18, f), std::fwrite(px.data(), 1, px.size(), f), std::fclose(f);
    return 0;
}

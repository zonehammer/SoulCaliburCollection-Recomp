// The lettering of the launcher (menu_ui.h) and the F1 menu (xenia_bridge.cpp): serif capitals for names
// and headings, as the games' own menu titles have, and narrow plain letters for the rest. They are drawn
// here with Palatino Linotype and Bahnschrift, which every Windows 10 and 11 has, so no font is shipped.
// Where they are missing (Wine), Times New Roman and Arial, narrowed.
#pragma once

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

namespace scc::gameart
{
    struct Sheet
    {
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };
    // By character, to 0xFF. x, y, w, h: in the letters' picture; left, top: from the pen, which stands on the
    // line; step: to the next letter.
    struct Glyph { int x = 0, y = 0, w = 0, h = 0, left = 0, top = 0; float step = 0; bool there = false; };
    struct Face
    {
        float em = 0;   // the size it was drawn at; capitals are 0.72 of it
        std::array<Glyph, 256> glyph{};
    };
    struct Art
    {
        Sheet letters;             // white, the shape in alpha
        std::vector<Face> faces, serif;   // smallest first
        // The face to draw letters `px` high with: the nearest that isn't much smaller.
        const Face* For(float px, bool serifs = false) const
        {
            const auto& from = serifs ? serif : faces;
            for (const Face& f : from)
                if (f.em >= px * 0.85f)
                    return &f;
            return from.empty() ? nullptr : &from.back();
        }
    };

#ifdef _WIN32
    // The letters of one size, drawn four times as large and evened out, put into the sheet from y on.
    inline bool DrawFace(Face& face, Sheet& sheet, int& y, int em, bool serif)
    {
        constexpr int kFine = 4;
        const int side = em * kFine * 2;
        HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = side;
        bi.bmiHeader.biHeight = -side;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !bmp || !bits)
            return false;
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        // Bold is lighter once it is evened out, as the game's.
        auto font = [&](const wchar_t* name, int weight, int wide) {
            return CreateFontW(-em * kFine, wide, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0, ANTIALIASED_QUALITY, DEFAULT_PITCH, name);
        };
        HFONT f = serif ? font(L"Palatino Linotype", FW_BOLD, 0) : font(L"Bahnschrift SemiBold Condensed", FW_SEMIBOLD, 0);
        HGDIOBJ oldFont = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, got);
        if (serif && std::wcsncmp(got, L"Palatino", 8) != 0)
        {
            SelectObject(dc, oldFont);
            DeleteObject(f);
            f = font(L"Times New Roman", FW_BOLD, 0);
            SelectObject(dc, f);
        }
        else if (!serif && std::wcsncmp(got, L"Bahnschrift", 11) != 0)
        {
            SelectObject(dc, oldFont);
            DeleteObject(f);
            f = font(L"Arial", FW_BOLD, 0);
            SelectObject(dc, f);
            TEXTMETRICW tm{};
            GetTextMetricsW(dc, &tm);
            SelectObject(dc, oldFont);
            DeleteObject(f);
            f = font(L"Arial", FW_BOLD, int(tm.tmAveCharWidth * 0.74f));
            SelectObject(dc, f);
        }
        SetTextAlign(dc, TA_LEFT | TA_BASELINE);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        face.em = float(em);
        const int penX = side / 4, penY = side * 5 / 8, count = side / kFine;
        std::vector<uint8_t> shape(size_t(count) * size_t(count));
        int x = 1, rowHigh = 0;
        for (int c = 32; c < 256; c++)
        {
            if (c >= 127 && c < 161)
                continue;
            const wchar_t ch = wchar_t(c);
            SIZE step{};
            GetTextExtentPoint32W(dc, &ch, 1, &step);
            std::fill_n(static_cast<uint32_t*>(bits), size_t(side) * size_t(side), 0u);
            TextOutW(dc, penX, penY, &ch, 1);
            GdiFlush();
            int x0 = count, y0 = count, x1 = -1, y1 = -1;
            for (int sy = 0; sy < count; sy++)
                for (int sx = 0; sx < count; sx++)
                {
                    int sum = 0;
                    for (int j = 0; j < kFine; j++)
                        for (int i = 0; i < kFine; i++)
                            sum += static_cast<const uint8_t*>(bits)[((size_t(sy) * kFine + size_t(j)) * size_t(side) + size_t(sx) * kFine + size_t(i)) * 4 + 1];
                    const uint8_t a = uint8_t(sum / (kFine * kFine));
                    shape[size_t(sy) * size_t(count) + size_t(sx)] = a;
                    if (a)
                        x0 = std::min(x0, sx), x1 = std::max(x1, sx), y0 = std::min(y0, sy), y1 = std::max(y1, sy);
                }
            Glyph& to = face.glyph[size_t(c)];
            to.step = float(step.cx) / kFine;
            to.there = true;
            if (x1 < 0)
                continue;
            to.w = x1 - x0 + 1, to.h = y1 - y0 + 1;
            if (x + to.w + 1 > sheet.w)
                x = 1, y += rowHigh + 1, rowHigh = 0;
            if (y + to.h + 1 > sheet.h)
                return false;
            to.x = x, to.y = y, to.left = x0 - penX / kFine, to.top = y0 - penY / kFine;
            for (int gy = 0; gy < to.h; gy++)
                for (int gx = 0; gx < to.w; gx++)
                {
                    const uint8_t a = shape[size_t(y0 + gy) * size_t(count) + size_t(x0 + gx)];
                    sheet.rgba[(size_t(y + gy) * size_t(sheet.w) + size_t(x + gx)) * 4 + 3] = a;
                }
            x += to.w + 1;
            rowHigh = std::max(rowHigh, to.h);
        }
        y += rowHigh + 1;
        SelectObject(dc, oldFont);
        DeleteObject(f);
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        return true;
    }
#endif

    inline const Art& Get()
    {
        static const Art art = [] {
            Art a;
#ifdef _WIN32
            a.letters.w = 1024, a.letters.h = 3072;
            a.letters.rgba.assign(size_t(a.letters.w) * size_t(a.letters.h) * 4, 255);
            for (size_t i = 3; i < a.letters.rgba.size(); i += 4)
                a.letters.rgba[i] = 0;
            int y = 1;
            for (const bool serif : { false, true })
                for (const int em : { 16, 22, 30, 42, 60 })
                {
                    Face f;
                    if (DrawFace(f, a.letters, y, em, serif))
                        (serif ? a.serif : a.faces).push_back(f);
                }
#endif
            return a;
        }();
        return art;
    }
    // The text with the few signs the font lacks put another way.
    inline std::wstring Plain(const std::wstring& text)
    {
        std::wstring out;
        for (wchar_t c : text)
            if (c == 0x2026)
                out += L"...";
            else
                out += c == 0x2013 || c == 0x2014 ? L'-' : c == 0x2018 || c == 0x2019 ? L'\'' : c == 0xD7 ? L'x' : c == 0xA0 ? L' ' : c;
        return out;
    }

    // Draws part of a sheet at dx0, dy0 - dx1, dy1 of a picture w x h, evened out.
    // put(x, y, a), a: 0 - 1.
    template <class Put>
    void Stretch(const Sheet& s, float sx0, float sy0, float sx1, float sy1, float dx0, float dy0, float dx1, float dy1, int w, int h, Put put)
    {
        if (!s.w || dx1 <= dx0 || dy1 <= dy0)
            return;
        const float kx = (sx1 - sx0) / (dx1 - dx0), ky = (sy1 - sy0) / (dy1 - dy0);
        const int nx = std::clamp(int(std::ceil(std::fabs(kx))), 1, 4), ny = std::clamp(int(std::ceil(std::fabs(ky))), 1, 4);
        const int left = std::max(0, int(sx0)), right = std::min(s.w, int(std::ceil(sx1))) - 1, top = std::max(0, int(sy0)), bottom = std::min(s.h, int(std::ceil(sy1))) - 1;
        for (int y = std::max(0, int(std::floor(dy0))); y < std::min(h, int(std::ceil(dy1))); y++)
            for (int x = std::max(0, int(std::floor(dx0))); x < std::min(w, int(std::ceil(dx1))); x++)
            {
                float sum = 0;
                for (int j = 0; j < ny; j++)
                    for (int i = 0; i < nx; i++)
                    {
                        const float px = float(x) + (float(i) + 0.5f) / float(nx), py = float(y) + (float(j) + 0.5f) / float(ny);
                        if (px < dx0 || px >= dx1 || py < dy0 || py >= dy1)
                            continue;
                        const float u = sx0 + (px - dx0) * kx - 0.5f, v = sy0 + (py - dy0) * ky - 0.5f, fu = std::floor(u), fv = std::floor(v);
                        for (int c = 0; c < 4; c++)
                        {
                            const int tx = std::clamp(int(fu) + (c & 1), left, right), ty = std::clamp(int(fv) + (c >> 1), top, bottom);
                            sum += (c & 1 ? u - fu : 1 - u + fu) * (c >> 1 ? v - fv : 1 - v + fv) * float(s.rgba[(size_t(ty) * size_t(s.w) + size_t(tx)) * 4 + 3]);
                        }
                    }
                if (sum > 0)
                    put(x, y, sum / (255.0f * float(nx * ny)));
            }
    }
}

// Draws the mod's menu with GDI, the way Ignis draws its training menu (same sizes, colours and font).
#pragma once
#include <Windows.h>

#include "menu.h"

namespace menu
{
    constexpr COLORREF kBack = RGB(5, 9, 17), kCard = RGB(10, 19, 34), kCardEdge = RGB(42, 59, 88), kRowBack = RGB(16, 27, 46),
                       kEdge = RGB(168, 85, 247), kAccent = RGB(192, 132, 252), kMuted = RGB(163, 177, 192), kText = RGB(230, 236, 241),
                       kWhite = RGB(255, 255, 255), kKeyBox = RGB(44, 52, 64), kFocusA = RGB(126, 58, 196), kFocusB = RGB(74, 34, 122),
                       kGlow = RGB(38, 22, 62), kPadA = RGB(70, 190, 90), kTickOn = RGB(70, 210, 120), kPadB = RGB(220, 80, 70);

    class Painter
    {
    public:
        // preview: a picture of the fight, pw x ph, or nullptr.
        void paint(HDC target, int w, int h, const View& v, HBITMAP preview, int pw, int ph)
        {
            fonts(unit(w, h));
            dc = target;
            SetBkMode(dc, TRANSPARENT);
            const int wide = (std::min)(w, u * 64), x0 = (w - wide) / 2;
            fill(0, 0, w, h, kBack);
            const int cardL = x0 + u * 2, cardR = x0 + wide - u * 2, cardT = u * 9 / 2, cardB = h - u * 21 / 4;
            const int line = (std::max)(1, u / 15);
            tabsAndCard(v, cardL, cardT, cardR, cardB, line);
            rows(v, cardL + u, cardT + u * 9 / 10, x0 + u * 39, cardB, line);
            previewAndKeys(v, w, h, x0 + u * 61, line, preview, pw, ph);

            // Under the card: what the row does, then the keys.
            const int help = cardB + u * 3 / 2, hints = h - u * 7 / 4;
            textMid(body, cardL, help, v.help, kText);
            int x = cardL;
            const auto hint = [&](const wchar_t* pad, COLORREF badge, const wchar_t* board, const wchar_t* what)
            {
                if (!v.keyboard && badge)
                {
                    disc(x + u * 5 / 8, hints, u * 9 / 16, badge);
                    const SIZE s = size(small_, pad);
                    text(small_, x + u * 5 / 8 - s.cx / 2, hints - s.cy / 2, pad, kCard);
                    x += u * 5 / 4;
                }
                else x += chip(x, hints, v.keyboard ? board : pad, true);
                x += u / 3;
                x += textMid(body, x, hints, what, kText) + u * 5 / 4;
            };
            if (v.waiting) // for a button: nothing else works
            {
                hint(L"Esc", 0, L"Esc", L"Cancel");
                return;
            }
            const bool boxes = !v.rows[v.cursor].ticks.empty(), cells = !v.rows[v.cursor].cells.empty();
            if (boxes || cells) hint(L"\x2190 \x2192", 0, L"\x2190 \x2192", L"Choose");
            hint(L"A", kPadA, L"Enter", boxes ? L"Tick" : cells ? L"Set the button" : L"Change");
            hint(L"B", kPadB, L"Esc", L"Close");
            hint(L"View", 0, L"R", L"Defaults");
            hint(L"L2", 0, L"V", L"Hold: live view");
        }

    protected:
        HDC dc = nullptr;
        int u = 0;
        HFONT small_ = nullptr, body = nullptr, title = nullptr, tab = nullptr, key = nullptr, strong = nullptr;

        static HFONT font(int px, int weight)
        {
            return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Bahnschrift");
        }
        void fonts(int unit)
        {
            if (unit == u) return;
            for (HFONT f : {small_, body, title, tab, key, strong})
                if (f) DeleteObject(f);
            u = unit;
            small_ = font(u * 3 / 4, FW_NORMAL);
            body = font(u, FW_NORMAL);
            title = font(u * 4 / 3, FW_BOLD);
            tab = font(u * 6 / 5, FW_NORMAL);
            key = font(u * 7 / 10, FW_BOLD);
            strong = font(u, FW_SEMIBOLD);
        }

        static COLORREF ref(meter::Rgb c) { return RGB(c.r, c.g, c.b); }
        void fill(int l, int t, int r, int b, COLORREF c)
        {
            HBRUSH brush = CreateSolidBrush(c);
            const RECT rc{l, t, r, b};
            FillRect(dc, &rc, brush);
            DeleteObject(brush);
        }
        void frame(int l, int t, int r, int b, int width, COLORREF c)
        {
            fill(l, t, r, t + width, c);
            fill(l, b - width, r, b, c);
            fill(l, t, l + width, b, c);
            fill(r - width, t, r, b, c);
        }
        template <class F> void shape(COLORREF c, F draw)
        {
            HBRUSH brush = CreateSolidBrush(c);
            const HGDIOBJ ob = SelectObject(dc, brush), op = SelectObject(dc, GetStockObject(NULL_PEN));
            draw();
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(brush);
        }
        void triangle(POINT a, POINT b, POINT c, COLORREF colour)
        {
            const POINT p[3] = {a, b, c};
            shape(colour, [&] { Polygon(dc, p, 3); });
        }
        void disc(int x, int y, int r, COLORREF c) { shape(c, [&] { Ellipse(dc, x - r, y - r, x + r + 1, y + r + 1); }); }
        void arrow(int x, int y, int half, bool left, COLORREF c)
        {
            const int d = left ? -half : half;
            triangle({x - d / 2, y - half}, {x + d / 2, y}, {x - d / 2, y + half}, c);
        }
        void gradient(int l, int t, int r, int b, COLORREF from, COLORREF to)
        {
            const auto vertex = [](int x, int y, COLORREF c)
            {
                return TRIVERTEX{x, y, static_cast<COLOR16>(GetRValue(c) << 8), static_cast<COLOR16>(GetGValue(c) << 8),
                                 static_cast<COLOR16>(GetBValue(c) << 8), 0};
            };
            TRIVERTEX v[2] = {vertex(l, t, from), vertex(r, b, to)};
            GRADIENT_RECT g{0, 1};
            GradientFill(dc, v, 2, &g, 1, GRADIENT_FILL_RECT_H);
        }
        // A light edge, so the dark colours show too.
        void swatch(int x, int mid, int s, meter::Rgb c)
        {
            fill(x, mid - s / 2, x + s, mid - s / 2 + s, RGB(200, 208, 218));
            fill(x + 1, mid - s / 2 + 1, x + s - 1, mid - s / 2 + s - 1, ref(c));
        }

        SIZE size(HFONT f, const std::wstring& t)
        {
            const HGDIOBJ of = SelectObject(dc, f);
            SIZE s{};
            GetTextExtentPoint32W(dc, t.c_str(), static_cast<int>(t.size()), &s);
            SelectObject(dc, of);
            return s;
        }
        void text(HFONT f, int x, int y, const std::wstring& t, COLORREF c)
        {
            const HGDIOBJ of = SelectObject(dc, f);
            SetTextColor(dc, c);
            TextOutW(dc, x, y, t.c_str(), static_cast<int>(t.size()));
            SelectObject(dc, of);
        }
        int textMid(HFONT f, int x, int mid, const std::wstring& t, COLORREF c) // returns its width
        {
            const SIZE s = size(f, t);
            text(f, x, mid - s.cy / 2, t, c);
            return s.cx;
        }
        int chip(int x, int mid, const std::wstring& t, bool draw)
        {
            const int inner = keyText(0, mid, t, kText, false), h = u * 5 / 4, w = (std::max)(h, inner + u * 2 / 3);
            if (draw)
            {
                shape(kKeyBox, [&] { RoundRect(dc, x, mid - h / 2, x + w + 1, mid - h / 2 + h + 1, u / 3, u / 3); });
                keyText(x + (w - inner) / 2, mid, t, kText, true);
            }
            return w;
        }
        // A key's name. The font has no arrows, so they are drawn. Returns its width.
        int keyText(int x, int mid, const std::wstring& t, COLORREF c, bool draw)
        {
            const int start = x, half = (std::max)(3, u / 4);
            std::wstring run;
            const auto flush = [&]
            {
                if (run.empty()) return;
                const SIZE s = size(key, run);
                if (draw) text(key, x, mid - s.cy / 2, run, c);
                x += s.cx;
                run.clear();
            };
            for (const wchar_t ch : t)
            {
                if (ch < 0x2190 || ch > 0x2193) { run += ch; continue; }
                flush();
                const int cx = x + half, d = half * 3 / 4;
                if (draw && ch == 0x2190) triangle({cx + d, mid - half}, {cx + d, mid + half}, {cx - d, mid}, c);
                else if (draw && ch == 0x2192) triangle({cx - d, mid - half}, {cx - d, mid + half}, {cx + d, mid}, c);
                else if (draw && ch == 0x2191) triangle({cx - half, mid + d}, {cx + half, mid + d}, {cx, mid - d}, c);
                else if (draw) triangle({cx - half, mid - d}, {cx + half, mid - d}, {cx, mid + d}, c);
                x += half * 2;
            }
            flush();
            return x - start;
        }

        void tabsAndCard(const View& v, int l, int t, int r, int b, int line)
        {
            const int mid = u * 5 / 2;
            const std::wstring prev = v.keyboard ? L"Q" : L"L1", next = v.keyboard ? L"E" : L"R1";
            chip(l, mid, prev, true);
            chip(r - chip(0, 0, next, false), mid, next, true);
            frame(l - line * 3, t - line * 3, r + line * 3, b + line * 3, line * 3, kGlow);
            fill(l, t, r, b, kCard);
            frame(l, t, r, b, line, kEdge);
            const int left = l + u * 3, width = (r - l - u * 6) / v.tabs;
            for (int i = 0; i < v.tabs; ++i)
            {
                const bool on = i == v.tab;
                const int x = left + i * width + width / 2;
                const std::wstring name = tabName(i);
                textMid(on ? title : tab, x - size(on ? title : tab, name).cx / 2, mid, name, on ? kWhite : kMuted);
                if (on) triangle({x - u / 2, t}, {x + u / 2, t}, {x, t + u / 2}, kEdge);
            }
        }

        // Tick boxes side by side from x on, a frame round the one the cursor is on. Returns their width.
        int ticks(int x, int mid, const std::vector<Tick>& boxes, int focus, bool draw)
        {
            const int side = u * 5 / 6, inner = u / 3, gap = u * 2 / 5, h = side + u * 2 / 5, start = x;
            for (size_t i = 0; i < boxes.size(); ++i)
            {
                const Tick& b = boxes[i];
                const SIZE s = size(body, b.label);
                const int w = inner + side + inner + s.cx + inner, top = mid - side / 2, bx = x + inner;
                if (draw)
                {
                    const bool on = static_cast<int>(i) == focus;
                    fill(x, mid - h / 2, x + w, mid - h / 2 + h, kCard); // the same on the lit row
                    fill(bx, top, bx + side, top + side, b.on ? kTickOn : kMuted);
                    if (b.on) check(bx, top, side);
                    else fill(bx + 1, top + 1, bx + side - 1, top + side - 1, kRowBack);
                    text(body, bx + side + inner, mid - s.cy / 2, b.label, on ? kWhite : b.on ? kText : kMuted);
                    if (on) frame(x, mid - h / 2, x + w, mid - h / 2 + h, (std::max)(2, side / 11), kAccent);
                }
                x += w + gap;
            }
            return x - gap - start;
        }
        void check(int x, int y, int side)
        {
            const LOGBRUSH ink{BS_SOLID, RGB(6, 32, 18), 0};
            const HGDIOBJ old = SelectObject(dc, ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (std::max)(2, side / 7), &ink, 0, nullptr));
            const POINT p[3] = {{x + side * 24 / 100, y + side * 52 / 100}, {x + side * 43 / 100, y + side * 71 / 100}, {x + side * 77 / 100, y + side * 30 / 100}};
            Polyline(dc, p, 3);
            DeleteObject(SelectObject(dc, old));
        }

        void rows(const View& v, int left, int top, int right, int cardB, int line)
        {
            const int split = left + u * 19, headH = u * 3 / 2, count = static_cast<int>(v.rows.size());
            int heads = 0;
            for (const Row& r : v.rows) heads += r.header;
            // A little lower on a tab with many rows, so the last one stays off the card's edge.
            const int rowH = (std::min)(u * 7 / 4, (cardB - u * 3 / 5 - top - heads * headH) / (std::max)(1, count - heads));
            int y = top;
            for (int i = 0; i < count; ++i)
            {
                const Row& r = v.rows[i];
                if (r.header)
                {
                    const int w = textMid(small_, left + u, y + headH / 2, r.label, kAccent);
                    fill(left + u * 3 / 2 + w, y + headH / 2, r.cells.empty() ? right : split, y + headH / 2 + 1, kCardEdge);
                    for (size_t c = 0; c < r.cells.size(); ++c)
                    {
                        const int cw = (right - split) / 2, cx = split + static_cast<int>(c) * cw + cw / 2;
                        textMid(small_, cx - size(small_, r.cells[c]).cx / 2, y + headH / 2, r.cells[c], kMuted);
                    }
                    y += headH;
                    continue;
                }
                const bool cursor = i == v.cursor;
                const int mid = y + rowH / 2;
                if (cursor)
                {
                    gradient(left, y, (left + right) / 2, y + rowH, kFocusA, kFocusB);
                    gradient((left + right) / 2, y, right, y + rowH, kFocusB, kFocusA);
                    frame(left, y, right, y + rowH, line, kAccent);
                }
                int x = left + u;
                if (r.swatch)
                {
                    swatch(x, mid, u * 4 / 5, r.colour);
                    x += u * 5 / 4;
                }
                x += textMid(body, x, mid, r.label, cursor ? kWhite : kText) + u / 2;
                if (!r.hint.empty()) chip(x, mid, r.hint, true);
                y += rowH;
                if (!r.ticks.empty())
                {
                    ticks(right - u / 2 - ticks(0, 0, r.ticks, -1, false), mid, r.ticks, cursor ? v.column : -1, true);
                    continue;
                }
                if (!r.cells.empty())
                {
                    for (int c = 0; c < static_cast<int>(r.cells.size()); ++c)
                    {
                        const int cw = (right - split) / 2, l = split + c * cw + u / 5, wide = cw - u * 2 / 5, h = u * 5 / 4;
                        const bool on = cursor && c == v.column;
                        fill(l, mid - h / 2, l + wide, mid - h / 2 + h, on && v.waiting ? kFocusB : kCard); // the same on the lit row
                        frame(l, mid - h / 2, l + wide, mid - h / 2 + h, on ? (std::max)(2, u / 13) : 1, on ? kAccent : kCardEdge);
                        keyText(l + (wide - keyText(0, 0, r.cells[c], 0, false)) / 2, mid, r.cells[c], on ? kWhite : kText, true);
                    }
                    continue;
                }
                arrow(split + u, mid, u / 4, true, cursor ? kWhite : kMuted);
                arrow(right - u, mid, u / 4, false, cursor ? kWhite : kMuted);
                const SIZE vs = size(body, r.value);
                text(body, (split + right - vs.cx) / 2, mid - vs.cy / 2 - (r.permille >= 0 ? u / 6 : 0), r.value,
                     r.off ? kMuted : cursor ? kWhite : kAccent);
                if (r.permille >= 0)
                {
                    const int bl = split + u * 3, br = right - u * 3, bt = y - u / 3, bh = (std::max)(2, u / 10);
                    fill(bl, bt, br, bt + bh, kKeyBox);
                    fill(bl, bt, bl + (br - bl) * (std::min)(1000, r.permille) / 1000, bt + bh, cursor ? kWhite : kEdge);
                }
            }
        }

        void previewAndKeys(const View& v, int w, int h, int right, int line, HBITMAP preview, int pw, int ph)
        {
            const Pane p = previewPane(w, h);
            text(small_, p.l, p.t - u / 4 - size(small_, L"P").cy, L"Preview", kMuted);
            frame(p.l - line, p.t - line, p.r + line, p.b + line, line, kCardEdge);
            if (preview && pw > 0 && ph > 0)
            {
                const Crop c = previewCrop(v.tab);
                HDC from = CreateCompatibleDC(dc);
                const HGDIOBJ old = SelectObject(from, preview);
                const int sx = static_cast<int>(c.x0 * pw), sy = static_cast<int>(c.y0 * ph);
                SetStretchBltMode(dc, HALFTONE);
                SetBrushOrgEx(dc, 0, 0, nullptr);
                StretchBlt(dc, p.l, p.t, p.r - p.l, p.b - p.t, from, sx, sy, static_cast<int>(c.x1 * pw) - sx, static_cast<int>(c.y1 * ph) - sy, SRCCOPY);
                SelectObject(from, old);
                DeleteDC(from);
            }
            else
            {
                fill(p.l, p.t, p.r, p.b, kRowBack);
                const std::wstring none = v.keyboard ? L"Hold V to see the fight" : L"Hold L2 to see the fight";
                textMid(small_, (p.l + p.r - size(small_, none).cx) / 2, (p.t + p.b) / 2, none, kMuted);
            }
            // The colours' names, two a line.
            const int keyH = u * 6 / 5, top = p.b + u * 2 / 3, half = (right - p.l) / 2;
            for (size_t i = 0; i < v.keys.size(); ++i)
            {
                const int x = p.l + static_cast<int>(i % 2) * half, mid = top + static_cast<int>(i / 2) * keyH + keyH / 2;
                swatch(x, mid, u * 2 / 3, v.keys[i].colour);
                textMid(small_, x + u * 11 / 10, mid, v.keys[i].name, kText);
            }
        }
    };
}

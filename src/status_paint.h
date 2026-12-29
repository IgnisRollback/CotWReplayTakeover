#pragma once
// Draws the takeover's bar and its start box (status.h) with GDI, in the menu's style.
#include "menu_paint.h"
#include "status.h"

namespace menu
{
    constexpr COLORREF kFair = RGB(240, 190, 70);

    class StatusPainter : Painter
    {
    public:
        // Both: for a game picture of this height, at 0,0 of the target; around the card nothing is painted. Return the size.
        // draw = false only measures.
        SIZE bar(HDC target, int height, const status::Bar& b, bool draw)
        {
            begin(target, height);
            const int h = u * 2;
            const int w = barItems(b, h / 2, false);
            if (draw)
            {
                card(w, h);
                fill(1, u / 3, u / 6 + 1, h - u / 3, kEdge);
                barItems(b, h / 2, true);
            }
            return {w, h};
        }

        SIZE box(HDC target, int height, const status::Box& b, bool draw)
        {
            begin(target, height);
            const int w = u * 17, rowH = u * 21 / 10, gap = u / 3, rows = u * 29 / 10, line = rows + 3 * (rowH + gap) + u / 4, h = line + u * 23 / 10;
            if (!draw) return {w, h};
            card(w, h);
            const std::wstring name = L"TAKEOVER";
            textMid(title, (w - size(title, name).cx) / 2, u * 17 / 10, name, kText);
            const std::wstring value[3] = {b.player ? L"P2" : L"P1", b.loopFrames ? status::seconds(b.loopFrames) : L"Off", b.ko ? L"On" : L"Off"};
            const wchar_t* const label[3] = {L"Player", L"Loop", L"K.O."};
            for (int i = 0; i < 3; ++i)
            {
                const int t = rows + i * (rowH + gap), mid = t + rowH / 2;
                const bool on = i == b.row;
                fill(u, t, w - u, t + rowH, kCardEdge);
                fill(u + 1, t + 1, w - u - 1, t + rowH - 1, on ? RGB(44, 32, 82) : kRowBack);
                if (on) fill(u, t, u + (std::max)(3, u / 5), t + rowH, kEdge);
                textMid(strong, u * 9 / 5, mid, label[i], kText);
                const std::wstring v = L"\x2039 " + value[i] + L" \x203A";
                textMid(strong, w - u * 8 / 5 - size(strong, v).cx, mid, v, on ? kAccent : kText);
            }
            fill(u, line, w - u, line + (std::max)(2, u / 9), kEdge);
            const int mid = line + u * 23 / 20;
            int x = u;
            const auto hint = [&](const wchar_t* pad, COLORREF badge, const wchar_t* board, const wchar_t* what)
            {
                if (b.keyboard) x += chip(x, mid, board, true);
                else
                {
                    const int r = u * 11 / 20;
                    disc(x + r, mid, r, badge);
                    const SIZE s = size(key, pad);
                    text(key, x + r - s.cx / 2, mid - s.cy / 2, pad, kCard);
                    x += 2 * r;
                }
                x += u / 3;
                x += textMid(body, x, mid, what, kText) + u;
            };
            hint(L"A", kPadA, L"Enter", L"Start");
            hint(L"B", kPadB, L"Esc", L"Close");
            return {w, h};
        }

    private:
        void begin(HDC target, int height)
        {
            fonts((std::max)(12, height / 50));
            dc = target;
            SetBkMode(dc, TRANSPARENT);
        }
        void card(int w, int h)
        {
            shape(kCardEdge, [&] { RoundRect(dc, 0, 0, w + 1, h + 1, u, u); });
            shape(kCard, [&] { RoundRect(dc, 1, 1, w, h, u, u); });
        }

        // The bar's content from the left. Returns the bar's width.
        int barItems(const status::Bar& b, int mid, bool draw)
        {
            using Kind = status::Bar::Kind;
            int x = u * 2 / 3;
            const auto put = [&](HFONT f, const std::wstring& t, COLORREF c) { if (draw) textMid(f, x, mid, t, c); x += size(f, t).cx; };
            // As wide as its digits can get, so the bar doesn't tremble while they change.
            const auto digits = [&](HFONT f, const std::wstring& t, COLORREF c)
            {
                std::wstring wide = t;
                for (wchar_t& ch : wide) if (ch >= L'0' && ch <= L'9') ch = L'0';
                const int start = x;
                put(f, t, c);
                x = start + (std::max)(static_cast<int>(size(f, wide).cx), x - start);
            };
            const std::wstring player = b.player ? L"P2" : L"P1";
            switch (b.kind)
            {
            case Kind::None: break;
            case Kind::Ready: case Kind::Go: // the same width: the bar doesn't jump
            {
                put(strong, player, kAccent);
                x += u / 2;
                const int start = x, end = start + size(body, L"READY").cx + u / 2 + size(title, L"0.0").cx;
                if (b.kind == Kind::Ready)
                {
                    put(body, L"READY", kText);
                    x += u / 2;
                    put(title, status::decimal(b.tenths), kText);
                }
                else
                {
                    x += (end - start - size(title, L"GO!").cx) / 2;
                    put(title, L"GO!", kTickOn);
                }
                x = (std::max)(x, end);
                break;
            }
            case Kind::Loop:
            {
                put(strong, L"LOOP", kAccent);
                x += u / 2;
                put(body, status::seconds(b.loopFrames), kText);
                x += u * 2 / 3;
                const int pip = u * 2 / 3, n = status::dashes(b.loopFrames), lit = status::lit(b.loopFrames, b.tenths);
                for (int i = 0; i < n; ++i, x += pip + u / 6)
                    if (draw) shape(i < lit ? kEdge : kKeyBox, [&] { RoundRect(dc, x, mid - u / 6, x + pip + 1, mid - u / 6 + u / 3 + 1, u / 3, u / 3); });
                x += u / 5;
                digits(body, status::decimal(b.tenths), kText);
                break;
            }
            case Kind::Switched:
                put(strong, L"LOOP", kAccent);
                x += u / 2;
                put(body, b.on ? L"On" : L"Off", b.on ? kTickOn : kMuted);
                break;
            case Kind::Paused:
            {
                put(strong, player, kAccent);
                x += u / 2;
                const int stroke = u * 2 / 9, half = u * 3 / 8;
                if (draw)
                {
                    fill(x, mid - half, x + stroke, mid + half, kFair);
                    fill(x + stroke * 2, mid - half, x + stroke * 3, mid + half, kFair);
                }
                x += stroke * 3 + u / 2;
                digits(strong, status::position(b.at, b.newest), kText);
                x += u / 3;
                const auto hint = [&](const std::wstring& name, const wchar_t* what)
                {
                    x += u * 2 / 3;
                    x += chip(x, mid, name, draw) + u / 3;
                    put(body, what, kMuted);
                };
                using namespace binds;
                const Now& n = b.buttons;
                if (!b.keyboard && n.pad[kForward] == kStickRight && n.pad[kBackOne] == kStickLeft) hint(L"R \x2190 \x2192", L"Frame");
                else
                {
                    const int* const codes = b.keyboard ? n.key : n.pad;
                    if (codes[kBackOne] != kNone) hint(b.keyboard ? keyName(codes[kBackOne], character) : padName(codes[kBackOne]), L"Back");
                    if (codes[kForward] != kNone) hint(b.keyboard ? keyName(codes[kForward], character) : padName(codes[kForward]), L"Forward");
                }
                const int play = b.keyboard ? n.key[kPause] : n.pad[kPause];
                if (play != kNone) hint(b.keyboard ? keyName(play, character) : padName(play), L"Play");
                break;
            }
            }
            return x + u * 2 / 3;
        }

    public:
        wchar_t (*character)(int vk) = nullptr; // for keys whose name depends on the keyboard's language
    };
}

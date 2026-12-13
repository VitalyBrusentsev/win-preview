#include "line_gutter.h"

#include <commctrl.h>
#include <richedit.h>
#include <windowsx.h>
#include <algorithm>
#include <string>

namespace {
constexpr auto settings = LR"(Software\WinPreview)";
constexpr auto preference = L"LineNumbers";
constexpr int rail = 21;
}

bool LineGutter::create(HWND parent, HWND editor, UINT command) {
    editor_ = editor;
    command_ = command;
    DWORD value{}, size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, settings, preference, RRF_RT_REG_DWORD, nullptr, &value, &size);
    enabled_ = value != 0;
    strip_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_NOTIFY,
        0, 0, 0, 0, parent, nullptr, nullptr, nullptr);
    const auto self = reinterpret_cast<DWORD_PTR>(this);
    if (!strip_ || !SetWindowSubclass(strip_, proc, 1, self) ||
        !SetWindowSubclass(editor_, editor_proc, 1, self)) return false;
    tip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASS, nullptr, WS_POPUP | TTS_ALWAYSTIP,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, parent, nullptr, nullptr, nullptr);
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = strip_;
    tool.uFlags = TTF_SUBCLASS;
    SendMessageW(tip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    return true;
}

void LineGutter::tooltip() {
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = strip_;
    GetClientRect(strip_, &tool.rect);
    tool.rect.left = numbers_;
    tool.lpszText = const_cast<wchar_t*>(enabled_ ? L"Hide line numbers · Ctrl+Shift+L" :
                                                    L"Show line numbers · Ctrl+Shift+L");
    SendMessageW(tip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
}

int LineGutter::scale(int value) const {
    return MulDiv(value, GetDpiForWindow(editor_), 96);
}

void LineGutter::reset(std::wstring_view text) {
    opened_ = 0;
    anchor_ = drag_ = hover_ = -1;
    starts_.assign(1, 0);
    length_ = 0;
    // Rich Edit stores a paragraph break as one character, including CRLF.
    for (size_t i = 0; i < text.size(); ++i) {
        ++length_;
        if (text[i] != L'\r' && text[i] != L'\n') continue;
        if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        starts_.push_back(length_);
    }
}

void LineGutter::layout(int top, int width, int height, bool dark, COLORREF background) {
    dark_ = dark;
    background_ = background;
    const int digits = std::max(3, static_cast<int>(std::to_wstring(starts_.size()).size()));
    numbers_ = enabled_ ? scale(22 + digits * 8) : 0;
    const int left = numbers_ + scale(rail);
    MoveWindow(strip_, 0, top, left, height, TRUE);
    MoveWindow(editor_, left, top, std::max(0, width - left), height, TRUE);
    tooltip();
    InvalidateRect(strip_, nullptr, FALSE);
}

void LineGutter::show(bool visible) {
    ShowWindow(strip_, visible ? SW_SHOWNA : SW_HIDE);
}

void LineGutter::toggle() {
    enabled_ = !enabled_;
    const DWORD value = enabled_;
    RegSetKeyValueW(HKEY_CURRENT_USER, settings, preference, REG_DWORD, &value, sizeof(value));
    hover_ = -1;
    if (!IsWindowVisible(strip_)) return;
    // Reflow the editor once. Animate just the strip, including on large files.
    BOOL animate{};
    opened_ = 0;
    if (enabled_ && SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && animate) {
        opened_ = GetTickCount64();
        SetTimer(strip_, 1, 15, nullptr);
    }
    // Preserve the top character, even if reflow changes its visual row.
    const int first = static_cast<int>(SendMessageW(editor_, EM_GETFIRSTVISIBLELINE, 0, 0));
    const auto at = SendMessageW(editor_, EM_LINEINDEX, first, 0);
    const int before = position(static_cast<int>(at));
    RECT client{};
    GetClientRect(strip_, &client);
    HWND parent = GetParent(strip_);
    MapWindowPoints(strip_, parent, reinterpret_cast<POINT*>(&client), 2);
    RECT area{};
    GetClientRect(parent, &area);
    layout(client.top, area.right, client.bottom - client.top, dark_, background_);
    POINT scroll{};
    SendMessageW(editor_, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    scroll.y += position(static_cast<int>(at)) - before;
    SendMessageW(editor_, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
}

int LineGutter::position(int offset) const {
    POINTL pt{};
    SendMessageW(editor_, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&pt), offset);
    return pt.y;
}

int LineGutter::line_at(int y) const {
    POINTL pt{scale(7), y};
    const auto at = SendMessageW(editor_, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&pt));
    return std::max(0, static_cast<int>(std::upper_bound(starts_.begin(), starts_.end(), at)
        - starts_.begin()) - 1);
}

void LineGutter::select(int line) {
    drag_ = line;
    const auto next = static_cast<size_t>(std::max(line, anchor_) + 1);
    CHARRANGE range{starts_[std::min(line, anchor_)], next < starts_.size() ? starts_[next] : length_};
    SendMessageW(editor_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
}

void LineGutter::paint(HDC dc) {
    RECT area{};
    GetClientRect(strip_, &area);
    const auto fill = [&](RECT box, COLORREF color) {
        SetDCBrushColor(dc, color);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    fill(area, background_);
    if (opened_) {
        const double remaining = std::max(0.0, 1.0 - (GetTickCount64() - opened_) / 120.0);
        SetViewportOrgEx(dc, -static_cast<int>(numbers_ * remaining * remaining), 0, nullptr);
    }
    const auto amber = dark_ ? RGB(255,179,84) : RGB(168,73,0);
    const auto wash = dark_ ? RGB(62,49,37) : RGB(255,235,210);
    const bool hot = hover_ == -2;
    const auto dots = hot ? amber : dark_ ? RGB(104,112,123) : RGB(155,165,177);
    if (hot) fill({numbers_,0,area.right,area.bottom}, wash);
    const int x = (numbers_ + area.right) / 2;
    const int y = std::clamp(caret_y_, scale(16), std::max(scale(16), static_cast<int>(area.bottom)-scale(16)));
    const int dot = scale(2);
    for (int i = scale(9); i < area.bottom - scale(8); i += scale(5)) {
        if (!hot || std::abs(i-y) > scale(10))
            fill({x-dot/2,i,x-dot/2+dot,i+dot}, dots);
    }
    if (hot) {
        auto pen = CreatePen(PS_SOLID, dot, amber);
        auto old = SelectObject(dc, pen);
        const int d = scale(enabled_ ? -3 : 3);
        MoveToEx(dc, x-d, y-scale(5), nullptr);
        LineTo(dc, x+d, y);
        LineTo(dc, x-d, y+scale(5));
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    if (!enabled_) return;
    auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(strip_, WM_GETFONT, 0, 0)));
    SetBkMode(dc, TRANSPARENT);
    // Center the smaller number font on the actual Rich Edit visual row.
    const auto first = SendMessageW(editor_, EM_GETFIRSTVISIBLELINE, 0, 0);
    const auto next = SendMessageW(editor_, EM_LINEINDEX, first + 1, 0);
    const int row = next < 0 ? scale(18) : position(static_cast<int>(next)) -
        position(static_cast<int>(SendMessageW(editor_, EM_LINEINDEX, first, 0)));
    for (int i = line_at(0); i < static_cast<int>(starts_.size()); ++i) {
        const int top = position(starts_[i]);
        if (top >= area.bottom) break;
        const auto label = std::to_wstring(i + 1);
        RECT rect{0, top, numbers_ - scale(11), top + row};
        if (hover_ == i) {
            SIZE size{};
            GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size);
            const int height = std::min(scale(18), row - scale(1));
            // Align the pill with the visible Consolas digits, keeping the baseline fixed.
            const int badge_top = top + (row - height) / 2 + 1;
            auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
            auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
            SetDCBrushColor(dc, wash);
            RoundRect(dc, rect.right - size.cx - scale(9), badge_top,
                      rect.right + scale(9), badge_top + height, height, height);
            SelectObject(dc, pen);
            SelectObject(dc, brush);
        }
        SetTextColor(dc, hover_ == i ? amber : dark_ ? RGB(146,157,170) : RGB(105,115,130));
        DrawTextW(dc, label.c_str(), -1, &rect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, old);
}

LRESULT CALLBACK LineGutter::editor_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    const auto result = DefSubclassProc(hwnd, msg, w, l);
    if (msg == WM_PAINT || msg == WM_VSCROLL || msg == WM_MOUSEWHEEL || msg == EM_SETSCROLLPOS)
        InvalidateRect(reinterpret_cast<LineGutter*>(data)->strip_, nullptr, FALSE);
    return result;
}

LRESULT CALLBACK LineGutter::proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    auto& g = *reinterpret_cast<LineGutter*>(data);
    const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
    switch (msg) {
    case WM_TIMER:
        if (w != 1) break;
        if (!g.opened_ || GetTickCount64() - g.opened_ >= 120) {
            KillTimer(hwnd, 1);
            g.opened_ = 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC target = BeginPaint(hwnd, &ps);
        RECT area{};
        GetClientRect(hwnd, &area);
        HDC buffer = CreateCompatibleDC(target);
        auto bitmap = CreateCompatibleBitmap(target, area.right, area.bottom);
        if (buffer && bitmap) {
            auto old = SelectObject(buffer, bitmap);
            g.paint(buffer);
            SetViewportOrgEx(buffer, 0, 0, nullptr);
            BitBlt(target, 0, 0, area.right, area.bottom, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, old);
        } else {
            g.paint(target);
        }
        DeleteObject(bitmap);
        DeleteDC(buffer);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    case WM_MOUSEWHEEL:
        return SendMessageW(g.editor_, msg, w, l);
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tracking);
        g.caret_y_ = y;
        g.hover_ = x >= g.numbers_ ? -2 : g.line_at(y);
        if (g.drag_ >= 0 && g.line_at(y) != g.drag_) g.select(g.line_at(y));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        g.hover_ = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        if (x >= g.numbers_) {
            SendMessageW(GetParent(hwnd), g.command_, 0, 0);
        } else {
            SetFocus(g.editor_);
            SetCapture(hwnd);
            const int i = g.line_at(y);
            if (!(w & MK_SHIFT) || g.anchor_ < 0) g.anchor_ = i;
            g.select(i);
        }
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        g.drag_ = -1;
        return 0;
    }
    return DefSubclassProc(hwnd, msg, w, l);
}

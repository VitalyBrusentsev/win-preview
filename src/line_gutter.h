#pragma once
#include <windows.h>
#include <string_view>
#include <vector>

class LineGutter {
public:
    bool create(HWND parent, HWND editor, UINT command);
    HWND handle() const { return strip_; }
    void reset(std::wstring_view text);
    void layout(int top, int width, int height, bool dark, COLORREF background);
    void show(bool visible);
    void toggle();
    bool enabled() const { return enabled_; }

private:
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK editor_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    int scale(int value) const;
    int line_at(int y) const;
    int position(int offset) const;
    void select(int line);
    void paint(HDC dc);
    void tooltip();

    HWND strip_{}, editor_{}, tip_{};
    UINT command_{};
    std::vector<int> starts_{0};
    int length_{}, numbers_{}, hover_ = -1, caret_y_{}, anchor_ = -1, drag_ = -1;
    ULONGLONG opened_{};
    bool enabled_{}, dark_{};
    COLORREF background_{};
};

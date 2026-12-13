#include "explorer.h"
#include "formats.h"
#include "line_gutter.h"
#include "web_preview.h"

#include <dwmapi.h>
#include <richedit.h>
#include <commctrl.h>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <string_view>
#include <future>
#include <thread>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr auto app_name = L"Win Preview";
constexpr UINT selected_message = WM_APP + 3;
constexpr UINT tray_message = WM_APP + 4;
constexpr UINT tray_exit = 101;
constexpr UINT toggle_button = 102;
constexpr UINT network_button = 103;
constexpr UINT preview_button = 104;

bool prefers_dark() {
    DWORD light = 1;
    DWORD size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return !light;
}

void rounded(HDC dc, RECT rect, int radius, COLORREF color) {
    auto brush = CreateSolidBrush(color);
    auto old_brush = SelectObject(dc, brush);
    auto old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius * 2, radius * 2);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

bool held(int key) {
    return GetAsyncKeyState(key) < 0;
}

// This function and its state belong to the keyboard hook thread.
HWND receiver{};
bool space_captured = false;
LRESULT CALLBACK keyboard_proc(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && reinterpret_cast<const KBDLLHOOKSTRUCT*>(data)->vkCode == VK_SPACE) {
        if (message == WM_KEYUP || message == WM_SYSKEYUP) {
            if (space_captured) {
                space_captured = false;
                return 1;
            }
        } else if (message == WM_KEYDOWN) {
            if (space_captured) {
                return 1;
            }
            if (!held(VK_CONTROL) && !held(VK_MENU) && !held(VK_SHIFT) &&
                !held(VK_LWIN) && !held(VK_RWIN)) {
                const auto explorer = focused_explorer_view();
                if (explorer && PostMessageW(receiver, selected_message,
                        reinterpret_cast<WPARAM>(explorer->frame),
                        reinterpret_cast<LPARAM>(explorer->focus))) {
                    space_captured = true;
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

class KeyboardHook {
public:
    ~KeyboardHook() {
        if (thread_id_) {
            PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool start(HWND window, HINSTANCE instance) {
        std::promise<DWORD> ready;
        auto started = ready.get_future();
        thread_ = std::thread([window, instance, ready = std::move(ready)]() mutable {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
            receiver = window;
            const HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_proc, instance, 0);
            ready.set_value(hook ? GetCurrentThreadId() : 0);
            if (hook) {
                while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                    DispatchMessageW(&message);
                }
                UnhookWindowsHookEx(hook);
            }
        });
        thread_id_ = started.get();
        return thread_id_ != 0;
    }

private:
    std::thread thread_;
    DWORD thread_id_{};
};

DWORD CALLBACK read_rtf(DWORD_PTR cookie, LPBYTE buffer, LONG requested, LONG* copied) {
    auto& input = *reinterpret_cast<std::string_view*>(cookie);
    const auto count = std::min(input.size(), static_cast<size_t>(requested));
    std::memcpy(buffer, input.data(), count);
    input.remove_prefix(count);
    *copied = static_cast<LONG>(count);
    return 0;
}

class App {
public:
    explicit App(bool resident) : resident_(resident) {}

    bool create(HINSTANCE instance) {
        WNDCLASSW window_class{};
        window_class.lpfnWndProc = window_proc;
        window_class.hInstance = instance;
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        window_class.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        window_class.lpszClassName = L"WinPreview.Window";
        if (!RegisterClassW(&window_class)) {
            return false;
        }
        window_ = CreateWindowExW(0, window_class.lpszClassName, app_name,
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
            920, 650, nullptr, nullptr, instance, this);
        if (!window_) {
            return false;
        }
        if (resident_) {
            if (!hook_.start(window_, instance)) {
                DestroyWindow(window_);
                return false;
            }
            add_tray_icon();
        }
        return true;
    }

    void open(const std::filesystem::path& path, HWND owner = nullptr) {
        auto result = load_preview(path);
        if (owner && GetForegroundWindow() != owner) {
            return;
        }
        web_.hide();
        native_error_.clear();
        web_failed_ = false;
        network_enabled_ = false;
        document_ = {};
        if (auto* loaded = std::get_if<PreviewDocument>(&result)) {
            document_ = std::move(*loaded);
        } else {
            native_error_ = std::get<std::wstring>(std::move(result));
        }
        const auto title = path.filename().wstring() + L" — " + app_name;
        SetWindowTextW(window_, title.c_str());
        source_loaded_ = false;
        if (rich_) DestroyWindow(rich_);
        rich_ = document_.rtf.empty() ? nullptr : create_rich_view(document_.rtf);
        std::string{}.swap(document_.rtf);
        rendered_ = rich_ || document_.rendered_page.has_value();
        if (!IsWindowVisible(window_)) {
            position(owner);
        }
        update_view();
        // Explorer received the keystroke. Share its input queue briefly so Windows
        // can give the preview focus as part of that same user action.
        const DWORD owner_thread = owner ? GetWindowThreadProcessId(owner, nullptr) : 0;
        const DWORD current_thread = GetCurrentThreadId();
        const bool attached = owner_thread && owner_thread != current_thread &&
            GetForegroundWindow() == owner && AttachThreadInput(current_thread, owner_thread, TRUE);
        ShowWindow(window_, SW_SHOWNORMAL);
        // A tray launcher can override the first ShowWindow with SW_HIDE.
        // The explicit preview request must still display the window.
        if (!IsWindowVisible(window_)) {
            ShowWindow(window_, SW_SHOWNORMAL);
        }
        SetForegroundWindow(window_);
        SetFocus(window_);
        if (attached) {
            AttachThreadInput(current_thread, owner_thread, FALSE);
        }
    }

    int run() {
        MSG message{};
        int status{};
        while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
            if (GetAncestor(message.hwnd, GA_ROOT) == window_ &&
                message.message == WM_KEYDOWN && handle_key(message)) {
                continue;
            }
            if (!IsDialogMessageW(window_, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        return status == -1 ? 1 : static_cast<int>(message.wParam);
    }

private:
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            auto* app = static_cast<App*>(create->lpCreateParams);
            app->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        return app ? app->dispatch(message, wparam, lparam) :
                     DefWindowProcW(window, message, wparam, lparam);
    }

    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            if (source_) { apply_theme(); layout(); }
            return DefWindowProcW(window_, message, wparam, lparam);
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(window_, &paint);
            RECT client{};
            GetClientRect(window_, &client);
            SetDCBrushColor(dc, surface());
            FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            if (toolbar_visible()) {
                client.top = scale(56) - 1;
                client.bottom = client.top + 1;
                SetDCBrushColor(dc, dark_ ? RGB(55,57,62) : RGB(219,223,230));
                FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            EndPaint(window_, &paint);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, foreground());
            SetBkColor(dc, surface());
            SetDCBrushColor(dc, surface());
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_NOTIFY: {
            auto* info = reinterpret_cast<NMHDR*>(lparam);
            if (info->code == NM_CUSTOMDRAW &&
                (info->hwndFrom == preview_ || info->hwndFrom == toggle_ || info->hwndFrom == network_)) {
                return draw_control(*reinterpret_cast<NMCUSTOMDRAW*>(info));
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        case WM_CREATE:
            return create_controls() ? 0 : -1;
        case WM_SIZE:
            layout();
            return 0;
        case WM_DPICHANGED: {
            const auto& suggested = *reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window_, nullptr, suggested.left, suggested.top,
                         suggested.right - suggested.left, suggested.bottom - suggested.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            update_fonts();
            layout();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto& limits = *reinterpret_cast<MINMAXINFO*>(lparam);
            limits.ptMinTrackSize = {scale(380), scale(260)};
            return 0;
        }
        case selected_message: {
            const auto current = focused_explorer_view();
            if (current && current->frame == reinterpret_cast<HWND>(wparam) &&
                current->focus == reinterpret_cast<HWND>(lparam)) {
                if (const auto path = selected_file(*current)) {
                    open(*path, current->frame);
                }
            }
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wparam) == tray_exit) {
                DestroyWindow(window_);
            } else if (HIWORD(wparam) == BN_CLICKED &&
                       ((LOWORD(wparam) == toggle_button && rendered_) ||
                        (LOWORD(wparam) == preview_button && !rendered_))) {
                toggle();
            } else if (LOWORD(wparam) == network_button && HIWORD(wparam) == BN_CLICKED &&
                       rendered_ && document_.rendered_page &&
                       document_.rendered_page->format == WebFormat::html) {
                network_enabled_ = SendMessageW(network_, BM_GETCHECK, 0, 0) == BST_CHECKED;
                update_view();
            }
            return 0;
        case WebPreview::lines_message:
            toggle_lines();
            return 0;
        case WebPreview::toggle_message:
            toggle();
            return 0;
        case WebPreview::failed_message:
            if (!web_failed_) {
                web_failed_ = true;
                if (!document_.has_rendered_view && document_.rendered_page) {
                    native_error_ = L"This preview requires WebView2.";
                }
                rendered_ = false;
                update_view();
            }
            return 0;
        case tray_message:
            if (lparam == WM_RBUTTONUP) {
                show_tray_menu();
            }
            return 0;
        case WM_CLOSE:
            if (resident_) {
                ShowWindow(window_, SW_HIDE);
                web_.hide();
                rendered_ = false;
            } else {
                DestroyWindow(window_);
            }
            return 0;
        case WM_DESTROY:
            web_.close();
            if (resident_) {
                auto icon = tray_icon();
                Shell_NotifyIconW(NIM_DELETE, &icon);
            }
            PostQuitMessage(0);
            return 0;
        default:
            if (message == taskbar_created_) {
                add_tray_icon();
                return 0;
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        }
    }

    HWND create_reader() const {
        return CreateWindowExW(0, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
            ES_AUTOVSCROLL | ES_NOHIDESEL,
            0, 0, 0, 0, window_, nullptr, nullptr, nullptr);
    }

    HWND create_rich_view(std::string_view input) const {
        // A fresh control keeps document styles separate from the themed source view.
        HWND view = create_reader();
        if (!view) return nullptr;
        SendMessageW(view, EM_EXLIMITTEXT, 0, 16 * 1024 * 1024);
        EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&input), 0, read_rtf};
        SendMessageW(view, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&stream));
        if (stream.dwError) {
            DestroyWindow(view);
            return nullptr;
        }
        SendMessageW(view, EM_SETSEL, 0, 0);
        SendMessageW(view, EM_SCROLLCARET, 0, 0);
        return view;
    }

    bool create_controls() {
        taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        source_ = create_reader();
        status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_NOPREFIX,
            0, 0, 0, 0, window_, nullptr, nullptr, nullptr);
        preview_ = CreateWindowExW(0, L"BUTTON", L"Preview", WS_CHILD | WS_TABSTOP | BS_PUSHLIKE | BS_RADIOBUTTON,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(preview_button)),
            nullptr, nullptr);
        toggle_ = CreateWindowExW(0, L"BUTTON", L"Source", WS_CHILD | WS_TABSTOP | BS_PUSHLIKE | BS_RADIOBUTTON,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(toggle_button)),
            nullptr, nullptr);
        network_ = CreateWindowExW(0, L"BUTTON", L"Network", WS_CHILD | WS_TABSTOP | BS_PUSHLIKE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(network_button)),
            nullptr, nullptr);
        if (!source_ || !status_ || !preview_ || !toggle_ || !network_) {
            return false;
        }
        if (!gutter_.create(window_, source_, WebPreview::lines_message)) return false;
        web_.set_line_numbers(gutter_.enabled());
        SendMessageW(source_, EM_SETTEXTMODE, TM_PLAINTEXT, 0);
        SendMessageW(source_, EM_EXLIMITTEXT, 0, 16 * 1024 * 1024);
        update_fonts();
        apply_theme();
        return true;
    }

    int scale(int logical) const {
        const UINT dpi = GetDpiForWindow(window_);
        return MulDiv(logical, dpi ? dpi : 96, 96);
    }

    void update_fonts() {
        const auto apply = [this](HFONT& font, int size, const wchar_t* family,
                                  HWND first, HWND second) {
            const auto replacement = CreateFontW(-scale(size), 0, 0, 0, FW_NORMAL,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
            if (replacement) {
                SendMessageW(first, WM_SETFONT, reinterpret_cast<WPARAM>(replacement), TRUE);
                if (second) {
                    SendMessageW(second, WM_SETFONT, reinterpret_cast<WPARAM>(replacement), TRUE);
                }
                if (font) {
                    DeleteObject(font);
                }
                font = replacement;
            }
        };
        apply(source_font_, 15, L"Consolas", source_, nullptr);
        apply(gutter_font_, 14, L"Consolas", gutter_.handle(), nullptr);
        apply_source_color();
        apply(ui_font_, 14, L"Segoe UI", status_, toggle_);
        SendMessageW(preview_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        SendMessageW(network_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        const int padding = scale(16);
        SendMessageW(source_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(scale(6), padding));
    }

    bool toolbar_visible() const {
        return document_.has_rendered_view || !native_error_.empty() || !document_.notice.empty();
    }

    COLORREF surface() const { return dark_ ? RGB(31,33,37) : RGB(246,248,251); }
    COLORREF foreground() const { return dark_ ? RGB(241,244,250) : RGB(29,39,56); }

    void apply_theme() {
        dark_ = prefers_dark();
        const BOOL immersive = dark_;
        const COLORREF color = surface();
        DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
        DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &color, sizeof(color));
        SendMessageW(source_, EM_SETBKGNDCOLOR, 0, color);
        apply_source_color();
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    void apply_source_color() const {
        // Rich Edit resets its default character format when WM_SETFONT changes the font.
        CHARFORMAT2W format{};
        format.cbSize = sizeof(format);
        format.dwMask = CFM_COLOR;
        format.crTextColor = foreground();
        SendMessageW(source_, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&format));
        SendMessageW(source_, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
    }

    LRESULT draw_control(const NMCUSTOMDRAW& draw) const {
        if (draw.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
        const HDC dc = draw.hdc;
        const int saved = SaveDC(dc);
        const HWND control = draw.hdr.hwndFrom;
        RECT bounds = draw.rc;
        const bool focused = (draw.uItemState & CDIS_FOCUS) &&
            !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
        const bool hot = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
        const COLORREF track = dark_ ? RGB(47,50,56) : RGB(227,232,240);
        const COLORREF hover = dark_ ? RGB(62,66,75) : RGB(213,221,234);
        const COLORREF accent = dark_ ? RGB(130,184,255) : RGB(30,93,192);
        SetDCBrushColor(dc, surface());
        FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SelectObject(dc, ui_font_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, foreground());
        const auto paint_face = [&](RECT face, int radius, COLORREF fill) {
            if (focused) {
                rounded(dc, face, radius, accent);
                const int stroke = scale(2);
                InflateRect(&face, -stroke, -stroke);
                radius -= stroke;
            }
            rounded(dc, face, radius, fill);
        };
        if (control == network_) {
            paint_face(bounds, scale(8), hot ? track : surface());
            RECT rail{bounds.right - scale(44), scale(9), bounds.right - scale(8), scale(29)};
            rounded(dc, rail, scale(10), network_enabled_ ? accent : RGB(122,130,143));
            const LONG left = rail.left + scale(network_enabled_ ? 19 : 3);
            RECT knob{left, rail.top + scale(3), left + scale(14), rail.bottom - scale(3)};
            rounded(dc, knob, scale(7), network_enabled_ && dark_ ? surface() : RGB(255,255,255));
            RECT label = bounds;
            label.left += scale(8);
            DrawTextW(dc, L"Network", -1, &label, DT_SINGLELINE | DT_VCENTER);
        } else {
            const bool preview = control == preview_;
            const bool active = preview == rendered_;
            RECT group = bounds;
            if (preview) group.right += scale(10);
            else group.left -= scale(10);
            rounded(dc, group, scale(10), track);
            InflateRect(&bounds, -scale(3), -scale(3));
            const auto selected = dark_ ? RGB(67,72,82) : RGB(255,255,255);
            paint_face(bounds, scale(7), active ? selected : (hot ? hover : track));
            if (active) SetTextColor(dc, accent);
            DrawTextW(dc, preview ? L"Preview" : L"Source", -1, &bounds,
                      DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        }
        RestoreDC(dc, saved);
        return CDRF_SKIPDEFAULT;
    }

    RECT layout() {
        RECT client{};
        GetClientRect(window_, &client);
        const int header = toolbar_visible() ? scale(56) : 0;
        const int padding = scale(16);
        const int width = scale(86);
        const int height = scale(38);
        const int top = (scale(56) - height) / 2;
        MoveWindow(preview_, padding, top, width, height, TRUE);
        MoveWindow(toggle_, padding + width, top, width, height, TRUE);
        MoveWindow(network_, client.right - padding - scale(116), top, scale(116), height, TRUE);
        MoveWindow(status_, padding, scale(17), std::max(0L, client.right - 2 * padding),
                   scale(26), TRUE);
        InvalidateRect(window_, nullptr, FALSE);
        const auto body_height = std::max(0L, client.bottom - header);
        gutter_.layout(header, client.right, body_height, dark_, surface());
        if (rich_) {
            SendMessageW(rich_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                         MAKELPARAM(padding, padding));
            MoveWindow(rich_, 0, header, client.right, body_height, TRUE);
        }
        client.top = header;
        web_.resize(client);
        return client;
    }

    void position(HWND owner) const {
        const auto monitor = MonitorFromWindow(owner ? owner : GetForegroundWindow(),
                                               MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(monitor, &info)) {
            const auto& work = info.rcWork;
            const int width = std::min(static_cast<int>(work.right - work.left), scale(920));
            const int height = std::min(static_cast<int>(work.bottom - work.top), scale(650));
            SetWindowPos(window_, nullptr, (work.left + work.right - width) / 2,
                (work.top + work.bottom - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    bool can_toggle_view() const {
        return rich_ || (document_.has_rendered_view && document_.rendered_page && !web_failed_);
    }

    void update_view() {
        const bool can_toggle = can_toggle_view();
        SendMessageW(preview_, BM_SETCHECK, rendered_ ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(toggle_, BM_SETCHECK, rendered_ ? BST_UNCHECKED : BST_CHECKED, 0);
        ShowWindow(preview_, can_toggle ? SW_SHOWNA : SW_HIDE);
        InvalidateRect(preview_, nullptr, FALSE);
        InvalidateRect(toggle_, nullptr, FALSE);
        ShowWindow(toggle_, can_toggle ? SW_SHOWNA : SW_HIDE);
        const bool show_network = can_toggle && rendered_ && document_.rendered_page &&
            document_.rendered_page->format == WebFormat::html;
        SendMessageW(network_, BM_SETCHECK, network_enabled_ ? BST_CHECKED : BST_UNCHECKED, 0);
        ShowWindow(network_, show_network ? SW_SHOWNA : SW_HIDE);
        const wchar_t* status = native_error_.empty() ? document_.notice.c_str() : native_error_.c_str();
        if (web_failed_ && document_.has_rendered_view) {
            status = L"Web preview unavailable. Showing source.";
        } else if (document_.has_rendered_view && !can_toggle) {
            status = L"Rendered preview unavailable. Showing source.";
        }
        SetWindowTextW(status_, status);
        ShowWindow(status_, *status ? SW_SHOWNA : SW_HIDE);
        const auto& web_page = rendered_ ? document_.rendered_page : document_.highlighted_source;
        const bool use_web = web_page && !web_failed_;
        const bool native_text = !use_web && native_error_.empty() && !(rich_ && rendered_);
        // Avoid laying out large text files in Rich Edit until Source is requested.
        if (native_text && !source_loaded_) {
            gutter_.reset(document_.source);
            SetWindowTextW(source_, document_.source.c_str());
            apply_source_color();
            SendMessageW(source_, EM_SETSEL, 0, 0);
            source_loaded_ = true;
        }
        const auto bounds = layout();
        gutter_.show(native_text);
        if (use_web) {
            ShowWindow(source_, SW_HIDE);
            web_.show(window_, bounds, *web_page, network_enabled_);
        } else {
            if (!web_.set_table_visible(false)) web_.hide();
            if (rich_) ShowWindow(rich_, rendered_ ? SW_SHOWNA : SW_HIDE);
            ShowWindow(source_, native_text ? SW_SHOWNA : SW_HIDE);
        }
    }

    void toggle_lines() {
        if (rendered_ || !native_error_.empty()) return;
        gutter_.toggle();
        web_.set_line_numbers(gutter_.enabled());
    }

    void toggle() {
        if (can_toggle_view()) {
            rendered_ = !rendered_;
            update_view();
        }
    }

    bool handle_key(const MSG& message) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        const bool repeat = (message.lParam & (1L << 30)) != 0;
        if (message.wParam == 'L' && control && shift && !rendered_) {
            if (!repeat) toggle_lines();
            return true;
        }
        if (message.wParam == VK_TAB && control) {
            if (!repeat) {
                toggle();
            }
            return true;
        }
        if (message.wParam == VK_ESCAPE ||
            (message.wParam == VK_SPACE && !control && !shift &&
             message.hwnd != preview_ && message.hwnd != toggle_ && message.hwnd != network_)) {
            if (!repeat) {
                SendMessageW(window_, WM_CLOSE, 0, 0);
            }
            return true;
        }
        return false;
    }

    NOTIFYICONDATAW tray_icon() const {
        NOTIFYICONDATAW icon{sizeof(icon)};
        icon.hWnd = window_;
        icon.uID = 1;
        icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        icon.uCallbackMessage = tray_message;
        icon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        wcscpy_s(icon.szTip, app_name);
        return icon;
    }

    bool add_tray_icon() const {
        auto icon = tray_icon();
        return Shell_NotifyIconW(NIM_ADD, &icon) == TRUE;
    }

    void show_tray_menu() const {
        POINT point{};
        GetCursorPos(&point);
        const HMENU menu = CreatePopupMenu();
        if (menu) {
            AppendMenuW(menu, MF_STRING, tray_exit, L"Exit Win Preview");
            SetForegroundWindow(window_);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr);
            PostMessageW(window_, WM_NULL, 0, 0);
            DestroyMenu(menu);
        }
    }

public:
    ~App() {
        if (source_font_) {
            DeleteObject(source_font_);
        }
        if (gutter_font_) DeleteObject(gutter_font_);
        if (ui_font_) {
            DeleteObject(ui_font_);
        }
    }

private:
    bool resident_;
    HWND window_{};
    HWND source_{};
    HWND rich_{};
    bool dark_ = false;
    HWND preview_{};
    HWND toggle_{};
    HWND network_{};
    HWND status_{};
    HFONT source_font_{};
    HFONT gutter_font_{};
    HFONT ui_font_{};
    UINT taskbar_created_{};
    PreviewDocument document_;
    std::wstring native_error_;
    bool source_loaded_ = false;
    bool rendered_ = false;
    bool web_failed_ = false;
    bool network_enabled_ = false;
    LineGutter gutter_;
    WebPreview web_;
    KeyboardHook hook_;
};

int run_app(HINSTANCE instance) {
    int count{};
    PWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!arguments) {
        return 1;
    }
    std::filesystem::path file;
    if (count == 2) {
        file = arguments[1];
    }
    LocalFree(arguments);
    if (count > 2 || (count == 2 && file.empty())) {
        MessageBoxW(nullptr, L"Usage: WinPreview.exe [file]", app_name, MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    const bool resident = file.empty();
    const auto instance_mutex = resident ? CreateMutexW(nullptr, FALSE, L"Local\\WinPreview.Resident") :
                                            nullptr;
    const auto mutex_result = GetLastError();
    if (resident && !instance_mutex) {
        return 1;
    }
    if (instance_mutex && mutex_result == ERROR_ALREADY_EXISTS) {
        CloseHandle(instance_mutex);
        return 0;
    }

    int result = 1;
    {
        App app(resident);
        if (app.create(instance)) {
            if (!resident) {
                app.open(file);
            }
            result = app.run();
        } else {
            MessageBoxW(nullptr, L"Could not initialize Win Preview.", app_name, MB_OK | MB_ICONERROR);
        }
    }
    if (instance_mutex) {
        CloseHandle(instance_mutex);
    }
    return result;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        return 1;
    }
    const HMODULE rich_edit = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const int result = rich_edit ? run_app(instance) : 1;
    if (rich_edit) {
        FreeLibrary(rich_edit);
    }
    CoUninitialize();
    return result;
}

#include "explorer.h"

#include <ole2.h>
#include <exdisp.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>
#include <string_view>

using Microsoft::WRL::ComPtr;

namespace {

bool class_is(HWND window, std::wstring_view expected) {
    wchar_t name[64]{};
    return GetClassNameW(window, name, ARRAYSIZE(name)) && name == expected;
}

} // namespace

std::optional<ExplorerView> focused_explorer_view() {
    const HWND frame = GetForegroundWindow();
    if (!frame || !class_is(frame, L"CabinetWClass")) {
        return std::nullopt;
    }

    GUITHREADINFO info{sizeof(info)};
    const DWORD thread = GetWindowThreadProcessId(frame, nullptr);
    if (!thread || !GetGUIThreadInfo(thread, &info)) {
        return std::nullopt;
    }
    const HWND focus = info.hwndFocus;
    // Search, address entry and inline rename must keep their normal Space key.
    if (!class_is(focus, L"DirectUIHWND") && !class_is(focus, L"SysListView32")) {
        return std::nullopt;
    }
    for (HWND parent = GetParent(focus); parent && parent != frame; parent = GetParent(parent)) {
        if (class_is(parent, L"SHELLDLL_DefView")) {
            return ExplorerView{frame, focus};
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> selected_file(ExplorerView explorer) {
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows)))) {
        return std::nullopt;
    }
    long count{};
    if (FAILED(windows->get_Count(&count))) {
        return std::nullopt;
    }
    for (long index = 0; index < count; ++index) {
        VARIANT key{};
        key.vt = VT_I4;
        key.lVal = index;
        ComPtr<IDispatch> dispatch;
        ComPtr<IWebBrowser2> browser;
        SHANDLE_PTR frame{};
        if (FAILED(windows->Item(key, &dispatch)) || !dispatch ||
            FAILED(dispatch.As(&browser)) || FAILED(browser->get_HWND(&frame)) ||
            reinterpret_cast<HWND>(frame) != explorer.frame) {
            continue;
        }

        ComPtr<IServiceProvider> services;
        ComPtr<IShellBrowser> shell;
        ComPtr<IShellView> view;
        HWND view_window{};
        if (FAILED(dispatch.As(&services)) ||
            FAILED(services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&shell))) ||
            FAILED(shell->QueryActiveShellView(&view)) ||
            FAILED(view->GetWindow(&view_window)) ||
            (view_window != explorer.focus && !IsChild(view_window, explorer.focus))) {
            continue;
        }

        ComPtr<IFolderView2> folder;
        ComPtr<IShellItemArray> selection;
        DWORD selected{};
        ComPtr<IShellItem> item;
        SFGAOF attributes{};
        if (FAILED(view.As(&folder)) || FAILED(folder->GetSelection(FALSE, &selection)) ||
            !selection || FAILED(selection->GetCount(&selected)) || selected != 1 ||
            FAILED(selection->GetItemAt(0, &item)) ||
            FAILED(item->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM, &attributes)) ||
            (attributes & (SFGAO_FOLDER | SFGAO_FILESYSTEM)) != SFGAO_FILESYSTEM) {
            return std::nullopt;
        }
        PWSTR path{};
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            return std::nullopt;
        }
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(path, CoTaskMemFree);
        return std::filesystem::path(owned.get());
    }
    return std::nullopt;
}

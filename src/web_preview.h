#pragma once

#include "formats.h"

#include <windows.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <string>

class WebPreview {
public:
    void show(HWND host, const RECT& bounds, const RenderedPage& page, bool network_enabled);
    void hide();
    bool set_table_visible(bool visible);
    void set_line_numbers(bool enabled);
    static constexpr UINT lines_message = WM_APP + 5;
    void resize(const RECT& bounds);
    void close();

    static constexpr UINT failed_message = WM_APP + 1;
    static constexpr UINT toggle_message = WM_APP + 2;

private:
    void fail();
    HRESULT respond(ICoreWebView2WebResourceRequestedEventArgs* args) const;
    HRESULT initialize();
    HRESULT create_controller();
    HRESULT configure(ICoreWebView2Controller* controller);
    HRESULT install_document_guards();
    void navigate();

    HWND host_{};
    RECT bounds_{};
    RenderedPage page_{};
    std::wstring page_uri_;
    unsigned long long revision_ = 0;
    bool line_numbers_ = false;
    bool network_enabled_ = false;
    bool requested_ = false;
    bool pending_ = false;
    Microsoft::WRL::ComPtr<ICoreWebView2Environment> environment_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> browser_;
};

#include "web_preview.h"

#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/event.h>

#include <filesystem>
#include <cwchar>
#include <memory>
#include <string_view>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr std::wstring_view preview_origin = L"https://win-preview.invalid/";
constexpr auto ephemeral_storage = LR"js(
(() => {
    if (location.hostname !== "win-preview.invalid" || !location.pathname.startsWith("/document/html/"))
        return;
    function createStorage() {
        const values = new Map();
        const methods = {
            clear() { values.clear(); },
            getItem(key) { return values.get(String(key)) ?? null; },
            key(index) { return Array.from(values.keys())[index >>> 0] ?? null; },
            removeItem(key) { values.delete(String(key)); },
            setItem(key, value) { values.set(String(key), String(value)); }
        };
        return new Proxy(Object.create(null), {
            get(_, key) {
                if (key === "length") return values.size;
                if (Object.hasOwn(methods, key)) return methods[key];
                return values.get(key);
            },
            set(_, key, value) {
                if (typeof key === "string") methods.setItem(key, value);
                return true;
            },
            deleteProperty(_, key) { values.delete(key); return true; },
            has(_, key) { return key === "length" || Object.hasOwn(methods, key) || values.has(key); },
            ownKeys() { return [...values.keys()]; },
            getOwnPropertyDescriptor(_, key) {
                return values.has(key) ?
                    { value: values.get(key), configurable: true, writable: true, enumerable: true } :
                    undefined;
            }
        });
    }
    Object.defineProperties(window, {
        localStorage: { value: createStorage() },
        sessionStorage: { value: createStorage() }
    });
})();
)js";
constexpr std::wstring_view headers =
    L"Content-Type: text/html; charset=utf-8\r\n"
    L"Cache-Control: no-store\r\n"
    L"X-Content-Type-Options: nosniff\r\n"
    L"X-DNS-Prefetch-Control: off\r\n";

std::wstring response_headers(WebFormat format, bool network) {
    std::wstring policy(headers);
    policy += network ?
        L"Connection-Allowlist: (\"https://*:*/*\" \"http://*:*/*\"); redirects=allow\r\n" :
        L"Connection-Allowlist: ()\r\n";
    policy += L"Content-Security-Policy: sandbox allow-scripts; default-src 'none'; form-action 'none'; ";
    if (network) {
        policy += L"base-uri https: http:; connect-src https: http: wss: ws:; "
                  L"style-src 'unsafe-inline' data: blob: https: http:; "
                  L"img-src data: blob: https: http:; font-src data: blob: https: http:; "
                  L"media-src data: blob: https: http:; "
                  L"script-src 'unsafe-inline' 'unsafe-eval' data: blob: https: http:";
    } else {
        policy += L"base-uri 'none'; style-src 'unsafe-inline' data: blob:; "
                  L"img-src data: blob:; font-src data: blob:; media-src data: blob:; ";
        if (format == WebFormat::pdf) policy += L"worker-src data:; ";
        policy += format == WebFormat::html ?
            L"script-src 'unsafe-inline' 'unsafe-eval' data: blob:" : L"script-src 'unsafe-inline'";
    }
    return policy;
}

} // namespace

void WebPreview::show(HWND host, const RECT& bounds, const RenderedPage& page, bool network_enabled) {
    host_ = host;
    bounds_ = bounds;
    // Source toggles reuse this document only. Opening another file always calls hide().
    if (page.format == WebFormat::table && page_.utf8_html == page.utf8_html &&
        set_table_visible(true)) return;
    page_ = page;
    network_enabled_ = network_enabled && page.format == WebFormat::html;
    requested_ = true;
    if (browser_ && !pending_) {
        navigate();
    } else if (!pending_) {
        pending_ = true;
        if (FAILED(initialize())) {
            fail();
        }
    }
}

void WebPreview::set_line_numbers(bool enabled) {
    line_numbers_ = enabled;
    if (requested_ && page_.format == WebFormat::source && browser_ && !pending_) {
        browser_->ExecuteScript(enabled ? L"window.setLineNumbers?.(true)" :
                                          L"window.setLineNumbers?.(false)", nullptr);
    }
}

void WebPreview::navigate() {
    const wchar_t* path{};
    switch (page_.format) {
    case WebFormat::html: path = L"document/html/"; break;
    case WebFormat::markdown: path = L"document/markdown/"; break;
    case WebFormat::table: path = L"document/table/"; break;
    case WebFormat::pdf: path = L"document/pdf/"; break;
    case WebFormat::image: path = L"document/image/"; break;
    case WebFormat::source: path = L"document/source/"; break;
    }
    page_uri_ = std::wstring(preview_origin) + path + std::to_wstring(++revision_);
    const bool source = page_.format == WebFormat::source;
    if (source && line_numbers_) page_uri_ += L"?lines=1";
    ComPtr<ICoreWebView2Settings> settings;
    if (FAILED(browser_->get_Settings(&settings)) ||
        FAILED(settings->put_IsWebMessageEnabled(source)) ||
        FAILED(browser_->Navigate(page_uri_.c_str()))) {
        fail();
        return;
    }
    resize(bounds_);
    controller_->put_IsVisible(TRUE);
}

bool WebPreview::set_table_visible(bool visible) {
    return requested_ && !pending_ && page_.format == WebFormat::table && controller_ &&
        SUCCEEDED(controller_->put_IsVisible(visible));
}

void WebPreview::hide() {
    requested_ = false;
    network_enabled_ = false;
    page_uri_.clear();
    page_ = {};
    // An initializing controller has never navigated and can serve the next request.
    // Discard a used surface entirely: hidden navigations may retain the last frame.
    if (controller_ && !pending_) {
        controller_->put_IsVisible(FALSE);
        controller_->Close();
        browser_.Reset();
        controller_.Reset();
    }
}

void WebPreview::resize(const RECT& bounds) {
    bounds_ = bounds;
    if (controller_) {
        controller_->put_Bounds(bounds);
    }
}

void WebPreview::close() {
    host_ = nullptr;
    requested_ = false;
    if (controller_) {
        controller_->Close();
    }
    browser_.Reset();
    controller_.Reset();
    environment_.Reset();
}

void WebPreview::fail() {
    pending_ = false;
    if (requested_ && host_) {
        PostMessageW(host_, failed_message, 0, 0);
    }
    hide();
}

HRESULT WebPreview::initialize() {
    if (environment_) {
        return create_controller();
    }
    PWSTR local_app_data{};
    HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data);
    if (FAILED(result)) {
        return result;
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(local_app_data, CoTaskMemFree);
    const auto profile = std::filesystem::path(owned.get()) / L"WinPreview" / L"WebView2";

    return CreateCoreWebView2EnvironmentWithOptions(nullptr, profile.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT status, ICoreWebView2Environment* environment) -> HRESULT {
                if (!host_) {
                    return S_OK;
                }
                if (FAILED(status) || !environment) {
                    fail();
                    return S_OK;
                }
                LPWSTR version{};
                status = environment->get_BrowserVersionString(&version);
                const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned_version(
                    version, CoTaskMemFree);
                // Chromium 152 introduced Connection-Allowlist, including its WebRTC restriction.
                if (FAILED(status) || !version || std::wcstoul(version, nullptr, 10) < 152) {
                    fail();
                    return S_OK;
                }
                environment_ = environment;
                status = create_controller();
                if (FAILED(status)) {
                    fail();
                }
                return S_OK;
            }).Get());
}

HRESULT WebPreview::create_controller() {
    return environment_->CreateCoreWebView2Controller(host_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this](HRESULT created, ICoreWebView2Controller* controller) -> HRESULT {
                if (!host_) {
                    if (controller) {
                        controller->Close();
                    }
                    return S_OK;
                }
                if (FAILED(created) || !controller || FAILED(configure(controller))) {
                    if (controller) {
                        controller->Close();
                    }
                    browser_.Reset();
                    fail();
                    return S_OK;
                }
                controller_ = controller;
                if (FAILED(install_document_guards())) {
                    fail();
                }
                return S_OK;
            }).Get());
}

HRESULT WebPreview::install_document_guards() {
    return browser_->AddScriptToExecuteOnDocumentCreated(ephemeral_storage,
        Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [this](HRESULT status, LPCWSTR) -> HRESULT {
                if (!host_) {
                    return S_OK;
                }
                // Keep the controller hidden until Chromium is configured to cancel file pickers.
                if (FAILED(status) || FAILED(browser_->CallDevToolsProtocolMethod(
                        L"Page.setInterceptFileChooserDialog", LR"({"enabled":true,"mode":"cancel"})",
                        Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
                            [this](HRESULT guarded, LPCWSTR) -> HRESULT {
                                pending_ = false;
                                if (FAILED(guarded)) {
                                    fail();
                                } else if (requested_ && host_) {
                                    navigate();
                                }
                                return S_OK;
                            }).Get()))) {
                    fail();
                }
                return S_OK;
            }).Get());
}

HRESULT WebPreview::configure(ICoreWebView2Controller* controller) {
    controller->put_IsVisible(FALSE);
    ComPtr<ICoreWebView2Controller4> drop_settings;
    if (FAILED(controller->QueryInterface(IID_PPV_ARGS(&drop_settings))) ||
        FAILED(drop_settings->put_AllowExternalDrop(FALSE)) ||
        FAILED(controller->get_CoreWebView2(&browser_))) {
        return E_FAIL;
    }
    ComPtr<ICoreWebView2Settings> settings;
    ComPtr<ICoreWebView2Settings3> settings3;
    ComPtr<ICoreWebView2_4> downloads;
    ComPtr<ICoreWebView2_18> external_uri;
    ComPtr<ICoreWebView2_22> resource_filters;
    if (FAILED(browser_->get_Settings(&settings)) || FAILED(settings.As(&settings3)) ||
        FAILED(browser_.As(&downloads)) || FAILED(browser_.As(&external_uri)) ||
        FAILED(browser_.As(&resource_filters)) ||
        FAILED(settings->put_IsScriptEnabled(TRUE)) ||
        FAILED(settings->put_IsWebMessageEnabled(FALSE)) ||
        FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
        FAILED(settings->put_AreDefaultScriptDialogsEnabled(FALSE)) ||
        FAILED(settings->put_AreDefaultContextMenusEnabled(FALSE)) ||
        FAILED(settings->put_AreDevToolsEnabled(FALSE)) ||
        FAILED(settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE))) {
        return E_FAIL;
    }

    EventRegistrationToken token{};
    // Only the current, escaped source page may request a gutter toggle.
    if (FAILED(browser_->add_WebMessageReceived(
            Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) {
                    if (!requested_ || page_.format != WebFormat::source) return S_OK;
                    LPWSTR uri{}, value{};
                    if (SUCCEEDED(args->get_Source(&uri)) && uri && page_uri_ == uri &&
                        SUCCEEDED(args->TryGetWebMessageAsString(&value)) && value &&
                        std::wstring_view(value) == L"lines") {
                        PostMessageW(host_, lines_message, 0, 0);
                    }
                    CoTaskMemFree(uri);
                    CoTaskMemFree(value);
                    return S_OK;
                }).Get(), &token)) ||
        FAILED(browser_->add_NavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
                    LPWSTR uri{};
                    const auto status = args->get_Uri(&uri);
                    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(uri, CoTaskMemFree);
                    const std::wstring_view address = uri ? uri : L"";
                    const bool allowed = SUCCEEDED(status) &&
                        (address == L"about:blank" || (requested_ && address == page_uri_));
                    return args->put_Cancel(!allowed);
                }).Get(), &token)) ||
        FAILED(browser_->add_FrameNavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
                    return args->put_Cancel(TRUE);
                }).Get(), &token)) ||
        FAILED(browser_->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
                    return args->put_Handled(TRUE);
                }).Get(), &token)) ||
        FAILED(browser_->add_PermissionRequested(
            Callback<ICoreWebView2PermissionRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) {
                    return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                }).Get(), &token)) ||
        FAILED(external_uri->add_LaunchingExternalUriScheme(
            Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
                [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) {
                    return args->put_Cancel(TRUE);
                }).Get(), &token)) ||
        FAILED(downloads->add_DownloadStarting(
            Callback<ICoreWebView2DownloadStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) {
                    return args->put_Cancel(TRUE);
                }).Get(), &token))) {
        return E_FAIL;
    }

    auto block_resource = Callback<ICoreWebView2WebResourceRequestedEventHandler>(
        [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
            return respond(args);
        });
    if (FAILED(resource_filters->AddWebResourceRequestedFilterWithRequestSourceKinds(
            L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
            COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL)) ||
        FAILED(browser_->add_WebResourceRequested(block_resource.Get(), &token))) {
        return E_FAIL;
    }

    return controller->add_AcceleratorKeyPressed(
        Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
            [this](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) {
                COREWEBVIEW2_KEY_EVENT_KIND kind{};
                UINT key{};
                COREWEBVIEW2_PHYSICAL_KEY_STATUS physical{};
                args->get_KeyEventKind(&kind);
                args->get_VirtualKey(&key);
                args->get_PhysicalKeyStatus(&physical);
                if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN) {
                    return S_OK;
                }
                const bool control = GetKeyState(VK_CONTROL) < 0;
                const bool toggle = key == VK_TAB && control;
                const bool shift = GetKeyState(VK_SHIFT) < 0;
                if (page_.format == WebFormat::source && control && shift && key == 'L') {
                    args->put_Handled(TRUE);
                    if (!physical.WasKeyDown) PostMessageW(host_, lines_message, 0, 0);
                    return S_OK;
                }
                const bool dismiss = key == VK_ESCAPE ||
                    ((page_.format == WebFormat::source || page_.format == WebFormat::image ||
                      page_.format == WebFormat::pdf || page_.format == WebFormat::table) && key == VK_SPACE && !control && !shift);
                if (host_ && (toggle || dismiss)) {
                    args->put_Handled(TRUE);
                    if (!physical.WasKeyDown) {
                        PostMessageW(host_, toggle ? toggle_message : WM_CLOSE, 0, 0);
                    }
                }
                return S_OK;
            }).Get(), &token);
}

HRESULT WebPreview::respond(ICoreWebView2WebResourceRequestedEventArgs* args) const {
    if (!environment_) {
        return E_FAIL;
    }
    ComPtr<ICoreWebView2WebResourceRequest> request;
    COREWEBVIEW2_WEB_RESOURCE_CONTEXT context{};
    LPWSTR uri{};
    if (FAILED(args->get_Request(&request)) || FAILED(args->get_ResourceContext(&context)) ||
        FAILED(request->get_Uri(&uri))) {
        return E_FAIL;
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(uri, CoTaskMemFree);
    const std::wstring_view address = uri ? uri : L"";
    ComPtr<ICoreWebView2WebResourceResponse> response;
    HRESULT status{};
    if (requested_ && context == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT &&
        address == page_uri_) {
        // Serve the selected contents from memory, with an opaque origin and no file mapping.
        const int length = static_cast<int>(page_.html.size());
        const int size = WideCharToMultiByte(CP_UTF8, 0, page_.html.data(), length,
                                             nullptr, 0, nullptr, nullptr);
        std::string bytes(size, '\0');
        if (size) {
            WideCharToMultiByte(CP_UTF8, 0, page_.html.data(), length, bytes.data(),
                                size, nullptr, nullptr);
        }
        ComPtr<IStream> body;
        const auto& content = page_.utf8_html ? *page_.utf8_html : bytes;
        body.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(content.data()),
                                      static_cast<UINT>(content.size())));
        if (!body) {
            return E_OUTOFMEMORY;
        }
        const auto policy = response_headers(page_.format, network_enabled_);
        status = environment_->CreateWebResourceResponse(body.Get(), 200, L"OK",
                                                          policy.c_str(), &response);
    } else if (requested_ && network_enabled_ && context != COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT &&
               !address.starts_with(preview_origin) &&
               (address.starts_with(L"https://") || address.starts_with(L"http://") ||
                address.starts_with(L"wss://") || address.starts_with(L"ws://"))) {
        return S_OK;
    } else {
        status = environment_->CreateWebResourceResponse(nullptr, 403, L"Forbidden",
                                                          L"", &response);
    }
    return FAILED(status) ? status : args->put_Response(response.Get());
}

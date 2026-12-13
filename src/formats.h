#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <variant>

enum class WebFormat { markdown, html, source, image, pdf, table };

struct RenderedPage {
    std::wstring html;
    WebFormat format;
    // Share large pre-encoded pages between the document and the WebView.
    std::shared_ptr<const std::string> utf8_html{};
};

struct PreviewDocument {
    std::wstring source;
    bool has_rendered_view = false;
    std::optional<RenderedPage> rendered_page;
    std::optional<RenderedPage> highlighted_source;
    std::wstring notice;
    std::string rtf;
};

std::variant<PreviewDocument, std::wstring> load_preview(const std::filesystem::path& path);

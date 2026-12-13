#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <variant>

enum class WebFormat { markdown, html, source, image };

struct RenderedPage {
    std::wstring html;
    WebFormat format;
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

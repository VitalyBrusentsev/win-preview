#include "formats.h"
#include "preview_resource_ids.h"

#include <windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <string_view>
#include <utility>

namespace {

constexpr size_t render_limit = 1024 * 1024;
constexpr size_t preview_limit = 16 * render_limit;

void trim_partial_character(std::string& bytes) {
    if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
        const size_t high_byte = bytes.size() - (bytes.starts_with("\xff\xfe") ? 1 : 2);
        const auto high = static_cast<unsigned char>(bytes[high_byte]);
        if (high >= 0xd8 && high <= 0xdb) bytes.resize(bytes.size() - 2);
        return;
    }
    // A UTF-8 sequence can begin up to three bytes before the cutoff.
    for (size_t tail = 1; tail <= 3; ++tail) {
        const auto first = static_cast<unsigned char>(bytes[bytes.size() - tail]);
        if ((first & 0xc0) == 0x80) continue;
        if ((first >= 0xc2 && first <= 0xdf && tail < 2) ||
            (first >= 0xe0 && first <= 0xef && tail < 3) ||
            (first >= 0xf0 && first <= 0xf4)) {
            bytes.resize(bytes.size() - tail);
        }
        break;
    }
}

std::optional<std::wstring> from_multibyte(std::string_view bytes, UINT page, DWORD flags) {
    if (bytes.empty()) {
        return std::wstring{};
    }
    const int length = static_cast<int>(bytes.size());
    const int count = MultiByteToWideChar(page, flags, bytes.data(), length, nullptr, 0);
    if (!count) {
        return std::nullopt;
    }
    std::wstring decoded(count, L'\0');
    if (!MultiByteToWideChar(page, flags, bytes.data(), length, decoded.data(), count)) {
        return std::nullopt;
    }
    return decoded;
}

std::optional<std::wstring> decode(std::string_view bytes, bool allow_ansi) {
    if (bytes.starts_with("\xef\xbb\xbf")) {
        return from_multibyte(bytes.substr(3), CP_UTF8, MB_ERR_INVALID_CHARS);
    }
    const bool little_endian = bytes.starts_with("\xff\xfe");
    if (little_endian || bytes.starts_with("\xfe\xff")) {
        if (bytes.size() % 2 != 0) {
            return std::nullopt;
        }
        std::wstring decoded;
        decoded.reserve(bytes.size() / 2 - 1);
        for (size_t index = 2; index < bytes.size(); index += 2) {
            const auto low = static_cast<unsigned char>(bytes[index + !little_endian]);
            const auto high = static_cast<unsigned char>(bytes[index + little_endian]);
            decoded.push_back(static_cast<wchar_t>(low | (high << 8)));
        }
        if (!decoded.empty() &&
            !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, decoded.data(),
                                 static_cast<int>(decoded.size()), nullptr, 0, nullptr, nullptr)) {
            return std::nullopt;
        }
        return decoded;
    }

    auto decoded = from_multibyte(bytes, CP_UTF8, MB_ERR_INVALID_CHARS);
    if (!decoded && allow_ansi) {
        decoded = from_multibyte(bytes, CP_ACP, 0);
    }
    return decoded;
}

bool is_text(std::wstring_view text) {
    return std::ranges::none_of(text, [](wchar_t character) {
        return (character < 0x20 && character != L'\t' && character != L'\r' &&
                character != L'\n' && character != L'\f') || character == 0x7f;
    });
}

std::optional<std::string_view> resource_bytes(WORD id) {
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) {
        return std::nullopt;
    }
    const auto* data = static_cast<const char*>(LockResource(LoadResource(module, resource)));
    if (!data) {
        return std::nullopt;
    }
    return std::string_view(data, SizeofResource(module, resource));
}

std::optional<std::wstring> resource_text(WORD id) {
    const auto bytes = resource_bytes(id);
    if (!bytes) return std::nullopt;
    return from_multibyte(*bytes, CP_UTF8, MB_ERR_INVALID_CHARS);
}

std::variant<PreviewDocument, std::wstring> load_pdf(std::string_view bytes) {
    if (bytes.substr(0, 1024).find("%PDF-") == std::string_view::npos)
        return L"Invalid PDF header.";
    const auto bundle = resource_bytes(PDF_BUNDLE_RESOURCE);
    const auto worker = resource_bytes(PDF_WORKER_RESOURCE);
    const auto shell = resource_bytes(PDF_SHELL_RESOURCE);
    if (!bundle || !worker || !shell) return L"PDF viewer unavailable.";

    // Only the bundled code is executable. Encode the file as inert script data.
    const auto* data = reinterpret_cast<const BYTE*>(bytes.data());
    const auto size = static_cast<DWORD>(bytes.size());
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD count{};
    if (!CryptBinaryToStringA(data, size, flags, nullptr, &count)) return L"PDF encoding failed.";
    auto page = std::make_shared<std::string>();
    page->reserve(count + bundle->size() + worker->size() + shell->size() + 256);
    page->append(*shell);
    page->append("<script type=module>").append(*bundle).append("\n</script>");
    page->append("<script type=text/plain id=worker>").append(*worker).append("</script>");
    page->append("<script type=text/plain id=data>");
    const auto offset = page->size();
    page->resize(offset + count);
    if (!CryptBinaryToStringA(data, size, flags, page->data() + offset, &count))
        return L"PDF encoding failed.";
    page->resize(offset + count);
    page->append("</script>");
    PreviewDocument document;
    document.rendered_page = RenderedPage{{}, WebFormat::pdf, std::move(page)};
    return document;
}

void append_html_text(std::wstring& html, std::wstring_view text) {
    for (const wchar_t character : text) {
        switch (character) {
        case L'&': html += L"&amp;"; break;
        case L'<': html += L"&lt;"; break;
        case L'>': html += L"&gt;"; break;
        default: html += character; break;
        }
    }
}

const std::wstring& highlighting_assets() {
    static const auto assets = [] {
        const auto bundle = resource_text(HIGHLIGHT_BUNDLE_RESOURCE);
        const auto helper = resource_text(HIGHLIGHT_HELPER_RESOURCE);
        const auto light = resource_text(HIGHLIGHT_LIGHT_RESOURCE);
        const auto dark = resource_text(HIGHLIGHT_DARK_RESOURCE);
        if (!bundle || !helper || !light || !dark) {
            return std::wstring{};
        }
        return L"<script>" + *bundle + L"\n" + *helper + L"\n</script><style>" +
            *light + L"\n@media (prefers-color-scheme: dark) {" + *dark + L"}\n</style>";
    }();
    return assets;
}

std::optional<RenderedPage> render_markdown(std::wstring_view source) {
    static const auto bundle = resource_text(MARKDOWN_BUNDLE_RESOURCE);
    static const auto shell = resource_text(MARKDOWN_SHELL_RESOURCE);
    if (!bundle || !shell) {
        return std::nullopt;
    }
    std::wstring html = L"<!doctype html><meta charset=utf-8><script>" + *bundle +
        L"\n</script>" + highlighting_assets() + *shell + L"<div hidden id=markdown-source>";
    append_html_text(html, source);
    html += L"</div>";
    return RenderedPage{std::move(html), WebFormat::markdown};
}

std::optional<RenderedPage> render_html(std::wstring_view source) {
    return RenderedPage{std::wstring(source), WebFormat::html};
}

std::optional<RenderedPage> render_table(std::wstring_view source, bool tsv) {
    const auto shell = resource_bytes(TABLE_SHELL_RESOURCE);
    if (!shell) return std::nullopt;
    // Share a single UTF-8 response. Only & and < can start markup in text content.
    auto page = std::make_shared<std::string>(*shell);
    page->append(tsv ? "<div hidden id=data data-tsv>" : "<div hidden id=data>");
    const auto length = static_cast<int>(source.size());
    if (length) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, source.data(), length, nullptr, 0, nullptr, nullptr);
        if (!size) return std::nullopt;
        std::string bytes(size, 0);
        if (!WideCharToMultiByte(CP_UTF8, 0, source.data(), length, bytes.data(), size, nullptr, nullptr))
            return std::nullopt;
        page->reserve(page->size() + size + 6);
        for (char ch : bytes) {
            if (ch == '&') page->append("&amp;");
            else if (ch == '<') page->append("&lt;");
            else page->push_back(ch);
        }
    }
    page->append("</div>");
    return RenderedPage{{}, WebFormat::table, std::move(page)};
}

std::optional<RenderedPage> render_source(std::wstring_view source, std::wstring_view language) {
    static const auto shell = resource_text(SOURCE_SHELL_RESOURCE);
    if (!shell || highlighting_assets().empty()) {
        return std::nullopt;
    }
    std::wstring html = L"<!doctype html><meta charset=utf-8>" + highlighting_assets() +
        *shell + L"<pre><code id=source-code data-language=\"";
    html += language;
    html += L"\">";
    // Source stays inert, even for files that are executable in their rendered mode.
    append_html_text(html, source);
    html += L"</code></pre>";
    return RenderedPage{std::move(html), WebFormat::source};
}

struct ImageType {
    std::wstring_view extension;
    std::wstring_view mime;
};

constexpr ImageType images[] = {
    {L".png", L"image/png"}, {L".apng", L"image/apng"}, {L".jpg", L"image/jpeg"},
    {L".jpeg", L"image/jpeg"}, {L".jfif", L"image/jpeg"}, {L".bmp", L"image/bmp"},
    {L".gif", L"image/gif"}, {L".webp", L"image/webp"}, {L".avif", L"image/avif"},
    {L".ico", L"image/x-icon"}, {L".svg", L"image/svg+xml"}, {L".dxf", L""},
};

std::variant<PreviewDocument, std::wstring> load_image(const ImageType& type, std::string_view bytes) {
    static const auto shell = resource_text(IMAGE_SHELL_RESOURCE);
    if (!shell || bytes.empty()) return L"Could not load this image.";
    PreviewDocument document;
    const bool drawing = type.extension == L".dxf";
    document.has_rendered_view = drawing || type.extension == L".svg";
    if (document.has_rendered_view) {
        if (drawing && bytes.starts_with("AutoCAD Binary DXF")) return L"Binary DXF is unsupported.";
        auto source = decode(bytes, true);
        if (!source || source->find(L'\0') != std::wstring::npos) return L"Invalid vector file encoding.";
        document.source = std::move(*source);
        if (!drawing) document.highlighted_source = render_source(document.source, L"xml");
    }
    std::wstring page = L"<!doctype html><meta charset=utf-8>";
    if (drawing) {
        static const auto parser = resource_text(DXF_BUNDLE_RESOURCE);
        if (!parser) return L"DXF renderer unavailable.";
        page += L"<script>" + *parser + L"\n</script><div hidden id=drawing>";
        append_html_text(page, document.source);
        page += L"</div>";
    } else {
        // Image decoding keeps SVG scripts inert and preserves animated raster formats.
        const auto* data = reinterpret_cast<const BYTE*>(bytes.data());
        const DWORD size = static_cast<DWORD>(bytes.size());
        constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
        DWORD count{};
        if (!CryptBinaryToStringW(data, size, flags, nullptr, &count)) return L"Image encoding failed.";
        page += L"<img alt=\"\" src=\"data:";
        page += type.mime;
        page += L";base64,";
        const auto offset = page.size();
        page.resize(offset + count);
        if (!CryptBinaryToStringW(data, size, flags, page.data() + offset, &count)) {
            return L"Image encoding failed.";
        }
        page.resize(offset + count);
        page += L"\">";
    }
    page += *shell;
    document.rendered_page = RenderedPage{std::move(page), WebFormat::image};
    return document;
}

struct FormatHandler {
    std::wstring_view extension;
    std::optional<RenderedPage> (*render)(std::wstring_view);
};

constexpr FormatHandler formats[] = {
    {L".md", render_markdown}, {L".markdown", render_markdown},
    {L".html", render_html}, {L".htm", render_html},
};
using SourceLanguage = std::pair<std::wstring_view, std::wstring_view>;
constexpr SourceLanguage source_languages[] = {
    {L".c", L"c"}, {L".h", L"cpp"}, {L".cpp", L"cpp"}, {L".cc", L"cpp"},
    {L".cxx", L"cpp"}, {L".hpp", L"cpp"}, {L".hh", L"cpp"}, {L".hxx", L"cpp"},
    {L".cs", L"csharp"}, {L".fs", L"fsharp"}, {L".fsx", L"fsharp"}, {L".vb", L"vbnet"},
    {L".cmake", L"cmake"}, {L".mk", L"makefile"}, {L".dockerfile", L"dockerfile"},
    {L".bat", L"dos"}, {L".cmd", L"dos"}, {L".sh", L"bash"}, {L".bash", L"bash"},
    {L".ps1", L"powershell"}, {L".psm1", L"powershell"}, {L".psd1", L"powershell"},
    {L".py", L"python"}, {L".pyw", L"python"}, {L".rb", L"ruby"}, {L".lua", L"lua"},
    {L".pl", L"perl"}, {L".pm", L"perl"}, {L".php", L"php"}, {L".r", L"r"},
    {L".go", L"go"}, {L".rs", L"rust"}, {L".hs", L"haskell"}, {L".nix", L"nix"},
    {L".java", L"java"}, {L".kt", L"kotlin"}, {L".kts", L"kotlin"}, {L".swift", L"swift"},
    {L".m", L"objectivec"}, {L".mm", L"objectivec"}, {L".sql", L"sql"},
    {L".glsl", L"glsl"}, {L".vert", L"glsl"}, {L".frag", L"glsl"}, {L".wat", L"wasm"},
    {L".js", L"javascript"}, {L".jsx", L"javascript"}, {L".mjs", L"javascript"},
    {L".cjs", L"javascript"}, {L".ts", L"typescript"}, {L".tsx", L"typescript"},
    {L".mts", L"typescript"}, {L".cts", L"typescript"},
    {L".html", L"xml"}, {L".htm", L"xml"}, {L".xml", L"xml"}, {L".xhtml", L"xml"},
    {L".css", L"css"}, {L".scss", L"scss"}, {L".less", L"less"},
    {L".md", L"markdown"}, {L".markdown", L"markdown"},
    {L".json", L"json"}, {L".yaml", L"yaml"}, {L".yml", L"yaml"},
    {L".ini", L"ini"}, {L".toml", L"ini"}, {L".diff", L"diff"}, {L".patch", L"diff"},
    {L".graphql", L"graphql"}, {L".gql", L"graphql"}, {L".proto", L"protobuf"},
};
constexpr std::wstring_view text_extensions[] = {
    L".txt", L".log", L".csv", L".tsv", L".conf",
};

} // namespace

std::variant<PreviewDocument, std::wstring> load_preview(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    std::ranges::transform(extension, extension.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    const auto handler = std::ranges::find(formats, extension, &FormatHandler::extension);
    const bool web_format = handler != std::end(formats);
    const auto language_key = _wcsicmp(path.filename().c_str(), L"CMakeLists.txt") == 0
        ? std::wstring_view(L".cmake") : std::wstring_view(extension);
    const auto language = std::ranges::find(source_languages, language_key, &SourceLanguage::first);
    const bool has_language = language != std::end(source_languages);

    const auto image = std::ranges::find(images, extension, &ImageType::extension);
    const bool is_image = image != std::end(images);

    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return L"Could not open this file.";
    }
    std::string bytes;
    constexpr size_t chunk = 64 * 1024;
    const bool pdf = extension == L".pdf";
    const size_t limit = pdf ? 64 * render_limit : preview_limit;
    while (bytes.size() <= limit) {
        const size_t offset = bytes.size();
        const size_t count = std::min(chunk, limit + 1 - offset);
        bytes.resize(offset + count);
        stream.read(bytes.data() + offset, static_cast<std::streamsize>(count));
        if (stream.bad() || (stream.fail() && !stream.eof())) {
            return L"Could not read this file.";
        }
        bytes.resize(offset + static_cast<size_t>(stream.gcount()));
        if (stream.eof()) break;
    }
    const bool truncated = bytes.size() > limit;
    if (pdf) {
        if (truncated) return L"This PDF exceeds the 64 MiB preview limit.";
        return load_pdf(bytes);
    }
    if (truncated) {
        if (is_image) return L"This image exceeds the 16 MiB preview limit.";
        bytes.resize(preview_limit);
        trim_partial_character(bytes);
    }
    if (is_image) return load_image(*image, bytes);

    if (extension == L".rtf") {
        if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0, 3);
        auto source = decode(bytes, true);
        if (!source) return L"Cannot decode RTF source.";
        std::ranges::replace(*source, L'\0', L'\ufffd');
        PreviewDocument document;
        document.source = std::move(*source);
        if (truncated) {
            document.notice = L"Showing the first 16 MiB of RTF source.";
        } else if (bytes.starts_with("{\\rtf")) {
            document.has_rendered_view = true;
            document.rtf = std::move(bytes);
        } else {
            document.notice = L"Invalid RTF header. Showing source.";
        }
        return document;
    }

    const bool known_text = std::ranges::find(text_extensions, extension) != std::end(text_extensions);
    auto source = decode(bytes, has_language || known_text);
    const bool html = web_format && handler->render == render_html;
    if (!source || (!html && !is_text(*source))) {
        return L"No preview is available for this file.";
    }

    if (!truncated && (extension == L".csv" || extension == L".tsv")) {
        PreviewDocument table;
        table.source = std::move(*source);
        table.has_rendered_view = true;
        table.rendered_page = render_table(table.source, extension == L".tsv");
        return table;
    }

    auto rendered = web_format && bytes.size() <= render_limit && !truncated ? handler->render(*source) : std::nullopt;
    if (html) {
        // The WebView gets the decoded document verbatim. The native text control treats NUL as EOF.
        std::ranges::replace(*source, L'\0', L'\ufffd');
    }
    if (truncated || (bytes.size() > render_limit && (has_language || web_format))) {
        PreviewDocument plain;
        plain.source = std::move(*source);
        plain.notice = truncated ? L"Showing the first 16 MiB of this file." :
                                   L"Large file shown as plain text.";
        return plain;
    }
    auto highlighted = has_language ? render_source(*source, language->second) : std::nullopt;
    return PreviewDocument{std::move(*source), web_format, std::move(rendered), std::move(highlighted), {}, {}};
}

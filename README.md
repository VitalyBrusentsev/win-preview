# Win Preview

Select a file in Windows File Explorer and press **Space** to preview it. Press **Esc** to close. Win Preview runs in the notification area, where you can right-click its icon to quit.

## Supported formats

| Files | Preview |
| --- | --- |
| Text and logs | Selectable text in UTF-8, UTF-16 with a BOM, or the Windows code page for known text extensions |
| CSV and TSV | Scrollable table with pinned headers, resizable columns and a full cell view |
| Source code | Offline syntax highlighting by extension, including C++, C#, Python, JavaScript, TypeScript, PowerShell, JSON and YAML |
| Rich Text (.rtf) | Read-only Windows Rich Edit preview with document formatting |
| Markdown | Tables, task lists and syntax highlighting for labeled code fences |
| HTML | Interactive JavaScript with an optional **Network** switch |
| PDF | Continuous scrolling, page jumps, selectable text, zoom and fit to width with bundled Mozilla PDF.js |
| Raster images | PNG, APNG, JPEG, GIF, WebP, BMP, AVIF and ICO |
| SVG | Isolated image with scripts disabled |
| Text DXF | 2D model space with lines, polylines, arcs, circles, ellipses, basic text and block inserts. Other entities may be omitted. |

In text and source views, click the dotted rail or press **Ctrl+Shift+L** to toggle line numbers. Win Preview remembers the setting. Click a number to select the entire line, including wrapped text. Drag or Shift-click to select a range. Numbers are excluded from copied text.

Press **Ctrl+Tab** to switch between **Preview** and **Source** for CSV, TSV, RTF, Markdown, HTML, SVG and DXF. For images and drawings, scroll to zoom, drag to pan and double-click to reset.

**CSV and TSV tables**

- Click a cell to read its full contents. Drag across cells to select a range. The details pane shows the address, dimensions and total cell count, such as **A1:F3** · 3 × 6 = 18 cells selected.
- Click a row number or column header to select that row or column. Click **#** to select all data. **Copy as table** copies up to 2 million cells as an HTML table and tab-separated text, excluding pinned headers.
- Drag a column divider to resize. Clear **First row as header** for headerless files. CSV detects commas or semicolons. TSV defaults to tabs. Use **Delimiter** to override the choice.
- Only visible rows and columns plus a small buffer are drawn. Switching to **Source** and back keeps your place. Tables support up to 16,384 columns. Files over 16 MiB open as truncated source.

In a PDF, enter a page number and press **Enter** to jump. Click the zoom percentage to fit the page width again. PDFs open offline in read-only mode. Scripts, links and interactive forms are disabled. Password-protected PDFs and files over 64 MiB or 10,000 pages are unsupported.

Text previews show the first 16 MiB. RTF files over 16 MiB show only the first 16 MiB of source. Files over 1 MiB open as plain text when highlighting or HTML/Markdown rendering would otherwise apply. Images and drawings have a 16 MiB limit.

## Build and run

Use Windows x64, Visual Studio 2022 or Build Tools with the Desktop development with C++ workload, a Windows SDK and CMake 3.24 or newer. Tables, PDF, Markdown, HTML, images, drawings and syntax highlighting require the [WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) version 152 or newer.

From a Visual Studio Developer PowerShell, run the following in the project directory. The first configure downloads pinned dependencies from NuGet and npm.

```powershell
cmake --preset windows-x64
cmake --build --preset release
Start-Process .\build\x64\Release\WinPreview.exe
```

To preview a single file directly, run `.\build\x64\Release\WinPreview.exe .\README.md`.

## How it works

The C++20 Win32 app uses a keyboard hook to detect Space while Explorer's file list has focus. It asks the Windows Shell for the selected file. Plain text and RTF use Windows Rich Edit. Other previews use WebView2 with bundled renderers.

HTML runs in a sandbox with temporary storage. Network access starts off for each file. Enabling it reloads the page and lets scripts send requests under browser rules. Direct access to local files stays blocked. Embed assets in the file or use HTTP(S) URLs.

## Extending previews

- Register extensions, decoders and source languages in [formats.cpp](src/formats.cpp).
- Add Markdown plugins in [markdown_preview.html](src/markdown_preview.html). Source views and fences share [Highlight.js integration](src/code_highlighting.js).
- For a new web renderer, bundle its assets in [CMakeLists.txt](CMakeLists.txt) and [the resource template](src/preview_resources.rc.in). Use [image_preview.html](src/image_preview.html) as an example. Keep file data separate from executable scripts and review the [WebView2 policy](src/web_preview.cpp).

## License

[MIT](LICENSE). Bundled dependencies have their own [licenses and notices](THIRD_PARTY_NOTICES.txt).

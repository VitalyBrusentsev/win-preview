#pragma once

#include <windows.h>

#include <filesystem>
#include <optional>

struct ExplorerView {
    HWND frame;
    HWND focus;
};

std::optional<ExplorerView> focused_explorer_view();
std::optional<std::filesystem::path> selected_file(ExplorerView view);

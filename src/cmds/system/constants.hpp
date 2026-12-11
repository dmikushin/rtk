// Directories that are noise in a listing, shared by the filesystem filters.
#pragma once

#include <array>
#include <string_view>

namespace rtk::cmds::system::constants {

/// `pub const NOISE_DIRS: &[&str]` — a slice literal, so its C++ form is the
/// array itself (a `std::span` over it would have to name the array anyway).
inline constexpr std::array<std::string_view, 25> NOISE_DIRS = {
    "node_modules",
    ".git",
    "target",
    "__pycache__",
    ".next",
    "dist",
    "build",
    ".cache",
    ".turbo",
    ".vercel",
    ".pytest_cache",
    ".mypy_cache",
    ".tox",
    ".venv",
    "venv",
    "env",  // Python legacy virtualenv dir — noise. .env (dotenv) is intentionally NOT here: agents must see it.
    "coverage",
    ".nyc_output",
    ".DS_Store",
    "Thumbs.db",
    ".idea",
    ".vscode",
    ".vs",
    "*.egg-info",
    ".eggs",
};

}  // namespace rtk::cmds::system::constants

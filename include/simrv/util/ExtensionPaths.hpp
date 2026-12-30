/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Archlab, Science Tokyo
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace simrv::util {

enum class ExtensionKind : std::uint8_t {
    Device,
    Cfu,
    Parity,
    Any,
};

struct ExtensionSearchResult {
    std::optional<std::string> resolved_path;
    std::vector<std::filesystem::path> searched_dirs;
    std::vector<std::string> tried_names;
};

struct DiscoveredExtension {
    std::string name;
    std::filesystem::path path;
    std::filesystem::path search_dir;
};

/**
 * @brief Return the ordered, deduplicated list of directories SimRV searches for extensions.
 *
 * Precedence:
 *  1. $SIMRV_EXTENSION_PATH, then $SIMRV_PLUGIN_PATH
 *  2. <config_dir>/extensions, <config_dir>/plugins, <config_dir> (when provided)
 *  3. <exe_dir>/extensions, <exe_dir>/plugins, <exe_dir>,
 * <prefix>/lib{,64}/simrv/{extensions,plugins}
 *  4. $XDG_DATA_HOME/simrv/{extensions,plugins} (or ~/.local/share/simrv/...)
 *  5. ./extensions, ./plugins, .
 *  6. /usr/local/lib/simrv/{extensions,plugins}, /usr/lib/simrv/{extensions,plugins}
 */
[[nodiscard]] auto extension_search_dirs(const std::filesystem::path& config_dir = {})
    -> std::vector<std::filesystem::path>;

/**
 * @brief Resolve a logical extension name or filesystem path to a canonical shared-library path.
 */
[[nodiscard]] auto resolve_extension_path(std::string_view name_or_path,
                                          ExtensionKind kind = ExtensionKind::Any,
                                          const std::filesystem::path& config_dir = {})
    -> ExtensionSearchResult;

/**
 * @brief Format a clear diagnostic listing the directories and filenames searched on failure.
 */
[[nodiscard]] auto format_extension_not_found(std::string_view target,
                                              const ExtensionSearchResult& result) -> std::string;

/**
 * @brief List shared libraries (.so / .dylib) discovered across the effective search directories.
 */
[[nodiscard]] auto list_available_extensions(const std::filesystem::path& config_dir = {})
    -> std::vector<DiscoveredExtension>;

}  // namespace simrv::util

/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Archlab, Science Tokyo
 */
#include "simrv/util/ExtensionPaths.hpp"

#include <array>
#include <cstdlib>
#include <format>
#include <set>
#include <sstream>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace simrv::util {

namespace {

namespace fs = std::filesystem;

auto append_unique_dir(std::vector<fs::path>& dirs, std::set<std::string>& seen,
                       const fs::path& dir) -> void {
    if (dir.empty()) return;
    const std::string key = dir.lexically_normal().string();
    if (seen.insert(key).second) {
        dirs.push_back(dir);
    }
}

auto append_env_dirs(std::vector<fs::path>& dirs, std::set<std::string>& seen, const char* env_name)
    -> void {
    const char* raw = std::getenv(env_name);
    if (raw == nullptr || *raw == '\0') return;
    std::string_view sv(raw);
    std::size_t start = 0;
    while (start < sv.size()) {
        std::size_t end = sv.find(':', start);
        if (end == std::string_view::npos) end = sv.size();
        const auto entry = sv.substr(start, end - start);
        if (!entry.empty()) {
            append_unique_dir(dirs, seen, fs::path(std::string(entry)));
        }
        start = end + 1;
    }
}

auto executable_dir() -> std::optional<fs::path> {
    std::error_code ec;
#if defined(__linux__)
    if (fs::exists("/proc/self/exe", ec)) {
        const auto exe = fs::read_symlink("/proc/self/exe", ec);
        if (!ec && !exe.empty()) return exe.parent_path();
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            return fs::path(buf.c_str()).parent_path();
        }
    }
#endif
    return std::nullopt;
}

auto user_data_dir() -> std::optional<fs::path> {
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        return fs::path(xdg);
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return fs::path(home) / ".local" / "share";
    }
    return std::nullopt;
}

auto is_shared_lib(const fs::path& path) -> bool {
    const auto ext = path.extension().string();
    return ext == ".so" || ext == ".dylib";
}

auto candidate_names(std::string_view base) -> std::vector<std::string> {
    std::vector<std::string> candidates;
    const std::string name(base);
    candidates.push_back(name);
#if defined(__APPLE__)
    constexpr std::array<std::string_view, 2> kExts = {".dylib", ".so"};
#else
    constexpr std::array<std::string_view, 2> kExts = {".so", ".dylib"};
#endif
    for (const auto ext : kExts) {
        if (!base.ends_with(ext)) {
            candidates.push_back(name + std::string(ext));
            candidates.push_back("lib" + name + std::string(ext));
            candidates.push_back("libsimrv-" + name + std::string(ext));
        }
    }
    return candidates;
}

}  // namespace

auto extension_search_dirs(const fs::path& config_dir) -> std::vector<fs::path> {
    std::vector<fs::path> dirs;
    std::set<std::string> seen;
    std::error_code ec;

    // 1. Explicit environment overrides take highest precedence.
    append_env_dirs(dirs, seen, "SIMRV_EXTENSION_PATH");
    append_env_dirs(dirs, seen, "SIMRV_PLUGIN_PATH");

    // 2. Config-relative directories (when loaded via --config).
    if (!config_dir.empty()) {
        append_unique_dir(dirs, seen, config_dir / "extensions");
        append_unique_dir(dirs, seen, config_dir / "plugins");
        append_unique_dir(dirs, seen, config_dir);
    }

    // 3. Executable-relative directories.
    if (const auto exe_dir = executable_dir()) {
        const auto prefix = exe_dir->parent_path();
        append_unique_dir(dirs, seen, *exe_dir / "extensions");
        append_unique_dir(dirs, seen, *exe_dir / "plugins");
        append_unique_dir(dirs, seen, *exe_dir);
        if (!prefix.empty()) {
            append_unique_dir(dirs, seen, prefix / "lib" / "simrv" / "extensions");
            append_unique_dir(dirs, seen, prefix / "lib64" / "simrv" / "extensions");
            append_unique_dir(dirs, seen, prefix / "lib" / "simrv" / "plugins");
            append_unique_dir(dirs, seen, prefix / "lib64" / "simrv" / "plugins");
        }
    }

    // 4. User data directories.
    if (const auto data = user_data_dir()) {
        append_unique_dir(dirs, seen, *data / "simrv" / "extensions");
        append_unique_dir(dirs, seen, *data / "simrv" / "plugins");
    }

    // 5. Current working directory.
    const fs::path cwd = fs::current_path(ec);
    if (!ec && !cwd.empty()) {
        append_unique_dir(dirs, seen, cwd / "extensions");
        append_unique_dir(dirs, seen, cwd / "plugins");
        append_unique_dir(dirs, seen, cwd);
    }

    // 6. System directories.
    append_unique_dir(dirs, seen, fs::path("/usr/local/lib/simrv/extensions"));
    append_unique_dir(dirs, seen, fs::path("/usr/lib/simrv/extensions"));
    append_unique_dir(dirs, seen, fs::path("/usr/local/lib/simrv/plugins"));
    append_unique_dir(dirs, seen, fs::path("/usr/lib/simrv/plugins"));

    return dirs;
}

auto resolve_extension_path(std::string_view name_or_path, ExtensionKind /*kind*/,
                            const fs::path& config_dir) -> ExtensionSearchResult {
    ExtensionSearchResult result{};
    if (name_or_path.empty()) return result;

    std::error_code ec;
    const fs::path raw_path(name_or_path);

    // Direct path check: config-relative first (for relative paths), then as given (CWD / abs).
    if (!config_dir.empty() && raw_path.is_relative()) {
        const auto cfg_candidate = config_dir / raw_path;
        if (fs::exists(cfg_candidate, ec) && !fs::is_directory(cfg_candidate, ec)) {
            const auto canon = fs::canonical(cfg_candidate, ec);
            result.resolved_path = ec ? cfg_candidate.string() : canon.string();
            return result;
        }
    }
    if (fs::exists(raw_path, ec) && !fs::is_directory(raw_path, ec)) {
        const auto canon = fs::canonical(raw_path, ec);
        result.resolved_path = ec ? raw_path.string() : canon.string();
        return result;
    }

    result.searched_dirs = extension_search_dirs(config_dir);
    result.tried_names = candidate_names(name_or_path);

    for (const auto& dir : result.searched_dirs) {
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;
        for (const auto& candidate : result.tried_names) {
            const auto target = dir / candidate;
            if (fs::exists(target, ec) && !fs::is_directory(target, ec)) {
                const auto canon = fs::canonical(target, ec);
                result.resolved_path = ec ? target.string() : canon.string();
                return result;
            }
        }
    }

    return result;
}

auto format_extension_not_found(std::string_view target, const ExtensionSearchResult& result)
    -> std::string {
    std::ostringstream out;
    out << "Extension '" << target << "' not found.\n";
    if (!result.tried_names.empty()) {
        out << "  Tried names:";
        for (const auto& name : result.tried_names) out << ' ' << name;
        out << '\n';
    }
    if (!result.searched_dirs.empty()) {
        out << "  Searched directories:\n";
        std::error_code ec;
        for (const auto& dir : result.searched_dirs) {
            const bool exists = fs::exists(dir, ec) && fs::is_directory(dir, ec);
            out << "    - " << dir.string() << (exists ? "" : " (missing)") << '\n';
        }
    }
    out << "  Hint: set SIMRV_EXTENSION_PATH=/path/to/extensions, pass an explicit file path, "
           "or run 'simrv doctor' / 'simrv-tools extensions list'.";
    return out.str();
}

auto list_available_extensions(const fs::path& config_dir) -> std::vector<DiscoveredExtension> {
    std::vector<DiscoveredExtension> found;
    std::set<std::string> seen_files;
    std::error_code ec;

    for (const auto& dir : extension_search_dirs(config_dir)) {
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) && !entry.is_symlink(ec)) continue;
            const auto& path = entry.path();
            if (!is_shared_lib(path)) continue;
            const auto canon = fs::canonical(path, ec);
            const std::string key = ec ? path.string() : canon.string();
            if (seen_files.insert(key).second) {
                found.push_back(DiscoveredExtension{
                    .name = path.filename().string(),
                    .path = ec ? path : canon,
                    .search_dir = dir,
                });
            }
        }
    }
    return found;
}

}  // namespace simrv::util

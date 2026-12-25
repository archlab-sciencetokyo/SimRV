/**
 * @file InspectorPaneCache.cpp
 * @brief Implements Cache Statistics and Set & Way Inspector for TUI Left Pane.
 */
#include <algorithm>
#include <format>
#include <string>

#include "simrv/core/Cpu.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/memory/Bus.hpp"
#include "simrv/memory/CoherenceHub.hpp"
#include "simrv/memory/MemorySubsystem.hpp"
#include "simrv/tui/TuiTheme.hpp"
#include "simrv/tui/panels/InspectorPane.hpp"
#include "simrv/util/FormatUtil.hpp"

namespace simrv::tui {

namespace {

auto render_cache_way_row(const simrv::core::CPU& cpu, int way_idx, int inspect_set,
                          int inspect_way, int inspect_type, int width) -> std::string {
    auto const& ic = cpu.icache;
    auto const& dc = cpu.dcache;
    auto set_idx = static_cast<uint32_t>(inspect_set);
    auto way_u32 = static_cast<uint32_t>(way_idx);
    bool is_selected_way = (way_idx == inspect_way);
    bool is_icache = (inspect_type == 0);

    bool valid =
        is_icache ? ic.is_line_valid(set_idx, way_u32) : dc.is_line_valid(set_idx, way_u32);
    simrv::memory::MesiState coh =
        is_icache ? ic.get_line_state(set_idx, way_u32) : dc.get_line_state(set_idx, way_u32);
    const auto tag_entry = is_icache ? ic.get_line_tag_entry(set_idx, way_u32)
                                     : dc.get_line_tag_entry(set_idx, way_u32);
    const simrv::xlen::Address tag = tag_entry.raw;
    const char tag_domain = tag_entry.is_virtual() ? 'V' : 'P';
    uint64_t lru = is_icache ? ic.get_line_last_used(set_idx, way_u32)
                             : dc.get_line_last_used(set_idx, way_u32);

    uint32_t last_set = is_icache ? ic.last_accessed_set() : dc.last_accessed_set();
    bool last_hit = is_icache ? ic.last_access_was_hit() : dc.last_access_was_hit();
    uint32_t last_repl_set = is_icache ? ic.last_replaced_set() : dc.last_replaced_set();
    uint32_t last_repl_way = is_icache ? ic.last_replaced_way() : dc.last_replaced_way();

    bool is_replaced_way = (set_idx == last_repl_set && way_u32 == last_repl_way);

    std::string status_tag;
    if (!valid) {
        status_tag = std::format("{}INVALID\033[0m", kThemeMuted);
    } else if (framework::active_render_context().density == framework::Density::Compact ||
               width < 45) {
        status_tag = std::format("{}({})0x{:08x}…\033[0m", kThemeVal, tag_domain,
                                 static_cast<uint32_t>(tag));
    } else {
        status_tag = std::format("{}({})0x{:016x}\033[0m", kThemeVal, tag_domain, tag);
    }

    std::string cursor_marker =
        is_selected_way ? std::format("\033[1m{}▶\033[0m ", kThemeMint) : "  ";
    std::string way_str = is_selected_way ? std::format("\033[1;7mWay #{}\033[0m", way_idx)
                                          : std::format("{}Way #{}\033[0m", kThemeText, way_idx);

    std::string coh_tag;
    if (coh == simrv::memory::MesiState::Modified) {
        coh_tag = std::format("\033[1m{}[M ]\033[0m", kThemeCoral);
    } else if (coh == simrv::memory::MesiState::Exclusive) {
        coh_tag = std::format("\033[1m{}[E ]\033[0m", kThemePeach);
    } else if (coh == simrv::memory::MesiState::Shared) {
        coh_tag = std::format("\033[1m{}[S ]\033[0m", kThemeSky);
    } else {
        coh_tag = std::format("{}[I ]\033[0m", kThemeMuted);
    }

    bool is_pref = (!is_icache && dc.is_line_prefetched(set_idx, way_u32));
    std::string pref_str = is_pref ? std::format(" \033[1;36m[P]\033[0m") : "";

    std::string way_prefix = std::format(
        "{} {} [V:{}] Tag: {}{}", way_str, coh_tag,
        valid ? std::format("{}1\033[0m", kThemeMint) : std::format("{}0\033[0m", kThemeMuted),
        status_tag, pref_str);

    uint32_t last_hit_way_idx = is_icache ? ic.last_hit_way() : dc.last_hit_way();
    bool is_hit_way = (set_idx == last_set && last_hit && way_u32 == last_hit_way_idx);

    std::string highlight;
    if (is_hit_way) {
        highlight = std::format("  \033[1m{}◄ HIT\033[0m", kThemeMint);
    } else if (!last_hit && set_idx == last_set && is_replaced_way) {
        highlight =
            std::format("  \033[1m{}◄ MISS\033[0m {}▸ REPLACED\033[0m", kThemeCoral, kThemePeach);
    }

    std::string line_str;
    if (framework::active_render_context().density == framework::Density::Compact || width < 45) {
        line_str = std::format("{}{}", cursor_marker, way_prefix);
    } else {
        line_str = std::format("{}{}  LRU:{:<8}{}", cursor_marker, way_prefix, lru, highlight);
    }
    return format_to_width(line_str, width);
}

}  // namespace

auto InspectorPane::active_cache_set_count() const -> int {
    const auto count = cache_inspect_type_ == 0 ? machine_.primary_hart().icache.set_count()
                                                : machine_.primary_hart().dcache.set_count();
    return std::max(1, static_cast<int>(count));
}

auto InspectorPane::active_cache_way_count() const -> int {
    const auto count = cache_inspect_type_ == 0 ? machine_.primary_hart().icache.associativity()
                                                : machine_.primary_hart().dcache.associativity();
    return std::max(1, static_cast<int>(count));
}

void InspectorPane::select_next_cache_set(int delta) {
    const int count = active_cache_set_count();
    cache_inspect_set_ = (cache_inspect_set_ + (delta % count) + count) % count;
}

void InspectorPane::toggle_cache_inspect_type() {
    cache_inspect_type_ = 1 - cache_inspect_type_;
    cache_inspect_set_ %= active_cache_set_count();
    cache_inspect_way_ %= active_cache_way_count();
}

void InspectorPane::select_cache_way(int way) {
    if (way >= 0 && way < active_cache_way_count()) cache_inspect_way_ = way;
}

void InspectorPane::cycle_cache_way(int delta) {
    const int count = active_cache_way_count();
    cache_inspect_way_ = (cache_inspect_way_ + (delta % count) + count) % count;
}

auto InspectorPane::render_cache_stats(const simrv::core::CPU& cpu, int logical_row, int col_width,
                                       int right_width) -> std::string {
    int const width = col_width + right_width;
    if (!machine_.runtime_profile.is_cycle_mode()) {
        switch (logical_row) {
            case 0:
                return section_line("Cache — Not Available", width);
            case 2:
                return format_to_width(
                    std::format(" {}Cache simulation is disabled in high-performance mode.\033[0m",
                                kThemeMuted),
                    width);
            case 3:
                return format_to_width(
                    std::format(" {}Relaunch SimRV with {}--mode cycle-accurate\033[0m{} to "
                                "enable.\033[0m",
                                kThemeMuted, kThemeVal, kThemeMuted),
                    width);
            default:
                return format_to_width("", width);
        }
    }

    auto const& ic = cpu.icache;
    auto const& dc = cpu.dcache;

    auto make_bar = [](double ratio, int bar_width) -> std::string {
        int filled = static_cast<int>(ratio * bar_width);
        if (filled < 0) filled = 0;
        if (filled > bar_width) filled = bar_width;
        std::string bar = kThemeMint;
        for (int i = 0; i < filled; ++i) bar += "█";
        bar += kThemeMuted;
        for (int i = filled; i < bar_width; ++i) bar += "░";
        bar += "\033[0m";
        return bar;
    };

    switch (logical_row) {
        case 0:
            return section_line("Cache Hierarchy & Coherence (L1/L2/L3 MESI)", width);
        case 1: {
            uint64_t h = ic.hit_count(), m = ic.miss_count(), r = ic.replacement_count();
            uint64_t tot = h + m;
            double mr =
                (tot == 0) ? 0.0 : 100.0 * static_cast<double>(m) / static_cast<double>(tot);
            if (framework::active_render_context().density == framework::Density::Compact ||
                width < 50) {
                return format_to_width(
                    std::format(" {}L1I\033[0m H:{}{}\033[0m M:{}{}\033[0m MR:{}{:>4.1f}%\033[0m",
                                kThemeText, kThemeMint, simrv::util::format_scaled(h), kThemeCoral,
                                simrv::util::format_scaled(m), kThemePeach, mr),
                    width);
            }
            return format_to_width(
                std::format(" {}L1 ICache\033[0m Hits: {}{:<7}\033[0m Miss: {}{:<6}\033[0m MR: "
                            "{}{:>5.1f}%\033[0m Evict: {}{:<5}\033[0m",
                            kThemeText, kThemeMint, simrv::util::format_with_commas(h), kThemeCoral,
                            simrv::util::format_with_commas(m), kThemePeach, mr, kThemeSky,
                            simrv::util::format_with_commas(r)),
                width);
        }
        case 2: {
            uint64_t h = dc.hit_count(), m = dc.miss_count(), r = dc.replacement_count();
            uint64_t tot = h + m;
            double mr =
                (tot == 0) ? 0.0 : 100.0 * static_cast<double>(m) / static_cast<double>(tot);
            if (framework::active_render_context().density == framework::Density::Compact ||
                width < 50) {
                return format_to_width(
                    std::format(" {}L1D\033[0m H:{}{}\033[0m M:{}{}\033[0m MR:{}{:>4.1f}%\033[0m",
                                kThemeText, kThemeMint, simrv::util::format_scaled(h), kThemeCoral,
                                simrv::util::format_scaled(m), kThemePeach, mr),
                    width);
            }
            return format_to_width(
                std::format(" {}L1 DCache\033[0m Hits: {}{:<7}\033[0m Miss: {}{:<6}\033[0m MR: "
                            "{}{:>5.1f}%\033[0m Evict: {}{:<5}\033[0m",
                            kThemeText, kThemeMint, simrv::util::format_with_commas(h), kThemeCoral,
                            simrv::util::format_with_commas(m), kThemePeach, mr, kThemeSky,
                            simrv::util::format_with_commas(r)),
                width);
        }
        case 3: {
            const auto& coh = machine_.memory().system_bus().coherence_hub();
            const auto& l3 = coh.l3_cache();
            uint64_t l3_h = l3.hit_count(), l3_m = l3.miss_count();
            uint64_t l3_tot = l3_h + l3_m;
            double l3_ratio =
                (l3_tot == 0) ? 1.0 : static_cast<double>(l3_h) / static_cast<double>(l3_tot);

            uint64_t dh = dc.hit_count(), dm = dc.miss_count();
            uint64_t dtot = dh + dm;
            double dratio = (dtot == 0) ? 1.0 : static_cast<double>(dh) / static_cast<double>(dtot);

            if (framework::active_render_context().density == framework::Density::Compact ||
                width < 45) {
                int bar_w = std::max(3, (width - 24) / 2);
                std::string dbar = make_bar(dratio, bar_w);
                std::string l3bar = make_bar(l3_ratio, bar_w);
                return format_to_width(
                    std::format(" {}L1\033[0m[{}]{:>4.0f}% {}L3\033[0m[{}]{:>4.0f}%", kThemeText,
                                dbar, dratio * 100.0, kThemeText, l3bar, l3_ratio * 100.0),
                    width);
            }
            int bar_w = std::max(4, (width - 46) / 2);
            std::string dbar = make_bar(dratio, bar_w);
            std::string l3bar = make_bar(l3_ratio, bar_w);
            return format_to_width(
                std::format(" {}L1D\033[0m [{}] {:>5.1f}%  │  {}L3 LLC\033[0m [{}] {:>5.1f}%",
                            kThemeText, dbar, dratio * 100.0, kThemeText, l3bar, l3_ratio * 100.0),
                width);
        }
        case 4: {
            std::string target_name = (cache_inspect_type_ == 0) ? "L1 ICache" : "L1 DCache";
            return section_line(
                std::format("Set & Way Inspector — {} Set #{:02d} (0-{:02d})", target_name,
                            cache_inspect_set_, active_cache_set_count() - 1),
                width);
        }
        case 5:
            return format_to_width(
                std::format(" {}Use \033[1m{}[↑/↓]\033[0m{} Way, "
                            "\033[1m{}[←/→]\033[0m{} Set\033[0m",
                            kThemeMuted, kThemeSky, kThemeMuted, kThemeSky, kThemeMuted),
                width);
        case 6:
        case 7:
        case 8:
        case 9:
            if (logical_row - 6 >= active_cache_way_count()) return format_to_width("", width);
            return render_cache_way_row(cpu, logical_row - 6, cache_inspect_set_,
                                        cache_inspect_way_, cache_inspect_type_, width);
        case 10: {
            auto set_idx = static_cast<uint32_t>(cache_inspect_set_);
            auto way_idx = static_cast<uint32_t>(cache_inspect_way_);
            bool is_icache = (cache_inspect_type_ == 0);
            const auto* line_data =
                is_icache ? ic.get_line_data(set_idx, way_idx) : dc.get_line_data(set_idx, way_idx);
            bool valid =
                is_icache ? ic.is_line_valid(set_idx, way_idx) : dc.is_line_valid(set_idx, way_idx);

            std::string hex_str;
            if (line_data != nullptr && valid) {
                for (size_t b = 0; b < 16 && b < line_data->size(); ++b) {
                    auto byte_val = std::to_integer<uint8_t>(line_data->at(b));
                    hex_str += std::format("{}{:02x} ", kThemeVal, byte_val);
                }
                return format_to_width(
                    std::format(" {}Data (Way #{}): {}\033[0m", kThemeText, way_idx, hex_str),
                    width);
            }
            return format_to_width(std::format(" {}Data (Way #{}): {}<Empty / Invalid Line>\033[0m",
                                               kThemeText, way_idx, kThemeMuted),
                                   width);
        }
        case 11:
            return section_line("Set Occupancy Map & Replacement Log", width);
        case 12:
        case 13:
        case 14: {
            int const sets_per_row = std::max(2, std::min(6, (width - 4) / 13));
            int const visible_sets = 3 * sets_per_row;
            int const base_set = (cache_inspect_set_ / visible_sets) * visible_sets +
                                 (logical_row - 12) * sets_per_row;
            bool is_ic = (cache_inspect_type_ == 0);
            const auto& target_cache =
                is_ic ? static_cast<const simrv::cache::BaseCache<1024, 64, 8>&>(ic)
                      : static_cast<const simrv::cache::BaseCache<1024, 64, 8>&>(dc);

            std::string sets_row;
            for (int s = base_set;
                 s < base_set + sets_per_row && s < static_cast<int>(target_cache.set_count());
                 ++s) {
                bool const is_selected = (s == cache_inspect_set_);
                bool const is_last = (static_cast<uint32_t>(s) == target_cache.last_accessed_set());
                bool const was_hit = target_cache.last_access_was_hit();

                std::string set_prefix;
                if (is_selected) {
                    set_prefix = std::format("\033[1;7m{:02d}\033[0m:[", s);
                } else if (is_last) {
                    set_prefix = was_hit ? std::format("\033[1m{}{:02d}:\033[0m[", kThemeMint, s)
                                         : std::format("\033[1m{}{:02d}:\033[0m[", kThemeCoral, s);
                } else {
                    set_prefix = std::format("{}{:02d}:\033[0m[", kThemeMuted, s);
                }

                std::string s_str = set_prefix;
                for (uint32_t w = 0; w < target_cache.associativity(); ++w) {
                    s_str += target_cache.is_line_valid(s, w)
                                 ? std::format("{}#\033[0m", kThemeMint)
                                 : std::format("{}.\033[0m", kThemeMuted);
                }
                s_str += "]";
                sets_row += s_str + " ";
            }
            return format_to_width("  " + sets_row, width);
        }
        case 15: {
            bool is_ic = (cache_inspect_type_ == 0);
            const auto& cache = is_ic
                                    ? static_cast<const simrv::cache::BaseCache<1024, 64, 8>&>(ic)
                                    : static_cast<const simrv::cache::BaseCache<1024, 64, 8>&>(dc);
            const auto ev_entry = cache.last_evicted_tag_entry();
            std::string ev_str =
                ev_entry.is_invalid()
                    ? "None"
                    : std::format("({})0x{:016x}", ev_entry.is_virtual() ? 'V' : 'P', ev_entry.raw);
            uint32_t r_set = cache.last_replaced_set();
            uint32_t r_way = cache.last_replaced_way();
            std::string r_loc =
                (r_set == 0xFFFFFFFF) ? "None" : std::format("Set #{}, Way #{}", r_set, r_way);

            return format_to_width(
                std::format(" {}Last Evicted Tag:\033[0m {}  │  {}Location:\033[0m {}", kThemeText,
                            ev_str, kThemeText, r_loc),
                width);
        }
        case 16: {
            uint64_t pf_iss = dc.prefetcher().prefetches_issued();
            uint64_t pf_hit = dc.prefetcher().prefetch_hits();
            double pf_rate =
                (pf_iss == 0) ? 0.0
                              : 100.0 * static_cast<double>(pf_hit) / static_cast<double>(pf_iss);
            if (framework::active_render_context().density == framework::Density::Compact ||
                width < 55) {
                return format_to_width(
                    std::format(
                        " {}HW Prefetch:\033[0m Iss:{}{}\033[0m Hit:{}{}\033[0m ({:>4.1f}%)",
                        kThemeText, kThemeMint, simrv::util::format_scaled(pf_iss), kThemeSky,
                        simrv::util::format_scaled(pf_hit), pf_rate),
                    width);
            }
            return format_to_width(
                std::format(" {}Hardware Prefetcher:\033[0m Lookahead: {}8 streams\033[0m │ "
                            "Issued: {}{:<6}\033[0m │ Hits: {}{:<6}\033[0m ({:>4.1f}%)",
                            kThemeText, kThemeMint, kThemeText,
                            simrv::util::format_with_commas(pf_iss), kThemeSky,
                            simrv::util::format_with_commas(pf_hit), pf_rate),
                width);
        }
        default:
            return format_to_width("", width);
    }
}

}  // namespace simrv::tui

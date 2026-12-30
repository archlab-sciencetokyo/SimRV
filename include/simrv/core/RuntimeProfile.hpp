/**
 * @file RuntimeProfile.hpp
 * @brief Resolved runtime policy shared by command-line, core, and UI code.
 */
#pragma once

#include <optional>
#include <string_view>

namespace simrv::core {

enum class ExecutionMode : unsigned char {
    InstructionAccurate,
    CycleAccurate,
};
enum class InteractionMode : unsigned char { Cli, Tui };

[[nodiscard]] constexpr auto is_cycle_mode(ExecutionMode mode) noexcept -> bool {
    return mode == ExecutionMode::CycleAccurate;
}

[[nodiscard]] constexpr auto execution_mode_name(ExecutionMode mode) noexcept -> std::string_view {
    return mode == ExecutionMode::CycleAccurate ? "cycle-accurate" : "instruction-accurate";
}

struct ParsedExecutionMode {
    ExecutionMode mode = ExecutionMode::InstructionAccurate;
    bool detailed = false;
};

namespace detail {
[[nodiscard]] constexpr auto ascii_iequals(std::string_view lhs, std::string_view rhs) noexcept
    -> bool {
    if (lhs.size() != rhs.size()) return false;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        auto lc = static_cast<unsigned char>(lhs[i]);
        auto rc = static_cast<unsigned char>(rhs[i]);
        if (lc >= 'A' && lc <= 'Z') lc = static_cast<unsigned char>(lc + ('a' - 'A'));
        if (rc >= 'A' && rc <= 'Z') rc = static_cast<unsigned char>(rc + ('a' - 'A'));
        if (lc != rc) return false;
    }
    return true;
}
}  // namespace detail

[[nodiscard]] constexpr auto parse_execution_mode(std::string_view value) noexcept
    -> std::optional<ParsedExecutionMode> {
    if (detail::ascii_iequals(value, "instruction-accurate") ||
        detail::ascii_iequals(value, "ia") || detail::ascii_iequals(value, "fast") ||
        detail::ascii_iequals(value, "instruction-fast")) {
        return ParsedExecutionMode{.mode = ExecutionMode::InstructionAccurate, .detailed = false};
    }
    if (detail::ascii_iequals(value, "detailed") ||
        detail::ascii_iequals(value, "instruction-detailed") ||
        detail::ascii_iequals(value, "instruction-observable")) {
        return ParsedExecutionMode{.mode = ExecutionMode::InstructionAccurate, .detailed = true};
    }
    if (detail::ascii_iequals(value, "cycle-accurate") || detail::ascii_iequals(value, "ca") ||
        detail::ascii_iequals(value, "cycle-fast") ||
        detail::ascii_iequals(value, "cycle-observable")) {
        return ParsedExecutionMode{.mode = ExecutionMode::CycleAccurate, .detailed = false};
    }
    return std::nullopt;
}

struct RuntimeProfile {
    ExecutionMode mode = ExecutionMode::InstructionAccurate;
    InteractionMode interaction = InteractionMode::Cli;
    bool detailed = false;  // Disables IA fast-batching (per-instruction dispatch).
    bool tracing = false;
    bool lockstep = false;
    bool gdb = false;

    [[nodiscard]] constexpr auto is_cycle_mode() const noexcept -> bool {
        return mode == ExecutionMode::CycleAccurate;
    }
    [[nodiscard]] constexpr auto is_instruction_mode() const noexcept -> bool {
        return !is_cycle_mode();
    }
    [[nodiscard]] constexpr auto is_instruction_fast() const noexcept -> bool {
        return is_instruction_mode() && !detailed && !tracing && !lockstep;
    }
    [[nodiscard]] constexpr auto records_cycle_history() const noexcept -> bool {
        // Record pipeline snapshots whenever CA mode has an interactive or GDB client.
        return is_cycle_mode() && (interaction == InteractionMode::Tui || gdb);
    }
    [[nodiscard]] constexpr auto allows_fast_batch() const noexcept -> bool {
        // TUI allows sampled fast-batching in IA unless detailed/tracing/lockstep is active.
        return is_instruction_mode() && !detailed && !tracing && !lockstep;
    }
    // Host-cache discovery is diagnostic; batching remains fixed by interaction mode.
    [[nodiscard]] constexpr auto fast_batch_quantum() const noexcept -> unsigned {
        return interaction == InteractionMode::Tui ? 2048U : 65536U;
    }
    [[nodiscard]] constexpr auto execution_name() const noexcept -> std::string_view {
        return execution_mode_name(mode);
    }
    [[nodiscard]] constexpr auto interaction_name() const noexcept -> std::string_view {
        switch (interaction) {
            case InteractionMode::Cli:
                return "CLI";
            case InteractionMode::Tui:
                return "TUI";
        }
        return "unknown";
    }
};

}  // namespace simrv::core

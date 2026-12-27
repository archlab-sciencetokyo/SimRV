/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Archlab, Science Tokyo
 */

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <numeric>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include "simrv/core/BuildInfo.hpp"
#include "simrv/util/BenchmarkRunner.hpp"
#include "simrv/util/CliParser.hpp"
#include "simrv/util/Json.hpp"

namespace {

namespace fs = std::filesystem;

void print_help(const char* prog) {
    std::println("SimRV Native Benchmarking & Comparison Suite");
    std::println("Usage:");
    std::println("  {} [options] <elf-file | suite-name>", prog);
    std::println("  {} compare <baseline.json> <candidate.json>", prog);
    std::println("\nBenchmark Execution Options:");
    std::println("  --runs <N>            Number of measured runs (default: 5)");
    std::println("  --warmup <N>          Number of warmup runs (default: 1)");
    std::println(
        "  --mode <MODE>         instruction-accurate (default; aliases: ia, fast, detailed) or "
        "cycle-accurate (ca)");
    std::println("  --ia                  Shorthand for --mode instruction-accurate");
    std::println("  --ca                  Shorthand for --mode cycle-accurate");
    std::println("  --detailed            Disable instruction-accurate fast-batching");
    std::println("  --nanobench           High-precision in-process microbenchmarks (nanobench)");
    std::println(
        "  --spike [PATH]        Compare against Spike ISA simulator (auto-detects if omitted)");
    std::println("  --suite <NAME>        Run standard suite (e.g. realworld)");
    std::println("  -e, --limit <N>       Instruction execution limit");
    std::println("  --isa <ISA>           Guest ISA string override (e.g. rv64gc, rv64gcv)");
    std::println("  --vlen <N>            Vector register length in bits");
    std::println("  --json <PATH>         Export benchmark metrics to JSON file");
    std::println("  --simrv <PATH>        SimRV executable for process-level comparisons");
    std::println("  --cpu <N>             Pin both comparison processes to CPU N (Linux)");
    std::println("  --version             Show SimRV version and exit");
    std::println("  compare ... --allow-incompatible  Override report compatibility checks");
    std::println("  compare ... --allow-mode-change   Compare standalone fast and CA reports");
    std::println("\nComparison Mode:");
    std::println("  compare <A> <B>       Compare two benchmark JSON outputs and compute speedup");
    std::println("\nGeneral Options:");
    std::println("  -h, --help            Show this help message and exit");
}

template <typename Unsigned>
auto parse_unsigned(std::string_view text, Unsigned& value) -> bool {
    if (text.empty()) return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

auto report_mips(const simrv::util::Json& document) -> std::optional<double> {
    const simrv::util::Json* report = &document;
    if (const auto simrv = document.find("simrv"); simrv != document.end()) {
        if (!simrv->is_object()) return std::nullopt;
        report = &*simrv;
    }
    const auto mips = report->find("mips");
    if (mips == report->end()) return std::nullopt;

    const simrv::util::Json* value = &*mips;
    if (mips->is_object()) {
        auto median = mips->find("median");
        if (median != mips->end()) {
            value = &*median;
        } else {
            auto mean = mips->find("mean");
            if (mean == mips->end()) return std::nullopt;
            value = &*mean;
        }
    }
    if (!value->is_number()) return std::nullopt;
    const double result = value->get<double>();
    if (!std::isfinite(result) || result <= 0.0) return std::nullopt;
    return result;
}

auto report_stat(const simrv::util::Json& document, std::string_view metric,
                 std::string_view statistic) -> std::optional<double> {
    const auto simrv = document.find("simrv");
    if (simrv == document.end() || !simrv->is_object()) return std::nullopt;
    const auto values = simrv->find(metric);
    if (values == simrv->end() || !values->is_object()) return std::nullopt;
    const auto value = values->find(statistic);
    if (value == values->end() || !value->is_number()) return std::nullopt;
    const double result = value->get<double>();
    if (!std::isfinite(result) || result < 0.0) return std::nullopt;
    return result;
}

auto run_compare_mode(const std::string& file1, const std::string& file2, bool allow_incompatible,
                      bool allow_mode_change) -> int {
    std::ifstream in1(file1);
    std::ifstream in2(file2);

    if (!in1.is_open() || !in2.is_open()) {
        std::println(std::cerr, "Error: Unable to open benchmark JSON files for comparison");
        return 1;
    }

    simrv::util::Json baseline;
    simrv::util::Json candidate;
    try {
        baseline = simrv::util::Json::parse(in1);
        candidate = simrv::util::Json::parse(in2);
    } catch (const simrv::util::Json::parse_error& error) {
        std::println(std::cerr, "Error: Invalid benchmark JSON: {}", error.what());
        return 2;
    }
    const auto mips1 = report_mips(baseline);
    const auto mips2 = report_mips(candidate);
    if (!mips1 || !mips2) {
        std::println(std::cerr,
                     "Error: Benchmark reports must contain a positive simrv MIPS median or mean");
        return 2;
    }
    bool compatible = false;
    bool mode_comparison = false;
    try {
        const bool has_contract =
            baseline.value("schema_version", 0) == 3 && candidate.value("schema_version", 0) == 3 &&
            baseline.contains("contract") && candidate.contains("contract") &&
            baseline["contract"].is_object() && candidate["contract"].is_object();
        const auto baseline_hash = baseline.value("workload_sha256", std::string{});
        const auto candidate_hash = candidate.value("workload_sha256", std::string{});
        const auto baseline_host = baseline.value("host_fingerprint", std::string{});
        const auto candidate_host = candidate.value("host_fingerprint", std::string{});
        bool same_contract = false;
        if (has_contract && allow_mode_change) {
            auto baseline_contract = baseline["contract"];
            auto candidate_contract = candidate["contract"];
            const auto baseline_mode = baseline_contract.value("execution_mode", std::string{});
            const auto candidate_mode = candidate_contract.value("execution_mode", std::string{});
            const auto baseline_parsed = simrv::core::parse_execution_mode(baseline_mode);
            const auto candidate_parsed = simrv::core::parse_execution_mode(candidate_mode);
            const bool fast_ca_pair = baseline_parsed.has_value() && candidate_parsed.has_value() &&
                                      baseline_parsed->mode != candidate_parsed->mode;
            const bool standalone = !baseline.contains("spike") && !candidate.contains("spike") &&
                                    baseline_contract.value("timing_scope", std::string{}) ==
                                        "machine initialization and guest execution" &&
                                    candidate_contract.value("timing_scope", std::string{}) ==
                                        "machine initialization and guest execution";
            baseline_contract.erase("execution_mode");
            candidate_contract.erase("execution_mode");
            same_contract = fast_ca_pair && standalone && baseline_contract == candidate_contract;
            mode_comparison = same_contract;
        } else if (has_contract) {
            same_contract = baseline["contract"] == candidate["contract"];
        }
        compatible = has_contract && !baseline_hash.empty() && !baseline_host.empty() &&
                     same_contract && baseline_hash == candidate_hash &&
                     baseline_host == candidate_host;
    } catch (const simrv::util::Json::type_error&) {
        compatible = false;
    }
    if (!compatible && !allow_incompatible) {
        if (allow_mode_change) {
            std::println(std::cerr,
                         "Error: --allow-mode-change requires standalone fast and "
                         "cycle-accurate reports with all other workload and host metadata equal");
        } else {
            std::println(std::cerr,
                         "Error: reports have different or missing workload, run, host, or schema "
                         "metadata; use --allow-mode-change for standalone IA/CA reports or "
                         "--allow-incompatible for exploratory comparison");
        }
        return 2;
    }

    std::println(
        "\033[1;36m================================================================================"
        "\033[0m");
    std::println("  \033[1mSimRV Benchmark Comparison\033[0m");
    std::println(
        "\033[1;36m================================================================================"
        "\033[0m");
    std::println("  Baseline  : {}", file1);
    std::println("  Candidate : {}", file2);
    if (mode_comparison) {
        std::println("  Comparison: standalone fast versus cycle-accurate mode");
    }
    if (!compatible) std::println("  WARNING: incompatible reports explicitly allowed");

    const double speedup = *mips2 / *mips1;
    const double delta_pct = (speedup - 1.0) * 100.0;
    std::println("  Baseline Performance  : {:10.2f} MIPS", *mips1);
    std::println("  Candidate Performance : {:10.2f} MIPS", *mips2);
    std::println("  Speedup Ratio         : {:10.3f}x ({:+.2f}%)", speedup, delta_pct);
    const auto baseline_wall = report_stat(baseline, "wall_time_ms", "median");
    const auto candidate_wall = report_stat(candidate, "wall_time_ms", "median");
    if ((baseline_wall && *baseline_wall < 100.0) || (candidate_wall && *candidate_wall < 100.0)) {
        std::println("  Note: sub-100 ms samples are sensitive to startup and host scheduling.");
        std::println("        Increase workload duration for steadier throughput results.");
    }
    const auto baseline_cv = report_stat(baseline, "wall_time_ms", "cv_percent");
    const auto candidate_cv = report_stat(candidate, "wall_time_ms", "cv_percent");
    if ((baseline_cv && *baseline_cv > 5.0) || (candidate_cv && *candidate_cv > 5.0)) {
        std::println(
            "  Note: timing CV exceeds 5%; inspect host load and rerun before drawing"
            " conclusions.");
    }

    return 0;
}

const std::vector<std::string> kRealworldBenchmarks = {
    "aha-mont", "coremark", "dhrystone", "median", "memcpy", "mm",
    "multiply", "qsort",    "rsort",     "spmv",   "towers", "vvadd",
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_help(argv[0]);
        return 2;
    }

    std::string first_arg = argv[1];
    if (first_arg == "--version") {
        std::println("simrv-benchmark {}", simrv::buildinfo::kVersion);
        return 0;
    }
    if (first_arg == "-h" || first_arg == "--help") {
        print_help(argv[0]);
        return 0;
    }

    if (first_arg == "compare") {
        bool allow_incompatible = false;
        bool allow_mode_change = false;
        std::vector<std::string> paths;
        for (int i = 2; i < argc; ++i) {
            if (std::string_view(argv[i]) == "--allow-incompatible")
                allow_incompatible = true;
            else if (std::string_view(argv[i]) == "--allow-mode-change")
                allow_mode_change = true;
            else
                paths.emplace_back(argv[i]);
        }
        if (allow_incompatible && allow_mode_change) {
            std::println(std::cerr,
                         "Use either --allow-incompatible or --allow-mode-change, not both");
            return 2;
        }
        if (paths.size() != 2) {
            std::println(std::cerr,
                         "Usage: {} compare <baseline.json> <candidate.json> "
                         "[--allow-incompatible | --allow-mode-change]",
                         argv[0]);
            return 2;
        }
        return run_compare_mode(paths[0], paths[1], allow_incompatible, allow_mode_change);
    }

    std::string elf_path;
    std::string suite_name;
    std::string json_out;
    std::string spike_bin;
    bool enable_spike = false;
    bool enable_nanobench = false;
    std::string simrv_binary;
    std::optional<uint32_t> cpu_affinity;
    uint32_t runs = 5;
    uint32_t warmups = 1;
    uint64_t step_limit = 0;
    std::string isa_override;
    unsigned int vlen = 0;
    simrv::core::ExecutionMode mode = simrv::core::ExecutionMode::InstructionAccurate;
    bool detailed = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_help(argv[0]);
            return 0;
        } else if (arg == "--runs" && i + 1 < argc) {
            if (!parse_unsigned(argv[++i], runs) || runs == 0) {
                std::println(std::cerr, "--runs must be a positive integer");
                return 2;
            }
        } else if (arg == "--warmup" && i + 1 < argc) {
            if (!parse_unsigned(argv[++i], warmups)) {
                std::println(std::cerr, "--warmup must be a non-negative integer");
                return 2;
            }
        } else if (arg == "--json" && i + 1 < argc) {
            json_out = argv[++i];
        } else if (arg == "--simrv" && i + 1 < argc) {
            simrv_binary = argv[++i];
        } else if (arg == "--cpu" && i + 1 < argc) {
            uint32_t cpu = 0;
            if (!parse_unsigned(argv[++i], cpu)) {
                std::println(std::cerr, "--cpu must be a non-negative integer");
                return 2;
            }
            cpu_affinity = cpu;
        } else if (arg == "--ia") {
            mode = simrv::core::ExecutionMode::InstructionAccurate;
        } else if (arg == "--ca" || arg == "--cycle-accurate") {
            mode = simrv::core::ExecutionMode::CycleAccurate;
        } else if (arg == "--detailed") {
            detailed = true;
        } else if (arg == "--mode" && i + 1 < argc) {
            const std::string mode_str = argv[++i];
            const auto parsed = simrv::core::parse_execution_mode(mode_str);
            if (!parsed) {
                std::println(std::cerr,
                             "Invalid benchmark mode: {} (supported: instruction-accurate, "
                             "cycle-accurate; aliases: ia, ca, fast, detailed)",
                             mode_str);
                return 2;
            }
            mode = parsed->mode;
            if (parsed->detailed) detailed = true;
        } else if (arg == "--nanobench") {
            enable_nanobench = true;
        } else if (arg == "--spike") {
            enable_spike = true;
            if (i + 1 < argc && !std::string(argv[i + 1]).starts_with("-")) {
                spike_bin = argv[++i];
            } else {
                spike_bin = simrv::util::find_spike_binary();
            }
        } else if (arg == "--suite" && i + 1 < argc) {
            suite_name = argv[++i];
        } else if ((arg == "-e" || arg == "--limit" || arg == "--steps") && i + 1 < argc) {
            if (!parse_unsigned(argv[++i], step_limit)) {
                std::println(std::cerr, "{} must be a non-negative integer", arg);
                return 2;
            }
        } else if (arg == "--isa" && i + 1 < argc) {
            isa_override = argv[++i];
        } else if (arg == "--vlen" && i + 1 < argc) {
            if (!parse_unsigned(argv[++i], vlen) || vlen == 0) {
                std::println(std::cerr, "--vlen must be a positive integer");
                return 2;
            }
        } else if (!arg.starts_with("-") && elf_path.empty()) {
            elf_path = arg;
        } else {
            std::println(std::cerr, "Unknown or incomplete option: {}", arg);
            return 2;
        }
    }

    if (enable_spike && isa_override.empty()) {
        std::println(std::cerr,
                     "--spike comparisons require --isa so SimRV and Spike use the same ISA.");
        return 2;
    }
    if (cpu_affinity && !enable_spike) {
        std::println(std::cerr, "--cpu is available only for process-level --spike comparisons");
        return 2;
    }
#ifndef __linux__
    if (cpu_affinity) {
        std::println(std::cerr, "--cpu process affinity is supported only on Linux");
        return 2;
    }
#endif
    if (enable_spike && spike_bin.empty()) {
        spike_bin = simrv::util::find_spike_binary();
        if (spike_bin.empty()) {
            std::println(std::cerr,
                         "Error: Spike binary not found; cannot run requested comparison.");
            return 1;
        }
    }

    std::vector<std::string> targets;
    if (suite_name == "realworld") {
        targets = kRealworldBenchmarks;
    } else if (!elf_path.empty()) {
        targets.push_back(elf_path);
    } else {
        std::println(std::cerr, "Error: No guest ELF binary or suite specified for benchmarking.");
        print_help(argv[0]);
        return 2;
    }

    int overall_result = 0;
    for (const auto& target : targets) {
        std::string resolved = simrv::util::resolve_benchmark_elf(target);
        if (!fs::exists(resolved)) {
            std::println(std::cerr, "Error: Benchmark binary not found for '{}' (resolved: '{}')",
                         target, resolved);
            overall_result = 1;
            continue;
        }

        simrv::util::BenchmarkOptions opts;
        opts.fn_memimg = resolved;
        opts.fn_benchmark_elf = resolved;
        opts.benchmark_runs = runs;
        opts.benchmark_warmups = warmups;
        if (!json_out.empty() && targets.size() > 1) {
            const fs::path report_path(json_out);
            opts.benchmark_json_out =
                (report_path.parent_path() /
                 (report_path.stem().string() + "-" + fs::path(resolved).stem().string() +
                  report_path.extension().string()))
                    .string();
        } else {
            opts.benchmark_json_out = json_out;
        }
        opts.benchmark_spike_bin = enable_spike ? spike_bin : "";
        opts.benchmark_nanobench = enable_nanobench;
        opts.execution_mode = mode;
        opts.detailed = detailed;
        opts.explicit_cli_mode = true;
        opts.tuimode = false;
        if (step_limit > 0) {
            opts.fincnt = step_limit;
        }
        opts.benchmark_isa_str = isa_override;
        if (!simrv_binary.empty()) {
            opts.benchmark_simrv_bin = simrv_binary;
        } else {
            const auto sibling = fs::absolute(argv[0]).parent_path() / "simrv";
            if (fs::exists(sibling)) opts.benchmark_simrv_bin = sibling.string();
        }
        opts.benchmark_cpu_affinity = cpu_affinity;
        if (!isa_override.empty()) {
            const auto spec = simrv::isa::parse_isa_spec(isa_override);
            if (!spec) {
                std::println(std::cerr, "Invalid ISA string: {}", isa_override);
                return 2;
            }
            opts.isa_spec = *spec;
            opts.misa_override = true;
            opts.misa_xlen = spec->xlen;
        }
        opts.vlen = vlen;

        int res = simrv::util::run_benchmark(opts);
        if (res != 0) {
            overall_result = res;
        }
    }

    return overall_result;
}

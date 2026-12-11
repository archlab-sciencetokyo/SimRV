/**
 * @file BenchmarkRunner.hpp
 * @brief High-resolution full-system benchmark harness and reporting for SimRV.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "simrv/util/CliParser.hpp"

namespace simrv::util {

/** Benchmark-only options; simulator runtime configuration is inherited separately. */
struct BenchmarkOptions : RuntimeOptions {
    std::string fn_benchmark_elf;
    uint32_t benchmark_runs = 5;
    uint32_t benchmark_warmups = 2;
    std::string benchmark_json_out;
    std::string benchmark_spike_bin;
    bool benchmark_nanobench = false;
    std::string benchmark_suite;
    std::string benchmark_isa_str;
    std::string benchmark_simrv_bin;
    std::optional<uint32_t> benchmark_cpu_affinity;
};

/**
 * @struct BenchmarkIterationResult
 * @brief Metrics recorded for a single benchmark run.
 */
struct BenchmarkIterationResult {
    uint32_t iteration = 0;
    std::chrono::nanoseconds wall_time_ns{0};
    uint64_t retired_instructions = 0;
    uint64_t cycles = 0;
    double mips = 0.0;
    double ipc = 0.0;
};

/**
 * @struct BenchmarkStats
 * @brief Statistical summary across multiple benchmark runs.
 */
struct BenchmarkStats {
    double mean = 0.0;
    double median = 0.0;
    double min = 0.0;
    double max = 0.0;
    double stddev = 0.0;
    double cv_percent = 0.0;
};

/**
 * @struct BenchmarkCacheStats
 * @brief Hit, miss, and replacement counts for a cache in a benchmark run.
 */
struct BenchmarkCacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t replacements = 0;
};

/**
 * @struct BenchmarkReport
 * @brief Complete benchmark execution record including metadata and statistics.
 */
struct BenchmarkReport {
    std::string elf_path;
    std::string workload_sha256;
    std::string isa;
    std::string stop_policy;
    uint64_t instruction_limit = 0;
    uint32_t vlen = 0;
    std::optional<uint32_t> cpu_affinity;
    std::string host_fingerprint;
    std::string host_metadata;
    std::string execution_mode;
    uint32_t warmups = 0;
    uint32_t runs = 0;
    std::vector<BenchmarkIterationResult> iterations{};
    BenchmarkStats wall_time_ms_stats{};
    BenchmarkStats mips_stats{};
    BenchmarkStats ipc_stats{};
    BenchmarkCacheStats icache_stats{};
    BenchmarkCacheStats dcache_stats{};
    uint64_t total_instructions_retired = 0;
    std::string timing_scope = "machine execution; initialization and harness startup excluded";
};

/**
 * @struct SpikeBenchmarkReport
 * @brief Metrics recorded for Spike execution.
 */
struct SpikeBenchmarkReport {
    std::string spike_path;
    std::string elf_path;
    uint32_t warmups = 0;
    uint32_t runs = 0;
    std::vector<std::chrono::nanoseconds> wall_times{};
    std::vector<uint64_t> retired_instructions_per_run{};
    std::vector<bool> retired_instruction_count_reported{};
    BenchmarkStats wall_time_ms_stats{};
    BenchmarkStats mips_stats{};
    uint64_t retired_instructions = 0;
    bool success = false;
    bool process_timing = true;
};

/**
 * @brief Auto-detect or locate Spike executable on host.
 * @param hint User-supplied path or candidate name.
 * @return Resolved executable path, or empty string if not found.
 */
auto find_spike_binary(const std::string& hint = "") -> std::string;

/**
 * @brief Resolve benchmark ELF from explicit path or benchmark suite names.
 * @param name File path or short name (e.g. coremark, aha-mont, dhrystone).
 * @return Resolved file path, or empty string if not found.
 */
auto resolve_benchmark_elf(const std::string& name) -> std::string;

/**
 * @brief Run full-system benchmark iterations for an ELF binary.
 * @param options Runtime options configured from CLI arguments.
 * @return 0 on success, non-zero host exit code on failure.
 */
auto run_benchmark(const BenchmarkOptions& options) -> int;

/**
 * @brief Run Spike benchmark iterations for an ELF binary.
 */
auto run_spike_benchmark(const std::string& spike_bin, const std::string& elf_path, uint32_t runs,
                         uint32_t warmups, uint64_t instruction_limit = 0,
                         const std::string& isa = "", uint32_t vlen = 0,
                         std::optional<uint32_t> cpu_affinity = std::nullopt)
    -> SpikeBenchmarkReport;

/**
 * @brief Print side-by-side comparative table between SimRV and Spike.
 */
void print_comparative_table(const BenchmarkReport& simrv_report,
                             const SpikeBenchmarkReport& spike_report);

/**
 * @brief High-precision in-process microbenchmark runner using nanobench.
 * @param options Runtime options configured from CLI arguments.
 * @return 0 on success, non-zero host exit code on failure.
 */
auto run_nanobenchmark(const BenchmarkOptions& options) -> int;

}  // namespace simrv::util

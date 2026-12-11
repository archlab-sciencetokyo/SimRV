/**
 * @file BenchmarkRunner.cpp
 * @brief High-resolution full-system benchmark harness and reporting for SimRV.
 */
#define ANKERL_NANOBENCH_IMPLEMENT
#include "simrv/util/BenchmarkRunner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numeric>
#include <print>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "simrv/core/BuildInfo.hpp"
#include "simrv/core/Cpu.hpp"
#include "simrv/core/ExitCode.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/TelemetrySink.hpp"
#include "simrv/third_party/nanobench.h"
#include "simrv/util/FormatUtil.hpp"
#include "simrv/util/Json.hpp"
#include "simrv/util/Sha256.hpp"
#include "simrv/util/Timestamp.hpp"

namespace simrv::util {

namespace {

namespace fs = std::filesystem;

class NullConsoleSink final : public simrv::core::IConsoleSink {
   public:
    void handle_char_write(char /*ch*/) override {}
};

auto compute_stats(std::vector<double> values) -> BenchmarkStats {
    BenchmarkStats stats{};
    if (values.empty()) return stats;

    const double n = static_cast<double>(values.size());
    const double sum = std::accumulate(values.begin(), values.end(), 0.0);
    stats.mean = sum / n;

    std::sort(values.begin(), values.end());
    stats.min = values.front();
    stats.max = values.back();

    const size_t sz = values.size();
    if (sz % 2 == 1) {
        stats.median = values[sz / 2];
    } else {
        stats.median = (values[sz / 2 - 1] + values[sz / 2]) / 2.0;
    }

    if (sz > 1) {
        double variance_sum = 0.0;
        for (const double val : values) {
            const double diff = val - stats.mean;
            variance_sum += diff * diff;
        }
        stats.stddev = std::sqrt(variance_sum / static_cast<double>(sz - 1));
        if (stats.mean > 0.0) {
            stats.cv_percent = (stats.stddev / stats.mean) * 100.0;
        }
    }
    return stats;
}

struct CacheMetrics {
    uint64_t accesses;
    double miss_rate_pct;
};

auto calculate_cache_metrics(const BenchmarkCacheStats& stats) -> CacheMetrics {
    const uint64_t accesses = stats.hits + stats.misses;

    const double miss_rate_pct =
        accesses == 0 ? 0.0
                      : 100.0 * static_cast<double>(stats.misses) / static_cast<double>(accesses);

    return {
        .accesses = accesses,
        .miss_rate_pct = miss_rate_pct,
    };
}

auto execution_mode_str(RequestedExecutionMode mode) -> std::string {
    switch (mode) {
        case RequestedExecutionMode::Fast:
            return "fast";
        case RequestedExecutionMode::Detailed:
            return "detailed";
        case RequestedExecutionMode::CycleAccurate:
            return "cycle-accurate";
    }
    return "fast";
}

auto isa_has_vector(std::string_view isa) -> bool {
    if (isa.size() < 4) return false;
    std::string normalized{isa};
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return normalized.find('v', 4) != std::string::npos;
}

auto which(const std::string& name) -> std::string {
    if (name.empty()) return "";
    if (name.find('/') != std::string::npos) {
        if (fs::exists(name)) return name;
        return "";
    }
    const char* path_env = std::getenv("PATH");
    if (!path_env) return "";

    std::stringstream ss(path_env);
    std::string item;
    while (std::getline(ss, item, ':')) {
        if (item.empty()) continue;
        fs::path p = fs::path(item) / name;
        if (fs::exists(p)) {
            return p.string();
        }
    }
    return "";
}

struct ProcessOutput {
    int returncode = -1;
    std::string output;
    std::chrono::nanoseconds duration{0};
};

auto execute_command(const std::vector<std::string>& cmd, double timeout_sec = 60.0,
                     std::optional<uint32_t> cpu_affinity = std::nullopt) -> ProcessOutput {
    ProcessOutput result;
    if (cmd.empty()) return result;

    int pipe_fd[2];
    if (::pipe(pipe_fd) != 0) return result;

    auto start_time = std::chrono::steady_clock::now();
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipe_fd[0]);
        ::close(pipe_fd[1]);
        return result;
    }

    if (pid == 0) {
        ::close(pipe_fd[0]);
        ::dup2(pipe_fd[1], STDOUT_FILENO);
        ::dup2(pipe_fd[1], STDERR_FILENO);
        ::close(pipe_fd[1]);

#ifdef __linux__
        if (cpu_affinity) {
            if (*cpu_affinity >= CPU_SETSIZE) ::_exit(126);
            cpu_set_t cpu_set;
            CPU_ZERO(&cpu_set);
            CPU_SET(*cpu_affinity, &cpu_set);
            if (::sched_setaffinity(0, sizeof(cpu_set), &cpu_set) != 0) ::_exit(126);
        }
#else
        if (cpu_affinity) ::_exit(126);
#endif

        std::vector<char*> c_args;
        c_args.reserve(cmd.size() + 1);
        for (const auto& s : cmd) {
            c_args.push_back(const_cast<char*>(s.c_str()));
        }
        c_args.push_back(nullptr);

        ::execvp(c_args[0], c_args.data());
        ::_exit(127);
    }

    ::close(pipe_fd[1]);
    int flags = ::fcntl(pipe_fd[0], F_GETFL, 0);
    if (flags >= 0) ::fcntl(pipe_fd[0], F_SETFL, flags | O_NONBLOCK);
    std::array<char, 4096> buffer{};
    int status = 0;
    bool child_done = false;
    auto process_end_time = start_time;
    while (!child_done) {
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - start_time).count();
        if (elapsed > timeout_sec) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            process_end_time = std::chrono::steady_clock::now();
            result.returncode = -1;
            break;
        }

        const int remaining_ms =
            static_cast<int>(std::max(1.0, std::ceil((timeout_sec - elapsed) * 1000.0)));
        pollfd descriptor{.fd = pipe_fd[0], .events = POLLIN, .revents = 0};
        const int poll_result = ::poll(&descriptor, 1, remaining_ms);
        if (poll_result < 0 && errno == EINTR) continue;
        if (poll_result < 0) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            process_end_time = std::chrono::steady_clock::now();
            result.returncode = -1;
            break;
        }

        pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            process_end_time = std::chrono::steady_clock::now();
            result.returncode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            child_done = true;
        } else if (waited < 0 && errno != EINTR) {
            process_end_time = std::chrono::steady_clock::now();
            result.returncode = -1;
            child_done = true;
        }

        if (poll_result > 0 &&
            (descriptor.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
            ssize_t bytes = 0;
            do {
                bytes = ::read(pipe_fd[0], buffer.data(), buffer.size());
                if (bytes > 0) result.output.append(buffer.data(), static_cast<std::size_t>(bytes));
            } while (bytes > 0);
        }

        if (poll_result == 0 && !child_done) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            process_end_time = std::chrono::steady_clock::now();
            result.returncode = -1;
            child_done = true;
        } else if (poll_result > 0 && (descriptor.revents & POLLHUP) != 0 && !child_done) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    result.duration =
        std::chrono::duration_cast<std::chrono::nanoseconds>(process_end_time - start_time);
    ::close(pipe_fd[0]);
    return result;
}

void print_table(const BenchmarkReport& report) {
    const bool tty = terminal_color_enabled(STDOUT_FILENO);
    const auto cyan = [tty](std::string_view s) {
        return tty ? std::format("\033[1;36m{}\033[0m", s) : std::string(s);
    };
    const auto bold = [tty](std::string_view s) {
        return tty ? std::format("\033[1m{}\033[0m", s) : std::string(s);
    };
    const auto green = [tty](std::string_view s) {
        return tty ? std::format("\033[1;32m{}\033[0m", s) : std::string(s);
    };

    std::println(
        "{}",
        cyan("================================================================================"));
    std::println("  {}", bold("SimRV Full-System Benchmark Report"));
    std::println(
        "{}",
        cyan("================================================================================"));
    std::println("  {:<20}: {}", "Target ELF", report.elf_path);
    std::println("  {:<20}: {}", "Execution Mode", report.execution_mode);
    std::println("  {:<20}: {}", "Warmup Runs", report.warmups);
    std::println("  {:<20}: {}", "Measured Runs", report.runs);
    std::println("  {:<20}: {}", "Timing Scope",
                 report.timing_scope.starts_with("simulator process") ? "process start to exit"
                                                                      : "machine execution only");
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    std::println("  {:>5}  {:>16}  {:>16}  {:>12}  {:>10}  {:>6}", "Run", "Wall Time (ms)",
                 "Instructions", "Cycles", "MIPS", "IPC");
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));

    for (const auto& it : report.iterations) {
        const double ms = static_cast<double>(it.wall_time_ns.count()) / 1e6;
        std::println("  {:>5}  {:>16.3f}  {:>16}  {:>12}  {:>10.3f}  {:>6.2f}", it.iteration, ms,
                     format_with_commas(it.retired_instructions), format_with_commas(it.cycles),
                     it.mips, it.ipc);
    }

    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    std::println("  {:<16}  {:>16}  {:>12}  {:>8}", "Statistic", "Wall Time (ms)", "MIPS", "IPC");
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    std::println("  {:<16}  {:>16.3f}  {:>12.3f}  {:>8.2f}", "Mean", report.wall_time_ms_stats.mean,
                 report.mips_stats.mean, report.ipc_stats.mean);
    std::println("  {:<16}  {:>16.3f}  {:>12.3f}  {:>8.2f}", "Median",
                 report.wall_time_ms_stats.median, report.mips_stats.median,
                 report.ipc_stats.median);
    std::println("  {:<16}  {:>16.3f}  {:>12.3f}  {:>8.2f}", "Min", report.wall_time_ms_stats.min,
                 report.mips_stats.min, report.ipc_stats.min);
    std::println("  {:<16}  {:>16.3f}  {:>12.3f}  {:>8.2f}", "Max", report.wall_time_ms_stats.max,
                 report.mips_stats.max, report.ipc_stats.max);
    std::println("  {:<16}  {:>10.3f} ({:4.2f}%)  {:>6.3f} ({:4.2f}%)  {:>8.2f}", "StdDev (CV%)",
                 report.wall_time_ms_stats.stddev, report.wall_time_ms_stats.cv_percent,
                 report.mips_stats.stddev, report.mips_stats.cv_percent, report.ipc_stats.stddev);
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    std::println("  {:<10}  {:>8}  {:>10}  {:>12}  {:>11}  {:>14}", "Cache", "Hits", "Misses",
                 "Accesses", "Miss Rate", "Replacements");

    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    const auto print_cache_stats = [](std::string_view name, const BenchmarkCacheStats& stats) {
        const auto metrics = calculate_cache_metrics(stats);
        std::println("  {:<10}  {:>8}  {:>10}  {:>12}  {:>10.2f}%  {:>14}", name,
                     format_with_commas(stats.hits), format_with_commas(stats.misses),
                     format_with_commas(metrics.accesses), metrics.miss_rate_pct,
                     format_with_commas(stats.replacements));
    };
    if (report.execution_mode == "cycle-accurate") {
        print_cache_stats("L1 I-Cache", report.icache_stats);
        print_cache_stats("L1 D-Cache", report.dcache_stats);
    } else {
        const auto print_cache_unavailable = [](std::string_view name) {
            std::println("  {:<10}  {:>8}  {:>10}  {:>12}  {:>11}  {:>14}", name, "n/a", "n/a",
                         "n/a", "n/a", "n/a");
        };
        print_cache_unavailable("L1 I-Cache");
        print_cache_unavailable("L1 D-Cache");
    }
    std::println(
        "{}",
        cyan("================================================================================"));
    std::println("  {} Median Throughput: {} MIPS", green("-->"),
                 green(std::format("{:.3f}", report.mips_stats.median)));
    std::println(
        "{}",
        cyan("================================================================================"));
}

auto write_json(const BenchmarkReport& report, const std::string& path,
                const SpikeBenchmarkReport* spike_report = nullptr) -> bool {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    const auto stats_json = [](const BenchmarkStats& stats, bool has_multiple_samples) {
        return Json{{"mean", stats.mean},
                    {"median", stats.median},
                    {"min", stats.min},
                    {"max", stats.max},
                    {"stddev", stats.stddev},
                    {"cv_percent", has_multiple_samples ? Json(stats.cv_percent) : Json(nullptr)}};
    };
    Json iterations = Json::array();
    for (const auto& iteration : report.iterations) {
        iterations.push_back(Json{{"iteration", iteration.iteration},
                                  {"wall_time_ns", iteration.wall_time_ns.count()},
                                  {"retired_instructions", iteration.retired_instructions},
                                  {"cycles", iteration.cycles},
                                  {"mips", iteration.mips},
                                  {"ipc", iteration.ipc}});
    }

    const auto cache_stats_json = [](const BenchmarkCacheStats& stats) {
        const auto metrics = calculate_cache_metrics(stats);
        return Json{{"hits", stats.hits},
                    {"misses", stats.misses},
                    {"accesses", metrics.accesses},
                    {"miss_rate_pct", metrics.miss_rate_pct},
                    {"replacements", stats.replacements}};
    };
    Json result{
        {"schema_version", 3},
        {"timestamp", utc_timestamp()},
        {"simrv_version", simrv::buildinfo::kVersion},
        {"git_branch", simrv::buildinfo::kGitBranch},
        {"git_sha", simrv::buildinfo::kGitSha},
        {"compiler", simrv::buildinfo::kCompiler},
        {"compiler_version", simrv::buildinfo::kCompilerVersion},
        {"build_type", simrv::buildinfo::kBuildType},
        {"elf", report.elf_path},
        {"workload_sha256", report.workload_sha256},
        {"contract",
         Json{{"isa", report.isa},
              {"vlen", report.vlen},
              {"execution_mode", report.execution_mode},
              {"stop_policy", report.stop_policy},
              {"instruction_limit", report.instruction_limit},
              {"cpu_affinity", report.cpu_affinity ? Json(*report.cpu_affinity) : Json(nullptr)},
              {"warmup_runs", report.warmups},
              {"measured_runs", report.runs},
              {"timing_scope", report.timing_scope},
              {"compiler", simrv::buildinfo::kCompiler},
              {"compiler_version", simrv::buildinfo::kCompilerVersion},
              {"build_type", simrv::buildinfo::kBuildType}}},
        {"host_fingerprint", report.host_fingerprint},
        {"host", report.host_metadata.empty() ? Json::object() : Json::parse(report.host_metadata)},
        {"timing_scope", report.timing_scope},
        {"warmup_runs", report.warmups},
        {"measured_runs", report.runs},
        {"simrv", Json{{"wall_time_ms", stats_json(report.wall_time_ms_stats, report.runs > 1)},
                       {"mips", stats_json(report.mips_stats, report.runs > 1)},
                       {"ipc", stats_json(report.ipc_stats, report.runs > 1)},
                       {"total_instructions_retired", report.total_instructions_retired},
                       {"iterations", std::move(iterations)},
                       {"cache", Json{{"sample", spike_report ? "first measured process run"
                                                              : "first measured run"},
                                      {"available", report.execution_mode == "cycle-accurate"},
                                      {"l1-icache", cache_stats_json(report.icache_stats)},
                                      {"l1-dcache", cache_stats_json(report.dcache_stats)}}}}}};

    if (spike_report && spike_report->success) {
        Json spike_iterations = Json::array();
        for (size_t i = 0; i < spike_report->wall_times.size(); ++i) {
            const auto wall_time = spike_report->wall_times[i];
            const double wall_seconds = static_cast<double>(wall_time.count()) / 1e9;
            const double mips =
                wall_seconds > 0.0
                    ? static_cast<double>(spike_report->retired_instructions) / wall_seconds / 1e6
                    : 0.0;
            spike_iterations.push_back(
                Json{{"iteration", i + 1},
                     {"wall_time_ns", wall_time.count()},
                     {"retired_instructions", i < spike_report->retired_instructions_per_run.size()
                                                  ? spike_report->retired_instructions_per_run[i]
                                                  : spike_report->retired_instructions},
                     {"retired_instruction_count_reported",
                      i < spike_report->retired_instruction_count_reported.size() &&
                          spike_report->retired_instruction_count_reported[i]},
                     {"mips", mips}});
        }
        const double speedup = spike_report->mips_stats.median > 0.0
                                   ? report.mips_stats.median / spike_report->mips_stats.median
                                   : 0.0;
        result["spike"] = Json{
            {"executable", spike_report->spike_path},
            {"timing_scope", report.timing_scope},
            {"wall_time_ms", stats_json(spike_report->wall_time_ms_stats, spike_report->runs > 1)},
            {"mips", stats_json(spike_report->mips_stats, spike_report->runs > 1)},
            {"iterations", std::move(spike_iterations)}};
        result["comparison"] =
            Json{{"speedup_ratio", speedup},
                 {"timing_scope", report.timing_scope},
                 {"stop_policy", report.stop_policy},
                 {"shared_instruction_limit", report.instruction_limit},
                 {"simrv_instruction_count_verified", true},
                 {"spike_instruction_count_reported",
                  std::all_of(spike_report->retired_instruction_count_reported.begin(),
                              spike_report->retired_instruction_count_reported.end(),
                              [](bool reported) { return reported; })},
                 {"simrv_mips", report.mips_stats.median},
                 {"spike_mips", spike_report->mips_stats.median}};
    }

    out << result.dump(2, ' ', false, Json::error_handler_t::replace) << '\n';
    return static_cast<bool>(out);
}

auto benchmark_host_metadata() -> std::pair<std::string, Json> {
    struct utsname system{};
    Json host = Json::object();
    std::string os = "unknown";
    std::string arch = "unknown";
    if (::uname(&system) == 0) {
        os = std::string(system.sysname) + " " + system.release;
        arch = system.machine;
        host["os"] = os;
        host["architecture"] = arch;
    }
    host["logical_cpus"] = std::thread::hardware_concurrency();
    double loads[3]{};
    if (::getloadavg(loads, 3) == 3) {
        host["load_average"] = Json::array({loads[0], loads[1], loads[2]});
    } else {
        host["load_average"] = nullptr;
    }
    std::string cpu_model = "unknown";
#ifdef __linux__
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    while (std::getline(cpuinfo, line)) {
        if (line.starts_with("model name\t:") || line.starts_with("Hardware\t:")) {
            cpu_model = line.substr(line.find(':') + 1);
            const auto first = cpu_model.find_first_not_of(" \t");
            if (first != std::string::npos) cpu_model.erase(0, first);
            break;
        }
    }
#endif
    host["cpu_model"] = cpu_model;
    return {simrv::util::sha256(os + "\n" + arch + "\n" + cpu_model), std::move(host)};
}

auto parse_summary_counter(const std::string& output, std::string_view label) -> uint64_t {
    const std::regex pattern(std::string{label} + R"(\s*:\s*[^\n]*\(([0-9,]+)\))");
    std::sregex_iterator match(output.begin(), output.end(), pattern);
    const std::sregex_iterator end;
    if (match == end) return 0;
    auto last = match;
    for (; match != end; ++match) last = match;
    std::string digits = (*last)[1].str();
    digits.erase(std::remove(digits.begin(), digits.end(), ','), digits.end());
    uint64_t value = 0;
    const auto [parsed, error] =
        std::from_chars(digits.data(), digits.data() + digits.size(), value);
    return error == std::errc{} && parsed == digits.data() + digits.size() ? value : 0;
}

auto parse_plain_summary_counter(const std::string& output, std::string_view label) -> uint64_t {
    const std::regex pattern(std::string{label} + R"(\s*:\s*([0-9,]+)(?:\s|\x1b|$))");
    std::sregex_iterator match(output.begin(), output.end(), pattern);
    const std::sregex_iterator end;
    if (match == end) return 0;
    auto last = match;
    for (; match != end; ++match) last = match;
    std::string digits = (*last)[1].str();
    digits.erase(std::remove(digits.begin(), digits.end(), ','), digits.end());
    uint64_t value = 0;
    const auto [parsed, error] =
        std::from_chars(digits.data(), digits.data() + digits.size(), value);
    return error == std::errc{} && parsed == digits.data() + digits.size() ? value : 0;
}

auto parse_cache_summary(const std::string& output, std::string_view label)
    -> std::optional<std::pair<uint64_t, uint64_t>> {
    const std::regex pattern(std::string{label} + R"(\s*:\s*([0-9,]+) hits / ([0-9,]+) misses)");
    std::smatch match;
    if (!std::regex_search(output, match, pattern)) return std::nullopt;
    auto parse_number = [](std::string digits) -> uint64_t {
        digits.erase(std::remove(digits.begin(), digits.end(), ','), digits.end());
        uint64_t value = 0;
        const auto [parsed, error] =
            std::from_chars(digits.data(), digits.data() + digits.size(), value);
        return error == std::errc{} && parsed == digits.data() + digits.size() ? value : 0;
    };
    return std::pair{parse_number(match[1].str()), parse_number(match[2].str())};
}

struct ProcessBenchmarkSamples {
    std::vector<std::chrono::nanoseconds> wall_times;
    std::vector<uint64_t> retired_instructions;
    std::vector<uint64_t> cycles;
    BenchmarkCacheStats icache_stats;
    BenchmarkCacheStats dcache_stats;
};

auto run_simrv_process_benchmark(const std::string& simrv_bin, const std::string& elf_path,
                                 uint32_t runs, uint32_t warmups, uint64_t& instruction_limit,
                                 const std::string& isa, RequestedExecutionMode mode, uint32_t vlen,
                                 std::optional<uint32_t> cpu_affinity)
    -> std::optional<ProcessBenchmarkSamples> {
    if (simrv_bin.empty() || !fs::is_regular_file(simrv_bin)) {
        simrv::log::error("SimRV executable not found at '{}'", simrv_bin);
        return std::nullopt;
    }

    const auto make_command = [&](uint64_t limit) {
        std::vector<std::string> command{simrv_bin, "--cli",  "--baremetal",
                                         "--quiet", "--mode", execution_mode_str(mode),
                                         "--isa",   isa};
        if (vlen > 0) {
            command.emplace_back("--vlen");
            command.push_back(std::to_string(vlen));
        }
        if (limit > 0) {
            command.emplace_back("-e");
            command.push_back(std::to_string(limit));
        }
        command.emplace_back("-m");
        command.push_back(elf_path);
        return command;
    };

    if (instruction_limit == 0) {
        const auto probe = execute_command(make_command(0), 120.0, cpu_affinity);
        if (probe.returncode != 0) {
            simrv::log::error("SimRV completion probe failed with exit code {}", probe.returncode);
            return std::nullopt;
        }
        instruction_limit = parse_summary_counter(probe.output, "Retired Instructions");
        if (instruction_limit == 0) {
            simrv::log::error("Could not determine the shared completion instruction count");
            return std::nullopt;
        }
    }
    const auto cmd = make_command(instruction_limit);

    for (uint32_t warmup = 0; warmup < warmups; ++warmup) {
        const auto output = execute_command(cmd, 120.0, cpu_affinity);
        if (output.returncode != 0) {
            simrv::log::error("SimRV warmup process failed with exit code {}", output.returncode);
            return std::nullopt;
        }
    }

    ProcessBenchmarkSamples samples;
    samples.wall_times.reserve(runs);
    samples.retired_instructions.reserve(runs);
    samples.cycles.reserve(runs);
    for (uint32_t run = 0; run < runs; ++run) {
        const auto output = execute_command(cmd, 120.0, cpu_affinity);
        if (output.returncode != 0) {
            simrv::log::error("SimRV benchmark process failed with exit code {}",
                              output.returncode);
            return std::nullopt;
        }
        uint64_t retired = parse_summary_counter(output.output, "Retired Instructions");
        if (retired == 0) retired = instruction_limit;
        if (retired == 0) {
            simrv::log::error("Could not read retired instruction count from SimRV summary");
            return std::nullopt;
        }
        if (retired != instruction_limit) {
            simrv::log::error("SimRV retired {} instructions; expected {}", retired,
                              instruction_limit);
            return std::nullopt;
        }
        samples.wall_times.push_back(output.duration);
        samples.retired_instructions.push_back(retired);
        samples.cycles.push_back(parse_summary_counter(output.output, "Elapsed Cycles"));
        if (run == 0 && mode == RequestedExecutionMode::CycleAccurate) {
            if (const auto counts = parse_cache_summary(output.output, "L1 Instruction Cache")) {
                samples.icache_stats.hits = counts->first;
                samples.icache_stats.misses = counts->second;
                samples.icache_stats.replacements =
                    parse_plain_summary_counter(output.output, "I-Cache Replacements");
            }
            if (const auto counts = parse_cache_summary(output.output, "L1 Data Cache")) {
                samples.dcache_stats.hits = counts->first;
                samples.dcache_stats.misses = counts->second;
                samples.dcache_stats.replacements =
                    parse_plain_summary_counter(output.output, "D-Cache Replacements");
            }
        }
    }
    return samples;
}

}  // namespace

auto find_spike_binary(const std::string& hint) -> std::string {
    if (!hint.empty() && fs::exists(hint)) {
        return hint;
    }

    std::vector<fs::path> candidates = {
        "tools/spike",
        "../tools/spike",
        fs::path(std::getenv("HOME") ? std::getenv("HOME") : "") / ".local" / "bin" / "spike",
        "/usr/local/bin/spike",
        "/opt/riscv/bin/spike",
    };

    for (const auto& c : candidates) {
        if (!c.empty() && fs::exists(c)) {
            return fs::absolute(c).string();
        }
    }

    std::string in_path = which("spike");
    if (!in_path.empty()) return in_path;
    return "";
}

auto resolve_benchmark_elf(const std::string& name) -> std::string {
    if (fs::is_regular_file(name)) {
        return name;
    }

    std::vector<std::string> suffixes = {".riscv", ".elf", ""};
    // Search order: explicit environment overrides first, then in-tree and sibling-workspace
    // layouts. No machine-specific absolute paths belong here.
    std::vector<fs::path> dirs;
    if (const char* bench_dir = std::getenv("SIMRV_BENCH_DIR"); bench_dir && *bench_dir) {
        dirs.emplace_back(bench_dir);
    }
    if (const char* tests_dir = std::getenv("RISCV_TESTS_DIR"); tests_dir && *tests_dir) {
        dirs.emplace_back(fs::path(tests_dir) / "benchmarks");
        dirs.emplace_back(fs::path(tests_dir) / "share/riscv-tests/benchmarks");
    }
    for (const char* rel : {"tests/riscv-tests/benchmarks", "tests/coremark",
                            "../../tests/riscv-tests/benchmarks", "../../tests/coremark"}) {
        dirs.emplace_back(rel);
    }

    for (const auto& dir : dirs) {
        for (const auto& sfx : suffixes) {
            fs::path cand = dir / (name + sfx);
            if (fs::is_regular_file(cand)) {
                return fs::absolute(cand).string();
            }
        }
    }

    return name;
}

auto run_spike_benchmark(const std::string& spike_bin, const std::string& elf_path, uint32_t runs,
                         uint32_t warmups, uint64_t instruction_limit, const std::string& isa,
                         uint32_t vlen, std::optional<uint32_t> cpu_affinity)
    -> SpikeBenchmarkReport {
    SpikeBenchmarkReport report{
        .spike_path = spike_bin,
        .elf_path = elf_path,
        .warmups = warmups,
        .runs = runs,
        .retired_instructions = instruction_limit,
    };

    if (!fs::exists(spike_bin)) {
        simrv::log::error("Spike binary not found at '{}'", spike_bin);
        return report;
    }

    std::vector<std::string> cmd = {spike_bin};
    if (!isa.empty()) {
        cmd.push_back("--isa=" + isa);
    }
    if (vlen > 0 && isa_has_vector(isa)) {
        cmd.push_back("--varch=vlen:" + std::to_string(vlen) + ",elen:64");
    }
    if (instruction_limit > 0) {
        cmd.push_back("--instructions=" + std::to_string(instruction_limit));
    }
    cmd.push_back(elf_path);

    // Warmup phase
    for (uint32_t w = 0; w < warmups; ++w) {
        const auto output = execute_command(cmd, 120.0, cpu_affinity);
        if (output.returncode != 0) {
            simrv::log::error("Spike warmup process failed with exit code {}", output.returncode);
            return report;
        }
    }

    std::vector<double> wall_ms_values;
    std::vector<double> mips_values;
    wall_ms_values.reserve(runs);
    mips_values.reserve(runs);
    report.wall_times.reserve(runs);
    report.retired_instructions_per_run.reserve(runs);
    report.retired_instruction_count_reported.reserve(runs);

    static const std::regex minstret_re(R"re(minstret\s*=\s*([0-9]+))re");

    for (uint32_t r = 0; r < runs; ++r) {
        ProcessOutput out = execute_command(cmd, 120.0, cpu_affinity);
        if (out.returncode != 0) {
            simrv::log::error("Spike execution failed with exit code {}", out.returncode);
            return report;
        }

        double wall_ms = static_cast<double>(out.duration.count()) / 1e6;
        double wall_sec = static_cast<double>(out.duration.count()) / 1e9;
        report.wall_times.push_back(out.duration);

        uint64_t retired_instructions = instruction_limit;
        std::smatch match;
        const bool count_reported = std::regex_search(out.output, match, minstret_re);
        if (count_reported) {
            try {
                retired_instructions = std::stoull(match[1].str());
            } catch (...) {
                retired_instructions = 0;
            }
        }
        if (retired_instructions == 0) {
            simrv::log::error(
                "Could not read Spike retired instruction count; use a fixed instruction limit "
                "if this Spike build does not report minstret");
            return report;
        }
        if (report.retired_instructions == 0) {
            report.retired_instructions = retired_instructions;
        } else if (report.retired_instructions != retired_instructions) {
            simrv::log::error("Spike retired {} instructions; expected {}", retired_instructions,
                              report.retired_instructions);
            return report;
        }
        report.retired_instructions_per_run.push_back(retired_instructions);
        report.retired_instruction_count_reported.push_back(count_reported);

        double mips = (wall_sec > 0.0 && retired_instructions > 0)
                          ? (static_cast<double>(retired_instructions) / wall_sec / 1e6)
                          : 0.0;

        wall_ms_values.push_back(wall_ms);
        mips_values.push_back(mips);
    }

    report.wall_time_ms_stats = compute_stats(std::move(wall_ms_values));
    report.mips_stats = compute_stats(std::move(mips_values));
    report.success = true;
    return report;
}

void print_comparative_table(const BenchmarkReport& simrv_report,
                             const SpikeBenchmarkReport& spike_report) {
    const bool tty = terminal_color_enabled(STDOUT_FILENO);
    const auto cyan = [tty](std::string_view s) {
        return tty ? std::format("\033[1;36m{}\033[0m", s) : std::string(s);
    };
    const auto bold = [tty](std::string_view s) {
        return tty ? std::format("\033[1m{}\033[0m", s) : std::string(s);
    };
    double speedup = (spike_report.mips_stats.median > 0.0)
                         ? (simrv_report.mips_stats.median / spike_report.mips_stats.median)
                         : 1.0;

    std::println(
        "{}",
        cyan("================================================================================"));
    std::println("  {}", bold("SimRV vs. Spike Comparative Benchmark Report"));
    std::println(
        "{}",
        cyan("================================================================================"));
    std::println("  {:<20}: {}", "Target ELF", simrv_report.elf_path);
    std::println("  {:<20}: {}", "Spike Binary", spike_report.spike_path);
    std::println("  {:<20}: {}", "Measured Runs", simrv_report.runs);
    std::println("  {:<20}: {}", "Warmup Runs", simrv_report.warmups);
    std::println("  {:<20}: {}", "Shared Instruction Limit", simrv_report.instruction_limit);
    std::println("  {:<20}: {}", "Timing Scope", "process start to exit");
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));
    std::println("  {:<24}  {:>16}  {:>16}  {:>14}", "Performance Metric", "SimRV Process",
                 "Spike (ISA Sim)", "Speedup Ratio");
    std::println(
        "{}",
        cyan("--------------------------------------------------------------------------------"));

    std::println(
        "  {:<24}  {:>13.3f} ms  {:>13.3f} ms  {:>13.3f}x", "Median Execution Time",
        simrv_report.wall_time_ms_stats.median, spike_report.wall_time_ms_stats.median,
        (simrv_report.wall_time_ms_stats.median > 0.0)
            ? (spike_report.wall_time_ms_stats.median / simrv_report.wall_time_ms_stats.median)
            : 1.0);

    std::println("  {:<24}  {:>13.3f} ms  {:>13.3f} ms  {:>13.3f}x", "Mean Execution Time",
                 simrv_report.wall_time_ms_stats.mean, spike_report.wall_time_ms_stats.mean,
                 (simrv_report.wall_time_ms_stats.mean > 0.0)
                     ? (spike_report.wall_time_ms_stats.mean / simrv_report.wall_time_ms_stats.mean)
                     : 1.0);

    std::println("  {:<24}  {:>11.2f} MIPS  {:>11.2f} MIPS  {:>13.3f}x", "Throughput (Median)",
                 simrv_report.mips_stats.median, spike_report.mips_stats.median, speedup);

    std::println("  {:<24}  {:>14.2f}%  {:>14.2f}%  {:>14}", "Variance (CV%)",
                 simrv_report.wall_time_ms_stats.cv_percent,
                 spike_report.wall_time_ms_stats.cv_percent, "-");

    std::println(
        "{}",
        cyan("================================================================================"));
}

auto run_nanobenchmark(const BenchmarkOptions& options) -> int {
    const std::string target_elf =
        !options.fn_benchmark_elf.empty() ? options.fn_benchmark_elf : options.fn_memimg;
    if (target_elf.empty()) {
        simrv::log::error("Nanobench mode requires a target binary");
        return simrv::core::to_exit_code(simrv::core::HostExitCode::UsageError);
    }

    const uint32_t warmups = options.benchmark_warmups;
    const uint32_t runs = (options.benchmark_runs == 0) ? 5 : options.benchmark_runs;

    RuntimeOptions benchmark_opts = options;
    benchmark_opts.fn_memimg = target_elf;
    benchmark_opts.tuimode = false;
    benchmark_opts.explicit_cli_mode = true;
    benchmark_opts.quiet = true;
    benchmark_opts.log_level = simrv::log::Level::Warn;
    benchmark_opts.fn_log.clear();
    benchmark_opts.fn_events.clear();
    benchmark_opts.fn_archtrace.clear();
    benchmark_opts.fn_traplog.clear();
    benchmark_opts.dlog_mode = false;
    benchmark_opts.traplog_mode = false;
    benchmark_opts.bp_trace = false;
    benchmark_opts.trace_enabled = false;
    benchmark_opts.fn_uart_transcript.clear();

    simrv::log::info("Running high-precision nanobench on '{}' (warmups: {}, min epochs: {})...",
                     target_elf, warmups, runs);

    auto base_config = benchmark_opts.to_machine_config();
    if (const auto valid = base_config.validate(); !valid) {
        simrv::log::error("Invalid machine configuration: {}", valid.error());
        return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
    }

    std::string bench_title = fs::path(target_elf).filename().string();
    ankerl::nanobench::Bench bench;
    bench.title(std::format("SimRV Workload: {}", bench_title))
        .unit("run")
        .warmup(warmups)
        .minEpochIterations(std::max(1u, runs));

    uint64_t last_icount = 0;

    const auto orig_level = simrv::log::get_level();
    simrv::log::set_level(simrv::log::Level::Warn);

    bench.run(bench_title, [&]() {
        auto machine = std::make_unique<simrv::core::Machine>(base_config);
        auto applied = apply_runtime_options(machine.get(), benchmark_opts);
        (void)applied;
        auto init_res = machine->initialize();
        (void)init_res;
        machine->set_console_sink(std::make_shared<NullConsoleSink>());
        machine->run();
        last_icount = machine->retired_instruction_count();
        ankerl::nanobench::doNotOptimizeAway(last_icount);
    });

    simrv::log::set_level(orig_level);

    if (last_icount > 0 && !bench.results().empty()) {
        double median_sec =
            bench.results().front().median(ankerl::nanobench::Result::Measure::elapsed);
        if (median_sec > 0.0) {
            double mips = static_cast<double>(last_icount) / median_sec / 1e6;
            std::println(
                "\n--> High-Precision Nanobench Median Throughput: {:.2f} MIPS ({} insns in {:.3f} "
                "ms)\n",
                mips, format_with_commas(last_icount), median_sec * 1e3);
        }
    }

    return 0;
}

auto run_benchmark(const BenchmarkOptions& options) -> int {
    const std::string target_elf =
        !options.fn_benchmark_elf.empty() ? options.fn_benchmark_elf : options.fn_memimg;
    if (target_elf.empty()) {
        simrv::log::error("Benchmark mode requires a target binary (-B or --benchmark)");
        return simrv::core::to_exit_code(simrv::core::HostExitCode::UsageError);
    }

    if (options.benchmark_nanobench) {
        return run_nanobenchmark(options);
    }

    const bool process_comparison = !options.benchmark_spike_bin.empty();
    const std::string spike_path =
        process_comparison ? find_spike_binary(options.benchmark_spike_bin) : std::string{};
    if (process_comparison && spike_path.empty()) {
        simrv::log::error("Spike binary '{}' could not be found", options.benchmark_spike_bin);
        return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
    }
    if (process_comparison && options.benchmark_isa_str.empty()) {
        simrv::log::error("Spike comparisons require an explicit shared ISA");
        return simrv::core::to_exit_code(simrv::core::HostExitCode::UsageError);
    }
    const uint32_t effective_vlen = options.vlen > 0 ? options.vlen : 256;
    if (process_comparison && isa_has_vector(options.benchmark_isa_str)) {
        const auto spike_help = execute_command({spike_path, "--help"}, 10.0);
        if (spike_help.output.find("--varch") == std::string::npos) {
            simrv::log::error(
                "Spike does not support --varch; cannot match SimRV VLEN for this comparison");
            return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
        }
    }
    if (process_comparison && options.benchmark_simrv_bin.empty()) {
        simrv::log::error("SimRV executable is required for a process-level Spike comparison");
        return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
    }

    const uint32_t warmups = options.benchmark_warmups;
    const uint32_t runs = (options.benchmark_runs == 0) ? 5 : options.benchmark_runs;

    RuntimeOptions benchmark_opts = options;
    benchmark_opts.fn_memimg = target_elf;
    benchmark_opts.tuimode = false;
    benchmark_opts.execution_mode_explicit = true;
    benchmark_opts.explicit_cli_mode = true;
    benchmark_opts.quiet = true;
    benchmark_opts.log_level = simrv::log::Level::Warn;
    benchmark_opts.fn_log.clear();
    benchmark_opts.fn_events.clear();
    benchmark_opts.fn_archtrace.clear();
    benchmark_opts.fn_traplog.clear();
    benchmark_opts.dlog_mode = false;
    benchmark_opts.traplog_mode = false;
    benchmark_opts.bp_trace = false;
    benchmark_opts.trace_enabled = false;
    benchmark_opts.fn_uart_transcript.clear();

    simrv::log::info("Running benchmark on '{}' (warmups: {}, runs: {})...", target_elf, warmups,
                     runs);

    const auto orig_level = simrv::log::get_level();
    simrv::log::set_level(simrv::log::Level::Warn);

    // Standalone benchmarks warm the in-process simulator. Paired comparisons warm both
    // executables through the same process boundary used for the measured samples.
    if (!process_comparison) {
        for (uint32_t w = 0; w < warmups; ++w) {
            auto machine_config = benchmark_opts.to_machine_config();
            if (const auto valid = machine_config.validate(); !valid) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Invalid machine configuration: {}", valid.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
            }
            auto machine = std::make_unique<simrv::core::Machine>(std::move(machine_config));
            auto applied = apply_runtime_options(machine.get(), benchmark_opts);
            if (!applied) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Failed to apply runtime options: {}", applied.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
            }
            const auto init_res = machine->initialize();
            if (!init_res) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Machine initialization failed: {}", init_res.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::InitializationError);
            }
            machine->set_console_sink(std::make_shared<NullConsoleSink>());
            machine->run();
        }
    }

    // Measurement phase
    const uint64_t instruction_limit =
        options.fincnt == std::numeric_limits<simrv::xlen::Counter>::max()
            ? 0
            : static_cast<uint64_t>(options.fincnt);
    auto [host_fingerprint, host_metadata] = benchmark_host_metadata();
    BenchmarkReport report{
        .elf_path = target_elf,
        .workload_sha256 = simrv::util::sha256_file(target_elf).value_or(""),
        .isa = options.benchmark_isa_str.empty()
                   ? std::string(simrv::isa::profile_default_isa_string(options.profile))
                   : options.benchmark_isa_str,
        .stop_policy = instruction_limit > 0 ? "instruction_limit" : "guest_completion",
        .instruction_limit = instruction_limit,
        .vlen = effective_vlen,
        .cpu_affinity = options.benchmark_cpu_affinity,
        .host_fingerprint = std::move(host_fingerprint),
        .host_metadata = host_metadata.dump(2, ' ', false, Json::error_handler_t::replace),
        .execution_mode = execution_mode_str(options.execution_mode),
        .warmups = warmups,
        .runs = runs,
    };
    report.iterations.reserve(runs);

    std::vector<double> wall_ms_values;
    std::vector<double> mips_values;
    std::vector<double> ipc_values;
    wall_ms_values.reserve(runs);
    mips_values.reserve(runs);
    ipc_values.reserve(runs);

    if (!process_comparison) {
        for (uint32_t r = 0; r < runs; ++r) {
            auto machine_config = benchmark_opts.to_machine_config();
            if (const auto valid = machine_config.validate(); !valid) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Invalid machine configuration: {}", valid.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
            }
            auto machine = std::make_unique<simrv::core::Machine>(std::move(machine_config));
            auto applied = apply_runtime_options(machine.get(), benchmark_opts);
            if (!applied) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Failed to apply runtime options: {}", applied.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::ConfigurationError);
            }
            const auto init_res = machine->initialize();
            if (!init_res) {
                simrv::log::set_level(orig_level);
                simrv::log::error("Machine initialization failed: {}", init_res.error());
                return simrv::core::to_exit_code(simrv::core::HostExitCode::InitializationError);
            }
            machine->set_console_sink(std::make_shared<NullConsoleSink>());

            const auto start_wall = std::chrono::steady_clock::now();
            machine->run();
            const auto end_wall = std::chrono::steady_clock::now();

            const auto wall_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(end_wall - start_wall);
            const double wall_sec = static_cast<double>(wall_ns.count()) / 1e9;
            const double wall_ms = static_cast<double>(wall_ns.count()) / 1e6;

            if (r == 0) {
                for (size_t h = 0; h < machine->num_harts(); ++h) {
                    const auto& hart = machine->hart(h);
                    report.icache_stats.hits += hart.icache.hit_count();
                    report.icache_stats.misses += hart.icache.miss_count();
                    report.icache_stats.replacements += hart.icache.replacement_count();
                    report.dcache_stats.hits += hart.dcache.hit_count();
                    report.dcache_stats.misses += hart.dcache.miss_count();
                    report.dcache_stats.replacements += hart.dcache.replacement_count();
                }
            }

            uint64_t icount = machine->retired_instruction_count();
            if (icount == 0) {
                for (size_t h = 0; h < machine->num_harts(); ++h) {
                    icount += machine->hart(h).e_icount;
                }
            }
            const uint64_t ccount = machine->primary_hart().clint_mmio.mcycle;

            const double mips =
                (wall_sec > 0.0) ? (static_cast<double>(icount) / wall_sec / 1e6) : 0.0;
            const double ipc =
                (ccount > 0) ? (static_cast<double>(icount) / static_cast<double>(ccount)) : 0.0;

            report.iterations.push_back(BenchmarkIterationResult{
                .iteration = r + 1,
                .wall_time_ns = wall_ns,
                .retired_instructions = icount,
                .cycles = ccount,
                .mips = mips,
                .ipc = ipc,
            });

            wall_ms_values.push_back(wall_ms);
            mips_values.push_back(mips);
            ipc_values.push_back(ipc);
        }

        simrv::log::set_level(orig_level);

        report.wall_time_ms_stats = compute_stats(std::move(wall_ms_values));
        report.mips_stats = compute_stats(std::move(mips_values));
        report.ipc_stats = compute_stats(std::move(ipc_values));
        if (!report.iterations.empty()) {
            report.total_instructions_retired = report.iterations.front().retired_instructions;
        }
    } else {
        uint64_t shared_instruction_limit = instruction_limit;
        auto simrv_samples = run_simrv_process_benchmark(
            options.benchmark_simrv_bin, target_elf, runs, warmups, shared_instruction_limit,
            options.benchmark_isa_str, options.execution_mode, effective_vlen,
            options.benchmark_cpu_affinity);
        if (!simrv_samples) {
            simrv::log::set_level(orig_level);
            return simrv::core::to_exit_code(simrv::core::HostExitCode::ExecutionError);
        }

        report.stop_policy = "instruction_limit";
        report.instruction_limit = shared_instruction_limit;
        report.timing_scope =
            "simulator process launch through exit; includes initialization, ELF loading, guest "
            "execution and shutdown";
        report.icache_stats = simrv_samples->icache_stats;
        report.dcache_stats = simrv_samples->dcache_stats;
        report.iterations.clear();
        std::vector<double> process_wall_ms;
        std::vector<double> process_mips;
        std::vector<double> process_ipc;
        process_wall_ms.reserve(runs);
        process_mips.reserve(runs);
        process_ipc.reserve(runs);
        for (uint32_t i = 0; i < runs; ++i) {
            const auto wall = simrv_samples->wall_times[i];
            const auto retired = simrv_samples->retired_instructions[i];
            const auto cycles = simrv_samples->cycles[i];
            const double seconds = static_cast<double>(wall.count()) / 1e9;
            const double mips = seconds > 0.0 ? static_cast<double>(retired) / seconds / 1e6 : 0.0;
            const double ipc = cycles > 0 ? static_cast<double>(retired) / cycles : 0.0;
            report.iterations.push_back(BenchmarkIterationResult{
                .iteration = i + 1,
                .wall_time_ns = wall,
                .retired_instructions = retired,
                .cycles = cycles,
                .mips = mips,
                .ipc = ipc,
            });
            process_wall_ms.push_back(static_cast<double>(wall.count()) / 1e6);
            process_mips.push_back(mips);
            process_ipc.push_back(ipc);
        }
        report.wall_time_ms_stats = compute_stats(std::move(process_wall_ms));
        report.mips_stats = compute_stats(std::move(process_mips));
        report.ipc_stats = compute_stats(std::move(process_ipc));
        report.total_instructions_retired = simrv_samples->retired_instructions.front();

        simrv::log::info("Running comparative benchmark with Spike: {}", spike_path);
        SpikeBenchmarkReport spike_report = run_spike_benchmark(
            spike_path, target_elf, runs, warmups, shared_instruction_limit,
            options.benchmark_isa_str, effective_vlen, options.benchmark_cpu_affinity);
        if (!spike_report.success) {
            simrv::log::set_level(orig_level);
            return simrv::core::to_exit_code(simrv::core::HostExitCode::ExecutionError);
        }
        for (uint32_t i = 0; i < runs; ++i) {
            if (simrv_samples->retired_instructions[i] !=
                spike_report.retired_instructions_per_run[i]) {
                simrv::log::error("Run {} instruction counts differ: SimRV {}, Spike {}", i + 1,
                                  simrv_samples->retired_instructions[i],
                                  spike_report.retired_instructions_per_run[i]);
                simrv::log::set_level(orig_level);
                return simrv::core::to_exit_code(simrv::core::HostExitCode::ExecutionError);
            }
        }
        print_table(report);
        print_comparative_table(report, spike_report);

        if (!options.benchmark_json_out.empty()) {
            if (!write_json(report, options.benchmark_json_out, &spike_report)) {
                simrv::log::error("Failed to write benchmark JSON to {}",
                                  options.benchmark_json_out);
                simrv::log::set_level(orig_level);
                return simrv::core::to_exit_code(simrv::core::HostExitCode::GeneralError);
            }
            simrv::log::info("Wrote benchmark results to {}", options.benchmark_json_out);
        }
        simrv::log::set_level(orig_level);
        return simrv::core::to_exit_code(simrv::core::HostExitCode::Success);
    }

    simrv::log::set_level(orig_level);
    print_table(report);

    if (!options.benchmark_json_out.empty()) {
        if (!write_json(report, options.benchmark_json_out)) {
            simrv::log::error("Failed to write benchmark JSON to {}", options.benchmark_json_out);
            return simrv::core::to_exit_code(simrv::core::HostExitCode::GeneralError);
        }
        simrv::log::info("Wrote benchmark results to {}", options.benchmark_json_out);
    }

    return simrv::core::to_exit_code(simrv::core::HostExitCode::Success);
}

}  // namespace simrv::util

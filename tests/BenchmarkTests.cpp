#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "TestHelper.hpp"
#include "simrv/core/BuildInfo.hpp"
#include "simrv/util/BenchmarkRunner.hpp"
#include "simrv/util/Json.hpp"

namespace {

auto has_string_member(std::string_view json, std::size_t object_start, std::size_t object_end,
                       std::string_view name, std::string_view expected) -> bool {
    if (object_start == std::string_view::npos || object_start >= object_end ||
        object_end > json.size()) {
        return false;
    }

    const std::string key = "\"" + std::string{name} + "\"";
    auto member = json.find(key, object_start);
    while (member != std::string_view::npos && member < object_end) {
        const auto colon = json.find_first_not_of(" \t\r\n", member + key.size());
        if (colon == std::string_view::npos || colon >= object_end || json[colon] != ':') {
            member = json.find(key, member + key.size());
            continue;
        }

        const auto value_start = json.find_first_not_of(" \t\r\n", colon + 1);
        if (value_start == std::string_view::npos || value_start >= object_end ||
            json[value_start] != '"') {
            return false;
        }

        const auto value_content = value_start + 1;
        const auto value_end = value_content + expected.size();
        if (value_end >= object_end || json[value_end] != '"' ||
            json.substr(value_content, expected.size()) != expected) {
            return false;
        }
        const auto member_end = json.find_first_not_of(" \t\r\n", value_end + 1);
        return member_end != std::string_view::npos && member_end < object_end &&
               (json[member_end] == ',' || json[member_end] == '}');
    }
    return false;
}

auto has_numeric_member(std::string_view json, std::size_t object_start, std::size_t object_end,
                        std::string_view name) -> bool {
    if (object_start == std::string_view::npos || object_start >= object_end ||
        object_end > json.size()) {
        return false;
    }

    const std::string key = "\"" + std::string{name} + "\":";
    const auto member = json.find(key, object_start);
    if (member == std::string_view::npos || member >= object_end) return false;

    const auto value_start = json.find_first_not_of(" \t", member + key.size());
    if (value_start == std::string_view::npos || value_start >= object_end) return false;
    const auto value_end = json.find_first_of(",\n}", value_start);
    if (value_end == std::string_view::npos || value_end > object_end) return false;

    double value = 0.0;
    const auto [parsed_end, error] =
        std::from_chars(json.data() + value_start, json.data() + value_end, value);
    return error == std::errc{} && parsed_end == json.data() + value_end;
}

void check_cache_json(bool cycle_accurate, const std::filesystem::path& elf,
                      const std::filesystem::path& output) {
    simrv::util::BenchmarkOptions options;
    options.fn_benchmark_elf = elf.string();
    options.benchmark_runs = 1;
    options.benchmark_warmups = 0;
    options.benchmark_json_out = output.string();
    options.execution_mode = cycle_accurate ? simrv::util::RequestedExecutionMode::CycleAccurate
                                            : simrv::util::RequestedExecutionMode::Fast;
    options.execution_mode_explicit = true;
    // Match the fixture's ISA and cap execution so both benchmark runs stay quick.
    options.isa_spec =
        simrv::isa::parse_isa_spec(SIMRV_XLEN == 64 ? "rv64imac" : "rv32imac").value();
    options.misa_xlen = SIMRV_XLEN;
    options.misa_override = true;
    options.fincnt = 256;

    TEST_CHECK_EQ(simrv::util::run_benchmark(options), 0);

    std::ifstream input(output);
    TEST_CHECK(input.good());
    const std::string json{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};

    const auto simrv_pos = json.find("\"simrv\": {");
    const auto cache_pos = json.find("\"cache\": {");
    const auto icache_pos = json.find("\"l1-icache\": {");
    const auto dcache_pos = json.find("\"l1-dcache\": {");
    TEST_CHECK(simrv_pos != std::string::npos);
    TEST_CHECK(cache_pos != std::string::npos && cache_pos > simrv_pos);
    TEST_CHECK(icache_pos != std::string::npos && icache_pos > cache_pos);
    TEST_CHECK(dcache_pos != std::string::npos && dcache_pos > cache_pos);

    // Check cache metric availability.
    const std::string_view json_view{json};
    TEST_CHECK(has_string_member(json_view, 0, json_view.size(), "simrv_version",
                                 simrv::buildinfo::kVersion));
    TEST_CHECK(
        has_string_member(json_view, 0, json_view.size(), "git_sha", simrv::buildinfo::kGitSha));
    const auto cache_header_end = std::min(icache_pos, dcache_pos);
    const auto cache_header = cache_header_end > cache_pos
                                  ? json_view.substr(cache_pos, cache_header_end - cache_pos)
                                  : std::string_view{};
    const auto expected_available =
        cycle_accurate ? "\"available\": true," : "\"available\": false,";
    const auto unexpected_available =
        cycle_accurate ? "\"available\": false," : "\"available\": true,";
    TEST_CHECK(cache_header.find(expected_available) != std::string_view::npos);
    TEST_CHECK(cache_header.find(unexpected_available) == std::string_view::npos);

    constexpr std::array<std::string_view, 5> kCacheMetrics = {"hits", "misses", "accesses",
                                                               "miss_rate_pct", "replacements"};
    for (const auto start : {icache_pos, dcache_pos}) {
        const auto end = json.find('}', start);
        TEST_CHECK(end != std::string::npos);
        for (const auto metric : kCacheMetrics) {
            TEST_CHECK(has_numeric_member(json_view, start, end, metric));
        }
    }
}

void check_process_comparison(const std::filesystem::path& elf,
                              const std::filesystem::path& output) {
    simrv::util::BenchmarkOptions options;
    options.fn_benchmark_elf = elf.string();
    options.benchmark_runs = 1;
    options.benchmark_warmups = 0;
    options.benchmark_json_out = output.string();
    options.benchmark_spike_bin = "/usr/bin/true";
    options.benchmark_simrv_bin = TEST_SIMRV_EXECUTABLE;
    options.benchmark_isa_str = SIMRV_XLEN == 64 ? "rv64imac" : "rv32imac";
    options.isa_spec = simrv::isa::parse_isa_spec(options.benchmark_isa_str).value();
    options.misa_xlen = SIMRV_XLEN;
    options.misa_override = true;
    options.execution_mode = simrv::util::RequestedExecutionMode::CycleAccurate;

    TEST_CHECK_EQ(simrv::util::run_benchmark(options), 0);

    std::ifstream input(output);
    TEST_CHECK(input.good());
    const auto document = simrv::util::Json::parse(input);
    TEST_CHECK_EQ(document.value("timing_scope", std::string{}),
                  "simulator process launch through exit; includes initialization, ELF loading, "
                  "guest execution and shutdown");
    TEST_CHECK(document.contains("spike"));
    TEST_CHECK_EQ(document["spike"].value("timing_scope", std::string{}),
                  document.value("timing_scope", std::string{}));
    TEST_CHECK(document["contract"]["instruction_limit"].get<uint64_t>() > 0);
    TEST_CHECK_EQ(document["simrv"]["iterations"][0].value("retired_instructions", 0ULL),
                  document["spike"]["iterations"][0].value("retired_instructions", 0ULL));
    TEST_CHECK_EQ(document["comparison"].value("shared_instruction_limit", 0ULL),
                  document["contract"]["instruction_limit"].get<uint64_t>());
    TEST_CHECK(!document["comparison"].value("spike_instruction_count_reported", true));
    TEST_CHECK(document["simrv"]["cache"]["available"].get<bool>());
    TEST_CHECK(document["simrv"]["cache"]["l1-icache"].contains("replacements"));
}

}  // namespace

int main() {
    simrv::test::ScopedTempDir temp_dir("benchmark_json");
    const std::filesystem::path elf = TEST_BENCHMARK_ELF_PATH;

    TEST_CHECK(std::filesystem::is_regular_file(elf));
    check_cache_json(false, elf, temp_dir / "fast.json");
    check_cache_json(true, elf, temp_dir / "cycle-accurate.json");
    check_process_comparison(elf, temp_dir / "process-comparison.json");
}

#include <array>
#include <boost/json/src.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "TestHelper.hpp"
#include "simrv/util/BenchmarkRunner.hpp"

namespace {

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

    // Parse the serialized report to check both its structure and metric types.
    const auto parsed = boost::json::parse(json);
    TEST_CHECK(parsed.is_object());
    const auto& root = parsed.as_object();
    TEST_CHECK(root.contains("simrv"));
    const auto& simrv = root.at("simrv").as_object();
    TEST_CHECK(simrv.contains("cache"));
    const auto& cache = simrv.at("cache").as_object();

    // Check cache metric availability.
    TEST_CHECK(cache.at("available").is_bool());
    TEST_CHECK(cache.at("available").as_bool() == cycle_accurate);

    constexpr std::array<std::string_view, 5> kCacheMetrics = {"hits", "misses", "accesses",
                                                               "miss_rate_pct", "replacements"};
    for (const auto name : {"l1-icache", "l1-dcache"}) {
        const auto& stats = cache.at(name).as_object();
        for (const auto metric : kCacheMetrics) {
            TEST_CHECK(stats.at(metric).is_number());
        }
    }
}

}  // namespace

int main() {
    simrv::test::ScopedTempDir temp_dir("benchmark_json");
    const std::filesystem::path elf = TEST_BENCHMARK_ELF_PATH;

    TEST_CHECK(std::filesystem::is_regular_file(elf));
    check_cache_json(false, elf, temp_dir / "fast.json");
    check_cache_json(true, elf, temp_dir / "cycle-accurate.json");
}

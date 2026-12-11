/**
 * @file SimulationStats.cpp
 * @brief Implementation of unified simulation statistics and telemetry snapshot.
 */
#include "simrv/core/SimulationStats.hpp"

#include <algorithm>
#include <format>
#include <sstream>

#include "simrv/core/Cpu.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/memory/Bus.hpp"
#include "simrv/memory/CoherenceHub.hpp"
#include "simrv/memory/MemorySubsystem.hpp"
#include "simrv/util/Json.hpp"

namespace simrv::core {

auto take_stats_snapshot(const Machine& machine) -> MachineStatsSnapshot {
    MachineStatsSnapshot snapshot{};

    const size_t num_harts = machine.num_harts();
    snapshot.harts.reserve(num_harts);

    for (size_t h = 0; h < num_harts; ++h) {
        const auto& cpu = machine.hart(h);
        HartStatsSnapshot hs{};
        hs.hart_id = simrv::xlen::HartId{static_cast<uint32_t>(h)};
        hs.retired_instructions = cpu.e_icount;
        snapshot.total_retired_instructions += hs.retired_instructions;
        hs.cycles = cpu.clint_mmio.mcycle;
        if (hs.cycles > 0) {
            hs.ipc = static_cast<double>(hs.retired_instructions) / static_cast<double>(hs.cycles);
        }

        hs.icache_hits = cpu.icache.hit_count();
        hs.icache_misses = cpu.icache.miss_count();
        const uint64_t icache_total = hs.icache_hits + hs.icache_misses;
        if (icache_total > 0) {
            hs.icache_hit_rate =
                (static_cast<double>(hs.icache_hits) / static_cast<double>(icache_total)) * 100.0;
        }

        hs.dcache_hits = cpu.dcache.hit_count();
        hs.dcache_misses = cpu.dcache.miss_count();
        const uint64_t dcache_total = hs.dcache_hits + hs.dcache_misses;
        if (dcache_total > 0) {
            hs.dcache_hit_rate =
                (static_cast<double>(hs.dcache_hits) / static_cast<double>(dcache_total)) * 100.0;
        }

        const auto& bp_stats = cpu.branch_predictor.stats();
        hs.branches = bp_stats.total_branches;
        hs.branch_hits = bp_stats.direction_hits;
        hs.branch_misses = bp_stats.direction_misses;
        hs.branch_accuracy = bp_stats.overall_accuracy();

        snapshot.total_cycles = std::max(snapshot.total_cycles, hs.cycles);
        snapshot.harts.push_back(hs);
    }

    if (snapshot.total_cycles > 0) {
        snapshot.aggregate_ipc = static_cast<double>(snapshot.total_retired_instructions) /
                                 static_cast<double>(snapshot.total_cycles);
    }

    const auto& bus = machine.memory().system_bus();
    const auto& coh = bus.coherence_hub().stats();
    snapshot.coherence_acq = coh.acquire_count;
    snapshot.coherence_probe = coh.probe_count;
    snapshot.coherence_release = coh.release_count;
    snapshot.coherence_invalidation = coh.invalidation_count;

    const auto& contention = bus.contention_stats();
    snapshot.bus_delayed_requests = contention.delayed_requests;
    snapshot.bus_contention_penalty = contention.added_latency_cycles;

    return snapshot;
}

auto MachineStatsSnapshot::to_json() const -> std::string {
    simrv::util::Json hart_json = simrv::util::Json::array();
    for (const auto& hart : harts) {
        hart_json.push_back(simrv::util::Json{
            {"hart_id", hart.hart_id.raw()},
            {"retired_instructions", hart.retired_instructions},
            {"cycles", hart.cycles},
            {"ipc", hart.ipc},
            {"icache", simrv::util::Json{{"hits", hart.icache_hits},
                                         {"misses", hart.icache_misses},
                                         {"hit_rate_pct", hart.icache_hit_rate}}},
            {"dcache", simrv::util::Json{{"hits", hart.dcache_hits},
                                         {"misses", hart.dcache_misses},
                                         {"hit_rate_pct", hart.dcache_hit_rate}}},
            {"branch_predictor", simrv::util::Json{{"branches", hart.branches},
                                                    {"hits", hart.branch_hits},
                                                    {"misses", hart.branch_misses},
                                                    {"accuracy_pct", hart.branch_accuracy}}}});
    }
    const simrv::util::Json document{
        {"total_retired_instructions", total_retired_instructions},
        {"total_cycles", total_cycles},
        {"aggregate_ipc", aggregate_ipc},
        {"coherence", simrv::util::Json{{"acquire", coherence_acq},
                                        {"probe", coherence_probe},
                                        {"release", coherence_release},
                                        {"invalidation", coherence_invalidation}}},
        {"bus", simrv::util::Json{{"delayed_requests", bus_delayed_requests},
                                  {"contention_penalty_cycles", bus_contention_penalty}}},
        {"harts", std::move(hart_json)}};
    return document.dump(2) + "\n";
}

auto MachineStatsSnapshot::to_string() const -> std::string {
    std::ostringstream ss;
    ss << "=== SimRV Simulation Statistics ===\n";
    ss << std::format("Total Instructions: {}\n", total_retired_instructions);
    ss << std::format("Total Cycles:       {}\n", total_cycles);
    ss << std::format("Aggregate IPC:      {:.4f}\n", aggregate_ipc);
    ss << std::format("Coherence Hub:      {} acq, {} probe, {} rel, {} inv\n", coherence_acq,
                      coherence_probe, coherence_release, coherence_invalidation);
    ss << std::format("Bus Contention:     {} delayed, {} penalty cycles\n", bus_delayed_requests,
                      bus_contention_penalty);
    for (const auto& h : harts) {
        ss << std::format("\n--- Hart {} ---\n", h.hart_id.raw());
        ss << std::format("  Instructions: {} | Cycles: {} | IPC: {:.4f}\n", h.retired_instructions,
                          h.cycles, h.ipc);
        ss << std::format("  I-Cache:      {} hits, {} misses ({:.2f}%)\n", h.icache_hits,
                          h.icache_misses, h.icache_hit_rate);
        ss << std::format("  D-Cache:      {} hits, {} misses ({:.2f}%)\n", h.dcache_hits,
                          h.dcache_misses, h.dcache_hit_rate);
        ss << std::format("  Branch Pred:  {} branches, {} hits ({:.2f}%)\n", h.branches,
                          h.branch_hits, h.branch_accuracy);
    }
    return ss.str();
}

}  // namespace simrv::core

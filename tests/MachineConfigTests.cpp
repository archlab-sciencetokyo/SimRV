#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <vector>

#include "simrv/core/Cpu.hpp"
#include "simrv/core/CpuConfigParser.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/MachineConfig.hpp"
#include "simrv/core/PlatformTiming.hpp"
#include "simrv/core/Telemetry.hpp"
#include "simrv/debug/SpikeLockstep.hpp"
#include "simrv/device/AIA.hpp"
#include "simrv/device/Aclint.hpp"
#include "simrv/device/Clint.hpp"
#include "simrv/device/Plic.hpp"
#include "simrv/device/Uart.hpp"
#include "simrv/device/pci/PcieRootComplex.hpp"
#include "simrv/device/virtio/VirtioCore.hpp"
#include "simrv/memory/MemorySubsystem.hpp"
#include "simrv/memory/Mmio.hpp"
#include "simrv/memory/MmioRouter.hpp"
#include "simrv/util/CliParser.hpp"
#include "simrv/util/ElfTypes.hpp"
#include "simrv/util/FormatUtil.hpp"
#include "simrv/util/ShellCompletion.hpp"
#include "simrv/util/SoCManifest.hpp"

namespace {

static_assert(std::same_as<decltype(simrv::core::TuiExecutionSnapshot::pc), simrv::xlen::VirtAddr>);

static_assert(std::same_as<decltype(simrv::util::RuntimeOptions::trace_pc_start),
                           std::optional<simrv::xlen::VirtAddr>>);
static_assert(std::same_as<decltype(simrv::core::DebugConfig::trace_pc_end),
                           std::optional<simrv::xlen::VirtAddr>>);

auto failures = 0;

static_assert(simrv::core::ExecutionConfig::kMaxHarts == simrv::core::topology::kMaxSimulatedHarts);
static_assert(simrv::device::Clint::kMaxClintHarts == simrv::core::topology::kMaxSimulatedHarts);
static_assert(simrv::device::AclintMtimer::kMaxHarts == simrv::core::topology::kMaxSimulatedHarts);
static_assert(simrv::device::AclintMswi::kMaxHarts == simrv::core::topology::kMaxSimulatedHarts);
static_assert(simrv::device::Imsic::kMaxHarts == simrv::core::topology::kMaxSimulatedHarts);
static_assert(simrv::device::Plic::kMaxPlicContexts ==
              simrv::core::topology::kMaxSimulatedHarts *
                  simrv::core::topology::kPlicContextsPerHart);

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

}  // namespace

auto main() -> int {
    expect(simrv::util::color_enabled(true, "xterm-256color", false, false),
           "color is enabled on capable terminals by default");
    expect(!simrv::util::color_enabled(true, "xterm-256color", true, false),
           "NO_COLOR disables terminal color");
    expect(!simrv::util::color_enabled(true, "dumb", false, false),
           "TERM=dumb disables terminal color");
    expect(simrv::util::color_enabled(false, "dumb", true, true),
           "FORCE_COLOR explicitly overrides automatic color suppression");
    {
        const auto check_isa = [](std::string isa) {
            std::array<std::string, 5> args_str = {"SimRV", "--isa", std::move(isa), "-m",
                                                   "guest.elf"};
            std::array<char*, 5> args{};
            for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
            return simrv::util::parse_command_line(args);
        };
        const auto xlen = std::to_string(simrv::xlen::kXLenBits);
        expect(check_isa("rv" + xlen + "g_zicntr").has_value(),
               "CLI accepts a canonical G ISA string with Zicntr");
        const auto g = check_isa("rv" + xlen + "g");
        const auto g_bits = simrv::isa::parse_isa_spec("g").value().misa_bits;
        const auto gc_bits = simrv::isa::parse_isa_spec("gc").value().misa_bits;
        const auto gcv_bits = simrv::isa::parse_isa_spec("gcv").value().misa_bits;
        const auto gc_with_b_bits =
            gc_bits | simrv::isa::misa_extension_bit(simrv::isa::IsaExtension::B);
        const auto gcv_with_b_bits =
            gcv_bits | simrv::isa::misa_extension_bit(simrv::isa::IsaExtension::B);
        expect(g.has_value() && g->options.isa_spec.misa_bits == g_bits,
               "CLI accepts the standard G shorthand as distinct from GC");
        expect(check_isa("rv" + xlen + "g_zicntr2p0").has_value(),
               "CLI accepts standard multi-letter extensions after G");
        expect(check_isa("rv" + xlen + "gc_zicntr2p0_zicsr2p0_zifencei2p0").has_value(),
               "CLI accepts standard versioned multi-letter extensions");
        expect(check_isa("rv" + xlen + "gcZicntr2p0").has_value(),
               "CLI accepts the canonical glued first multi-letter extension spelling");
        expect(check_isa("rv" + xlen + "gc_zicsr_zifencei_zicntr").has_value(),
               "CLI accepts explicit extensions implied by G");
        expect(check_isa("rv" + xlen + "gcv").has_value() &&
                   check_isa("rv" + xlen + "gcv")->options.isa_spec.misa_bits == gcv_bits,
               "CLI accepts canonical GCV preset");
        expect(
            check_isa("rv" + xlen + "gc_zba_zbb_zbc_zbs").has_value() &&
                check_isa("rv" + xlen + "gc_zba_zbb_zbc_zbs")->options.isa_spec.misa_bits ==
                    gc_with_b_bits &&
                !check_isa("rv" + xlen + "gc_zba_zbb_zbc_zbs")->options.isa_spec.extensions.empty(),
            "CLI accepts ratified bitmanip sub-extensions and enables GC with bitmanip");
        expect(check_isa("rv" + xlen + "gcv_zba_zbb_zbc_zbs").has_value() &&
                   check_isa("rv" + xlen + "gcv_zba_zbb_zbc_zbs")->options.isa_spec.misa_bits ==
                       gcv_with_b_bits &&
                   !check_isa("rv" + xlen + "gcv_zba_zbb_zbc_zbs")
                        ->options.isa_spec.extensions.empty(),
               "CLI accepts ratified bitmanip with vector base and enables GCV with bitmanip");
        expect(check_isa("rv" + xlen + "gc_zk").has_value(),
               "CLI accepts ratified scalar crypto zk shorthand");
        expect(check_isa("rv" + xlen + "gcbv").has_value(),
               "CLI accepts canonical GCBV single-letter extensions");
        expect(check_isa("gcbv").has_value(), "CLI accepts XLEN-inherited GCBV");
        expect(!check_isa("rv" + xlen + "gczbv").has_value(),
               "CLI rejects the non-standard ZB shorthand");
        expect(!check_isa("rv" + xlen + "gc_zb").has_value(),
               "CLI rejects the unratified zb aggregate name");
        expect(!check_isa("rv" + xlen + "gc_zfoo").has_value(),
               "CLI rejects unsupported multi-letter ISA extensions");
        expect(check_isa("rv" + xlen + "gc_xsimrvtrace").has_value(),
               "CLI preserves opaque custom X extension names");
        expect(!check_isa("rv" + xlen + "gc_zicntr2p1").has_value(),
               "CLI rejects unsupported extension versions");
        expect(!check_isa("rv" + xlen + "gc_zicntr_zicntr").has_value(),
               "CLI rejects duplicate extension names");
    }
    {
        std::array<std::string, 5> args_str = {"SimRV", "--profile", "rva23u64", "-m", "guest.elf"};
        std::array<char*, 5> args{};
        for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
        const auto parsed = simrv::util::parse_command_line(args);
        if constexpr (simrv::xlen::kXLenBits == 64) {
            expect(parsed.has_value(), "RV64 CLI accepts RVA23U64 profile selection");
        } else {
            expect(!parsed.has_value(), "RV32 CLI rejects an RV64 profile");
        }
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.execution.profile == simrv::isa::ArchitectureProfile::Rva23U64,
                   "selected ISA profile is preserved in machine configuration");
        }
        std::array<std::string, 5> rv32_args_str = {"SimRV", "--profile", "rvi20u32", "-m",
                                                    "guest.elf"};
        std::array<char*, 5> rv32_args{};
        for (size_t i = 0; i < rv32_args_str.size(); ++i) rv32_args[i] = rv32_args_str[i].data();
        const auto rv32_profile = simrv::util::parse_command_line(rv32_args);
        expect(rv32_profile.has_value(), "CLI accepts RVI20U32 profile selection");
    }
    expect(simrv::log::parse_format("text") == simrv::log::Format::Text,
           "text diagnostic format is accepted");
    expect(simrv::log::parse_format("JSON") == simrv::log::Format::Json,
           "JSON diagnostic format is case-insensitive");
    expect(simrv::log::parse_format("json-pretty") == simrv::log::Format::JsonPretty,
           "pretty JSON diagnostic format is accepted");
    expect(!simrv::log::parse_format("yaml").has_value(),
           "unsupported diagnostic format is rejected");
    {
        std::array<std::string, 7> args_str = {"SimRV",   "--log-format", "json",     "--log-file",
                                               "run.log", "-m",           "guest.elf"};
        std::array<char*, 7> args{};
        for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
        const auto parsed = simrv::util::parse_command_line(args);
        expect(parsed.has_value() && parsed->options.log_format == simrv::log::Format::Json &&
                   parsed->options.fn_log == "run.log",
               "CLI parses diagnostic log format and destination");
    }
    const simrv::core::MachineConfig defaults{};
    {
        simrv::core::SoCConfig soc{};
        std::istringstream profile{
            "[smp]\n"
            "hart_count = 4\n"
            "mode = multi-threaded\n"
            "synchronization_quantum = 23\n"
            "[smp.cluster.0]\n"
            "harts = 0, 1\n"
            "l2_enabled = true\n"
            "l2_capacity_bytes = 65536\n"
            "l2_associativity = 4\n"
            "[smp.cluster.1]\n"
            "harts = 2, 3\n"
            "[smp.l3]\n"
            "enabled = false\n"};
        expect(simrv::core::parse_soc_config_stream(profile, soc) && soc.smp.hart_count == 4 &&
                   soc.smp.mode == simrv::core::SmpMode::MultiThreaded &&
                   soc.smp.synchronization_quantum == 23 && soc.smp.clusters.size() == 2 &&
                   soc.smp.clusters[0].l2.enabled && !soc.smp.l3.enabled &&
                   soc.smp.validate().has_value(),
               "SoC profile parses and validates SMP clusters and shared cache topology");
        soc.smp.clusters[1].harts.pop_back();
        expect(!soc.smp.validate(), "SMP profile rejects incomplete cluster membership");

        simrv::core::SoCConfig l2_128k{};
        std::istringstream l2_128k_profile{
            "[smp]\n"
            "topology = \"1x1\"\n"
            "[smp.cluster.0]\n"
            "harts = \"0\"\n"
            "l2_enabled = true\n"
            "l2_capacity_bytes = 131072\n"
            "l2_associativity = 4\n"
            "l2_line_bytes = 16\n"};
        expect(simrv::core::parse_soc_config_stream(l2_128k_profile, l2_128k) &&
                   l2_128k.smp.validate().has_value(),
               "SoC profile accepts 128 KiB cluster L2 cache with 16-byte lines");

        simrv::pipeline::CpuModelConfig invalid_indexing_cfg{};
        std::istringstream invalid_indexing_stream{
            "[instruction_cache]\n"
            "indexing = \"bogus\"\n"};
        expect(!simrv::core::parse_cpu_config_stream(invalid_indexing_stream, invalid_indexing_cfg),
               "CPU config parser rejects unknown cache indexing mode");

        std::array<std::string, 9> profile_args_str = {"SimRV", "profile",  "--adapter",
                                                       "perf",  "--output", "/tmp/test.perf",
                                                       "--",    "--cli",    "guest.elf"};
        std::array<char*, 9> profile_args{};
        for (size_t i = 0; i < profile_args_str.size(); ++i) {
            profile_args[i] = profile_args_str[i].data();
        }
        const auto parsed_profile = simrv::util::parse_command_line(profile_args);
        expect(parsed_profile.has_value() &&
                   parsed_profile->action == simrv::util::CliAction::HostProfile &&
                   parsed_profile->options.host_profile_adapter == "perf" &&
                   parsed_profile->options.host_profile_output == "/tmp/test.perf" &&
                   parsed_profile->options.host_profile_arguments.size() == 2,
               "CLI parser accepts simrv profile command");

        std::array<std::string, 7> bad_profile_str = {"SimRV",    "profile", "--adapter", "bogus",
                                                      "--output", "/tmp/x",  "--"};
        std::array<char*, 7> bad_profile_args{};
        for (size_t i = 0; i < bad_profile_str.size(); ++i) {
            bad_profile_args[i] = bad_profile_str[i].data();
        }
        expect(!simrv::util::parse_command_line(bad_profile_args).has_value(),
               "CLI parser rejects unknown profile adapter");
    }
    {
        std::vector<std::string> args_str = {"SimRV", "--config", "virt-mmio", "--harts",
                                             "4",     "-m",       "guest.bin"};
        std::vector<char*> args;
        for (auto& arg : args_str) args.push_back(arg.data());
        const auto parsed =
            simrv::util::parse_command_line(std::span<char* const>{args.data(), args.size()});
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.execution.num_harts == 4 && cfg.soc.smp.hart_count == 4,
                   "explicit SMP CLI settings override profile defaults");
        } else {
            expect(false, "SMP CLI overrides parse");
        }
        args_str = {"SimRV", "--smp-mode", "multi-threaded", "-m", "guest.bin"};
        args.clear();
        for (auto& arg : args_str) args.push_back(arg.data());
        const auto rejected_smp_mode =
            simrv::util::parse_command_line(std::span<char* const>{args.data(), args.size()});
        expect(!rejected_smp_mode, "removed --smp-mode CLI flag is rejected");

        args_str = {"SimRV", "--smp-quantum", "11", "-m", "guest.bin"};
        args.clear();
        for (auto& arg : args_str) args.push_back(arg.data());
        const auto rejected_smp_quantum =
            simrv::util::parse_command_line(std::span<char* const>{args.data(), args.size()});
        expect(!rejected_smp_quantum, "removed --smp-quantum CLI flag is rejected");
    }
    expect(defaults.memory.contains(defaults.memory.dram_base), "DRAM base is contained");
    expect(defaults.memory.contains(defaults.memory.dram_base, 4), "DRAM range is contained");
    expect(!defaults.memory.contains(defaults.memory.dram_base - 1),
           "address below DRAM is rejected");
    expect(!defaults.memory.contains(defaults.memory.dram_base + defaults.memory.dram_size, 1),
           "address at DRAM end is rejected");

    {
        namespace fs = std::filesystem;
        const auto output =
            fs::temp_directory_path() /
            ("simrv-buildroot-output-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(output / "images");
        std::ofstream(output / "images/opensbi-linux-payload.elf").put('f');
        std::ofstream(output / "images/devicetree.dtb").put('d');
        std::ofstream(output / "images/rootfs.ext4").put('r');
        std::ofstream(output / "images/simrv-manifest.json") << "{\"dram_size_mb\": 512}\n";
        std::array<std::string, 3> args_str = {"SimRV", "--buildroot-output", output.string()};
        std::array<char*, 3> args{};
        for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
        const auto parsed = simrv::util::parse_command_line(args);
        expect(parsed.has_value() &&
                   parsed->options.fn_memimg.ends_with("opensbi-linux-payload.elf") &&
                   parsed->options.fn_dvtree.ends_with("devicetree.dtb") &&
                   parsed->options.fn_dskimg.ends_with("rootfs.ext4") && !parsed->options.appmode &&
                   parsed->options.use_disk && parsed->options.dram_size == 512ULL * 1024 * 1024,
               "Buildroot output option resolves the matching SimRV firmware, DTB, and rootfs");
        if (parsed) {
            const auto config = parsed->options.to_machine_config();
            expect(config.files.binary_path == parsed->options.fn_memimg &&
                       config.files.dvtree_path == parsed->options.fn_dvtree &&
                       config.files.disk_path == parsed->options.fn_dskimg &&
                       config.files.disk_enabled && config.memory.dram_size == 512ULL * 1024 * 1024,
                   "Buildroot output selection reaches the Linux machine configuration");
        }
        std::error_code ignored;
        fs::remove_all(output, ignored);
    }

    const simrv::core::MemoryGeometry custom{.dram_base = simrv::xlen::PhysAddr{0x40000000},
                                             .dram_size = 0x1000};
    expect(custom.contains(simrv::xlen::PhysAddr{0x40000FFC}, 4),
           "custom geometry contains final word");
    expect(!custom.contains(simrv::xlen::PhysAddr{0x40000FFC}, 8),
           "custom geometry rejects overflow");

    auto invalid = defaults;
    invalid.execution.num_harts = 0;
    expect(!invalid.validate().has_value(), "configuration rejects zero harts");
    invalid = defaults;
    invalid.execution.num_harts = simrv::core::ExecutionConfig::kMaxHarts + 1;
    expect(!invalid.validate().has_value(), "configuration rejects harts beyond platform capacity");
    invalid = defaults;
    invalid.execution.num_harts = simrv::core::ExecutionConfig::kMaxHarts;
    expect(invalid.validate().has_value(), "configuration accepts platform hart capacity");
    invalid = defaults;
    invalid.files.disk_enabled = true;
    expect(!invalid.validate().has_value(), "configuration rejects disk without a path");
    invalid = defaults;
    invalid.isa.vlen = 48;
    expect(!invalid.validate().has_value(), "configuration rejects invalid VLEN");
    invalid = defaults;
    invalid.isa.vlen = 64;
    expect(!invalid.validate().has_value(), "full V rejects VLEN below 128 bits");
    invalid = defaults;
    invalid.isa.vlen = 192;
    expect(!invalid.validate().has_value(), "configuration rejects non-power-of-two VLEN");
    invalid = defaults;
    invalid.isa.vlen = 128;
    expect(invalid.validate().has_value(), "configuration accepts minimum full-V VLEN");
    invalid = defaults;
    invalid.tui.enabled = true;
    invalid.debug.gdb_enabled = true;
    expect(!invalid.validate().has_value(), "configuration rejects TUI with GDB");
    invalid = defaults;
    invalid.debug.gdb_enabled = true;
    invalid.debug.lockstep_enabled = true;
    expect(!invalid.validate().has_value(), "configuration rejects GDB with lockstep");
    expect(defaults.validate().has_value(), "default configuration validates");

    simrv::core::MachineConfig applied{};
    applied.memory = custom;
    applied.execution.appmode = false;
    applied.execution.num_harts = 2;
    applied.execution.smp_quantum = 17;
    applied.execution.pipeline_type = simrv::pipeline::PipelineType::ThreeStage;
    applied.tui.enabled = false;
    applied.debug.gdb_enabled = true;
    applied.debug.gdb_port = 7777;
    applied.isa.vlen = 256;
    applied.files.binary_path = "guest.bin";
    applied.network.mode = "none";
    applied.platform_profile = simrv::core::PlatformProfile::Mmio;

    simrv::core::Machine machine(applied);
    auto secondary_for_irq = std::make_unique<simrv::core::CPU>();
    secondary_for_irq->state().mhartid = 1;
    machine.add_hart_for_testing(std::move(secondary_for_irq));
    machine.set_hart_irq(simrv::xlen::HartId{1}, simrv::core::InterruptType::Software,
                         simrv::xlen::PrivilegeLevel::Machine, true);
    expect((machine.hart(1).state().mip & simrv::core::MipBit::Msip) == 0,
           "cross-hart interrupt remains queued until the target hart boundary");
    machine.hart(1).apply_pending_interrupt_lines(machine);
    expect((machine.hart(1).state().mip & simrv::core::MipBit::Msip) != 0,
           "target hart applies queued interrupt on its execution boundary");
    expect(machine.memory_geometry().dram_base == custom.dram_base &&
               machine.memory_geometry().dram_size == custom.dram_size,
           "applied configuration controls machine memory geometry");
    expect(!machine.execution_config().appmode && machine.execution_config().num_harts == 2 &&
               machine.execution_config().smp_quantum == 17,
           "execution configuration is retained by the machine");
    expect(machine.execution_config().pipeline_type == simrv::pipeline::PipelineType::ThreeStage &&
               !machine.tui_enabled(),
           "pipeline and CLI configuration are projected through typed accessors");
    expect(machine.debugger_enabled() && machine.debugger_port() == 7777 &&
               machine.isa_config().vlen == 256,
           "debug and ISA configuration are projected through typed accessors");
    expect(machine.binary_path() == "guest.bin" &&
               machine.platform_profile() == simrv::core::PlatformProfile::Mmio &&
               machine.network_mode() == "none",
           "file and platform configuration are projected through typed accessors");

    auto staged = machine.configuration();
    staged.memory.dram_size = 0x2000;
    staged.execution.num_harts = 4;
    expect(machine.stage_reconfiguration(staged).has_value(),
           "validated architectural changes can be staged");
    expect(machine.reboot_requested, "staging requests controlled reinitialization");
    const auto accepted = machine.take_staged_reconfiguration();
    expect(accepted.has_value() && accepted->execution.num_harts == 4 &&
               accepted->memory.dram_size == 0x2000,
           "staged reconfiguration retains the typed snapshot");

    machine.reboot_requested = false;
    auto rejected = machine.configuration();
    rejected.execution.num_harts = 0;
    expect(!machine.stage_reconfiguration(std::move(rejected)).has_value(),
           "invalid staged configuration is rejected");
    expect(!machine.reboot_requested && !machine.take_staged_reconfiguration().has_value(),
           "rejected configuration does not alter lifecycle or pending state");

    const simrv::core::LifecycleEvent event{
        .kind = simrv::core::LifecycleEventKind::ExitRequested,
        .instruction_count = 42,
        .exit_status = 7,
        .stop_reason = 3,
    };
    expect(event.kind == simrv::core::LifecycleEventKind::ExitRequested,
           "lifecycle telemetry preserves its event kind");
    expect(event.instruction_count == 42 && event.exit_status == 7,
           "lifecycle telemetry preserves value fields");

    {
        simrv::core::Machine observed_machine;
        std::vector<simrv::core::MachineEvent> observations;
        const auto observer_id = observed_machine.add_event_observer(
            [&observations](const simrv::core::MachineEvent& observed) {
                observations.push_back(observed);
            });
        auto& clint = observed_machine.primary_hart().clint_mmio;
        clint.mtime.store(10, std::memory_order_relaxed);
        clint.mtimecmp.store(20, std::memory_order_relaxed);
        observed_machine.primary_hart().evaluate_timer_interrupt();
        clint.mtimecmp.store(0, std::memory_order_relaxed);
        observed_machine.primary_hart().evaluate_timer_interrupt();
        clint.mtimecmp.store(20, std::memory_order_relaxed);
        observed_machine.primary_hart().evaluate_timer_interrupt();
        observed_machine.set_hart_irq(simrv::xlen::HartId{0}, simrv::core::InterruptType::Software,
                                      simrv::xlen::PrivilegeLevel::Machine, true);
        observed_machine.primary_hart().apply_pending_interrupt_lines(observed_machine);
        observed_machine.set_hart_irq(simrv::xlen::HartId{0}, simrv::core::InterruptType::Software,
                                      simrv::xlen::PrivilegeLevel::Machine, false);
        observed_machine.primary_hart().apply_pending_interrupt_lines(observed_machine);
        observed_machine.set_platform_irq(4, true);
        observed_machine.set_platform_irq(4, false);
        (void)observed_machine.dma_engine().schedule_transfer(64, 10, [] {}, "test-device");
        auto dma_config = observed_machine.dma_engine().config();
        dma_config.enabled = true;
        observed_machine.dma_engine().set_config(dma_config);
        const auto completion_cycle =
            observed_machine.dma_engine().schedule_transfer(128, 20, [] {}, "test-device");
        observed_machine.dma_engine().advance_cycle(completion_cycle - 1);
        const auto event_count_before_completion = observations.size();
        observed_machine.dma_engine().advance_cycle(completion_cycle);
        const bool completed_at_scheduled_cycle =
            observations.size() == event_count_before_completion + 1 &&
            observations.back().kind == simrv::core::MachineEventKind::DmaCompleted &&
            observations.back().cycle == completion_cycle;
        (void)observed_machine.dma_engine().schedule_transfer(
            64, completion_cycle + 1, [] {}, "test-device");
        observed_machine.dma_engine().clear();
        expect(observations.size() == 12,
               "machine event observer receives interrupt and DMA lifecycle transitions");
        expect(observations.size() >= 12 &&
                   observations[0].kind == simrv::core::MachineEventKind::InterruptAsserted &&
                   observations[0].component == "aclint_mtimer" &&
                   observations[1].kind == simrv::core::MachineEventKind::InterruptDeasserted &&
                   observations[1].component == "aclint_mtimer",
               "machine event observer receives timer interrupt transitions");
        expect(observations.size() >= 12 &&
                   observations[2].kind == simrv::core::MachineEventKind::InterruptAsserted &&
                   observations[3].kind == simrv::core::MachineEventKind::InterruptDeasserted &&
                   observations[4].kind == simrv::core::MachineEventKind::InterruptAsserted &&
                   observations[5].kind == simrv::core::MachineEventKind::InterruptDeasserted,
               "machine event observer receives software and platform IRQ edges");
        expect(observations.size() >= 12 &&
                   observations[6].kind == simrv::core::MachineEventKind::DmaStarted &&
                   observations[7].kind == simrv::core::MachineEventKind::DmaCompleted &&
                   observations[8].kind == simrv::core::MachineEventKind::DmaStarted &&
                   observations[9].kind == simrv::core::MachineEventKind::DmaCompleted &&
                   observations[10].kind == simrv::core::MachineEventKind::DmaStarted &&
                   observations[11].kind == simrv::core::MachineEventKind::DmaCancelled &&
                   completed_at_scheduled_cycle,
               "DMA observations report start, completion, and cancellation");
        observed_machine.remove_event_observer(observer_id);
    }

    // C++23 explicit object parameter (deducing this) builder chaining test
    auto fluent = simrv::core::MachineConfig{}
                      .with_harts(3)
                      .with_dram_base(simrv::xlen::PhysAddr{0x80000000})
                      .with_dram_size(0x40000000)
                      .with_appmode(false)
                      .with_smp_quantum(42)
                      .with_pipeline(simrv::pipeline::PipelineType::ThreeStage)
                      .with_misa_xlen(64)
                      .with_vlen(128)
                      .with_binary("kernel.elf")
                      .with_platform_profile(simrv::core::PlatformProfile::Mmio);

    expect(fluent.execution.num_harts == 3, "builder sets num_harts on rvalue");
    expect(fluent.memory.dram_base == 0x80000000 && fluent.memory.dram_size == 0x40000000,
           "builder sets memory geometry on rvalue");
    expect(!fluent.execution.appmode && fluent.execution.smp_quantum == 42,
           "builder sets execution config on rvalue");
    expect(fluent.execution.pipeline_type == simrv::pipeline::PipelineType::ThreeStage,
           "builder sets pipeline type on rvalue");
    expect(fluent.isa.misa_xlen == 64 && fluent.isa.vlen == 128,
           "builder sets ISA config on rvalue");
    expect(fluent.files.binary_path == "kernel.elf", "builder sets binary path on rvalue");
    expect(fluent.platform_profile == simrv::core::PlatformProfile::Mmio,
           "builder sets platform profile on rvalue");

    // Lvalue chaining test
    fluent.with_harts(5).with_smp_quantum(99).with_realtime_pacing(true);
    expect(fluent.execution.num_harts == 5 && fluent.execution.smp_quantum == 99 &&
               fluent.execution.realtime_pacing,
           "builder chains on lvalue including realtime pacing");

    // Real-time pacing machine accessors and pacing control
    expect(!machine.is_realtime_pacing_enabled(),
           "machine starts with default realtime pacing false");
    machine.set_realtime_pacing_enabled(true);
    expect(machine.is_realtime_pacing_enabled(), "set_realtime_pacing_enabled enables pacing");
    machine.pace_realtime();
    machine.set_realtime_pacing_enabled(false);
    expect(!machine.is_realtime_pacing_enabled(), "set_realtime_pacing_enabled disables pacing");

    // Real-time pacing CLI option parsing tests
    {
        std::array<std::string, 4> rt_args_str = {"SimRV", "-R", "-m", "guest.bin"};
        std::array<char*, 4> rt_args = {rt_args_str[0].data(), rt_args_str[1].data(),
                                        rt_args_str[2].data(), rt_args_str[3].data()};
        auto parsed = simrv::util::parse_command_line(rt_args);
        expect(parsed.has_value() && parsed->options.realtime_pacing,
               "-R flag enables realtime pacing option");
        if (parsed) {
            auto cfg = parsed->options.to_machine_config();
            expect(cfg.execution.realtime_pacing, "-R enables realtime pacing in MachineConfig");
        }
    }
    {
        std::array<std::string, 4> rt_long_str = {"SimRV", "--realtime", "-m", "guest.bin"};
        std::array<char*, 4> rt_long = {rt_long_str[0].data(), rt_long_str[1].data(),
                                        rt_long_str[2].data(), rt_long_str[3].data()};
        auto parsed = simrv::util::parse_command_line(rt_long);
        expect(parsed.has_value() && parsed->options.realtime_pacing,
               "--realtime flag enables realtime pacing option");
    }
    {
        std::array<std::string, 5> no_rt_str = {"SimRV", "--tui", "--no-realtime", "-m",
                                                "guest.bin"};
        std::array<char*, 5> no_rt = {no_rt_str[0].data(), no_rt_str[1].data(), no_rt_str[2].data(),
                                      no_rt_str[3].data(), no_rt_str[4].data()};
        auto parsed = simrv::util::parse_command_line(no_rt);
        expect(parsed.has_value() && !parsed->options.realtime_pacing,
               "--no-realtime flag disables realtime pacing option");
        if (parsed) {
            auto cfg = parsed->options.to_machine_config();
            expect(!cfg.execution.realtime_pacing,
                   "--no-realtime overrides TUI default in MachineConfig");
        }
    }
    {
        std::array<std::string, 5> trace_args_str = {"SimRV", "--arch-trace", "trace.jsonl", "-m",
                                                     "guest.bin"};
        std::array<char*, 5> trace_args = {trace_args_str[0].data(), trace_args_str[1].data(),
                                           trace_args_str[2].data(), trace_args_str[3].data(),
                                           trace_args_str[4].data()};
        auto parsed = simrv::util::parse_command_line(trace_args);
        expect(
            parsed.has_value() && parsed->options.fn_archtrace == "trace.jsonl" &&
                parsed->options.execution_mode == simrv::core::ExecutionMode::InstructionAccurate &&
                simrv::util::resolve_runtime_profile(parsed->options).tracing &&
                !simrv::util::resolve_runtime_profile(parsed->options).allows_fast_batch(),
            "--arch-trace preserves IA mode, enables tracing, and disables fast-batching");
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.debug.architecture_trace_path == "trace.jsonl",
                   "architecture trace path is projected into MachineConfig");
        }
    }
    {
        std::array<std::string, 7> args_str = {
            "SimRV", "--arch-trace", "trace.jsonl", "--trace-register-writes",
            "-m",    "guest.bin",    "--cli"};
        std::array<char*, 7> args{};
        for (size_t i = 0; i < args.size(); ++i) args[i] = args_str[i].data();
        const auto parsed = simrv::util::parse_command_line(args);
        expect(parsed.has_value() && parsed->options.trace_register_writes,
               "register-write tracing parses when architectural tracing is enabled");
        if (parsed)
            expect(parsed->options.to_machine_config().debug.trace_register_writes,
                   "register-write trace option projects into MachineConfig");
        std::array<std::string, 5> invalid_str = {"SimRV", "--trace-register-writes", "--cli", "-m",
                                                  "guest.bin"};
        std::array<char*, 5> invalid{};
        for (size_t i = 0; i < invalid.size(); ++i) invalid[i] = invalid_str[i].data();
        expect(!simrv::util::parse_command_line(invalid),
               "register-write tracing requires an architectural trace output");
    }
    {
        const auto expect_cycle_trace_mode = [](std::vector<std::string> args,
                                                const char* message) {
            std::vector<char*> argv;
            argv.reserve(args.size());
            for (auto& arg : args) argv.push_back(arg.data());
            const auto parsed =
                simrv::util::parse_command_line(std::span<char* const>{argv.data(), argv.size()});
            expect(
                parsed.has_value() &&
                    parsed->options.execution_mode == simrv::core::ExecutionMode::CycleAccurate &&
                    simrv::util::resolve_runtime_profile(parsed->options).mode ==
                        simrv::core::ExecutionMode::CycleAccurate &&
                    simrv::util::resolve_runtime_profile(parsed->options).tracing,
                message);
        };
        expect_cycle_trace_mode({"SimRV", "--mode", "cycle-accurate", "--arch-trace",
                                 "retire.jsonl", "-m", "guest.bin"},
                                "--arch-trace preserves a cycle-accurate mode specified first");
        expect_cycle_trace_mode({"SimRV", "--arch-trace", "retire.jsonl", "--mode",
                                 "cycle-accurate", "-m", "guest.bin"},
                                "--arch-trace preserves a cycle-accurate mode specified after it");
        expect_cycle_trace_mode({"SimRV", "--mode", "cycle-accurate", "--trace", "-m", "guest.bin"},
                                "--trace preserves a cycle-accurate mode specified first");
        expect_cycle_trace_mode({"SimRV", "--trace", "--mode", "cycle-accurate", "-m", "guest.bin"},
                                "--trace preserves a cycle-accurate mode specified after it");
    }
    {
        std::array<std::string, 4> trace_flag_str = {"SimRV", "--trace", "-m", "guest.bin"};
        std::array<char*, 4> trace_flag = {trace_flag_str[0].data(), trace_flag_str[1].data(),
                                           trace_flag_str[2].data(), trace_flag_str[3].data()};
        auto parsed = simrv::util::parse_command_line(trace_flag);
        expect(parsed.has_value() && parsed->options.trace_enabled &&
                   parsed->options.trace_begin == 0 &&
                   parsed->options.trace_end == std::numeric_limits<simrv::xlen::Counter>::max(),
               "--trace enables the complete aligned instruction trace");
    }
    {
        std::array<std::string, 6> trace_dir_str = {"SimRV",     "--trace-dir", "run-artifacts",
                                                    "--instmix", "-m",          "guest.bin"};
        std::array<char*, 6> trace_dir_args = {trace_dir_str[0].data(), trace_dir_str[1].data(),
                                               trace_dir_str[2].data(), trace_dir_str[3].data(),
                                               trace_dir_str[4].data(), trace_dir_str[5].data()};
        auto parsed = simrv::util::parse_command_line(trace_dir_args);
        expect(parsed.has_value() && parsed->options.trace_dir == "run-artifacts" &&
                   parsed->options.use_mix,
               "--trace-dir selects the generated artifact root");
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.debug.trace_dir == "run-artifacts",
                   "trace artifact root is projected into MachineConfig");
        }
    }
    {
        std::array<std::string, 21> trace_filter_str = {"SimRV",
                                                        "--arch-trace",
                                                        "retire.jsonl",
                                                        "--trace-events",
                                                        "call, return",
                                                        "--trace-function",
                                                        "main",
                                                        "--trace-device",
                                                        "uart0",
                                                        "--trace-hart",
                                                        "1",
                                                        "--trace-pc-range",
                                                        "0x80000000-0x80001000",
                                                        "--trace-after-cycle",
                                                        "100",
                                                        "--trace-before-cycle",
                                                        "200",
                                                        "-j",
                                                        "2",
                                                        "-m",
                                                        "guest.bin"};
        std::array<char*, 21> trace_filter_args{};
        for (size_t i = 0; i < trace_filter_str.size(); ++i)
            trace_filter_args[i] = trace_filter_str[i].data();
        const auto parsed = simrv::util::parse_command_line(trace_filter_args);
        expect(parsed.has_value() && parsed->options.trace_events == "call, return" &&
                   parsed->options.trace_function == "main" &&
                   parsed->options.trace_device == "uart0" &&
                   parsed->options.trace_hart == simrv::xlen::HartId{1} &&
                   parsed->options.trace_after_cycle == 100 &&
                   parsed->options.trace_before_cycle == 200 &&
                   parsed->options.trace_pc_start == simrv::xlen::VirtAddr{0x80000000} &&
                   parsed->options.trace_pc_end == simrv::xlen::VirtAddr{0x80001000},
               "trace event, hart, PC, and inclusive cycle filters parse");
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.debug.trace_events == "call, return" && cfg.debug.trace_function == "main" &&
                       cfg.debug.trace_device == "uart0" &&
                       cfg.debug.trace_hart == simrv::xlen::HartId{1} &&
                       cfg.debug.trace_pc_start == simrv::xlen::VirtAddr{0x80000000} &&
                       cfg.debug.trace_pc_end == simrv::xlen::VirtAddr{0x80001000} &&
                       cfg.debug.trace_after_cycle == 100 && cfg.debug.trace_before_cycle == 200,
                   "trace filters project into machine configuration");
        }
    }
    {
        std::array<std::string, 5> trace_pc_period_str = {"SimRV", "--trace-pc-period", "8", "-m",
                                                          "guest.bin"};
        std::array<char*, 5> trace_pc_period_args{};
        for (size_t i = 0; i < trace_pc_period_str.size(); ++i)
            trace_pc_period_args[i] = trace_pc_period_str[i].data();
        const auto parsed = simrv::util::parse_command_line(trace_pc_period_args);
        expect(!parsed.has_value(), "--trace-pc-period is rejected as obsolete");
    }
    {
        std::array<std::string, 5> legacy_pc_trace_str = {"SimRV", "--trace-pc", "8", "-m",
                                                          "guest.bin"};
        std::array<char*, 5> legacy_pc_trace_args{};
        for (size_t i = 0; i < legacy_pc_trace_str.size(); ++i)
            legacy_pc_trace_args[i] = legacy_pc_trace_str[i].data();
        const auto parsed = simrv::util::parse_command_line(legacy_pc_trace_args);
        expect(!parsed.has_value() && parsed.error().find("--trace-pc-range") != std::string::npos,
               "ambiguous --trace-pc is rejected directing to --trace-pc-range");
    }
    {
        std::array<std::string, 5> config_str = {"SimRV", "--config", "virt-mmio", "-m",
                                                 "guest.bin"};
        std::array<char*, 5> config_args{};
        for (size_t i = 0; i < config_str.size(); ++i) config_args[i] = config_str[i].data();
        const auto parsed = simrv::util::parse_command_line(config_args);
        expect(parsed.has_value() && parsed->options.config_target == "virt-mmio",
               "canonical --config option selects platform preset");
    }
    {
        std::array<std::string, 5> retired_soc_str = {"SimRV", "--soc", "unknown", "-m",
                                                      "guest.bin"};
        std::array<char*, 5> retired_soc_args{};
        for (size_t i = 0; i < retired_soc_str.size(); ++i)
            retired_soc_args[i] = retired_soc_str[i].data();
        const auto parsed = simrv::util::parse_command_line(retired_soc_args);
        expect(!parsed.has_value() &&
                   parsed.error().find("unknown option '--soc'") != std::string::npos,
               "retired --soc option is rejected");
    }
    {
        std::array<std::string, 5> retired_cpu_str = {"SimRV", "--cpu-config", "model.cfg", "-m",
                                                      "guest.bin"};
        std::array<char*, 5> retired_cpu_args{};
        for (size_t i = 0; i < retired_cpu_str.size(); ++i)
            retired_cpu_args[i] = retired_cpu_str[i].data();
        const auto parsed = simrv::util::parse_command_line(retired_cpu_args);
        expect(!parsed.has_value() &&
                   parsed.error().find("unknown option '--cpu-config'") != std::string::npos,
               "retired --cpu-config option is rejected");
    }
    {
        std::array<std::string, 4> legacy_platform_str = {"SimRV", "--platform", "unknown", "-m"};
        std::array<char*, 4> legacy_platform_args{};
        for (size_t i = 0; i < legacy_platform_str.size(); ++i)
            legacy_platform_args[i] = legacy_platform_str[i].data();
        const auto parsed = simrv::util::parse_command_line(legacy_platform_args);
        expect(!parsed.has_value() &&
                   parsed.error().find("unknown option '--platform'") != std::string::npos,
               "removed --platform alias is rejected");
    }
    {
        simrv::core::MachineConfig cfg{};
        cfg.memory.dram_base = simrv::xlen::PhysAddr{0x10000000ULL};
        cfg.memory.dram_size = 0x10000ULL;
        expect(!cfg.validate(), "MachineConfig rejects DRAM overlapping UART MMIO");

        cfg.memory.dram_base =
            simrv::xlen::PhysAddr{~simrv::xlen::Address{0} - simrv::xlen::Address{0x1000}};
        cfg.memory.dram_size = 0x2000ULL;
        expect(!cfg.validate(), "MachineConfig rejects DRAM range overflow");
    }
    {
        std::array<std::string, 8> args_str = {
            "SimRV", "--checkpoint-every", "10k",  "--checkpoint-dir", "snapshots",
            "-m",    "guest.bin",          "--cli"};
        std::array<char*, 8> args{};
        for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
        const auto parsed = simrv::util::parse_command_line(args);
        expect(parsed.has_value() && parsed->options.checkpoint_every == 10'000 &&
                   parsed->options.checkpoint_dir == "snapshots",
               "periodic checkpoint interval and directory parse");
        if (parsed) {
            const auto cfg = parsed->options.to_machine_config();
            expect(cfg.debug.checkpoint_every == 10'000 && cfg.debug.checkpoint_dir == "snapshots",
                   "periodic checkpoint settings project into MachineConfig");
        }
        auto invalid_config = simrv::core::MachineConfig{};
        invalid_config.debug.checkpoint_every = 1;
        expect(!invalid_config.validate(), "periodic checkpoints require an output directory");
    }
    {
        const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto checkpoint_dir = std::filesystem::temp_directory_path() /
                                    ("simrv-periodic-checkpoint-" + std::to_string(suffix));
        simrv::core::MachineConfig periodic_config{};
        periodic_config.memory.dram_base = simrv::xlen::PhysAddr{0x80000000};
        periodic_config.memory.dram_size = 16ULL * 1024 * 1024;
        periodic_config.execution.start_pc =
            simrv::xlen::VirtAddr{periodic_config.memory.dram_base.raw()};
        periodic_config.execution.fincnt = 4;
        periodic_config.debug.checkpoint_every = 2;
        periodic_config.debug.checkpoint_dir = checkpoint_dir.string();
        std::vector<simrv::xlen::Byte> periodic_ram(periodic_config.memory.dram_size,
                                                    simrv::xlen::Byte{0});
        periodic_ram[0] = simrv::xlen::Byte{0x6f};  // jal x0, 0
        simrv::core::Machine periodic_machine(periodic_config);
        periodic_machine.set_ram_for_testing(periodic_ram.data(), periodic_ram.size());
        periodic_machine.primary_hart().state().pc =
            simrv::xlen::VirtAddr{periodic_config.memory.dram_base.raw()};
        periodic_machine.run();

        size_t sidecars = 0;
        bool sidecar_is_explicit = false;
        std::error_code cleanup_error;
        for (const auto& entry : std::filesystem::directory_iterator(checkpoint_dir)) {
            if (entry.path().extension() == ".json") {
                ++sidecars;
                std::ifstream metadata(entry.path());
                std::string record;
                std::getline(metadata, record);
                sidecar_is_explicit |=
                    record.find("\"device_state_included\":false") != std::string::npos &&
                    record.find("\"replay_complete\":false") != std::string::npos;
            }
            std::filesystem::remove(entry.path(), cleanup_error);
        }
        std::filesystem::remove(checkpoint_dir, cleanup_error);
        expect(sidecars >= 2, "periodic checkpoint schedule emits snapshots during execution");
        expect(sidecar_is_explicit,
               "periodic checkpoint metadata declares the snapshot replay limitations");
    }

    // Architectural checkpoint round-trip and rejection coverage.  Keep the image small so this
    // remains a fast native gate while exercising vector/CSR state and RAM contents.
    {
        const auto checkpoint =
            std::filesystem::temp_directory_path() / "simrv-checkpoint-test.bin";
        const auto malformed = std::filesystem::temp_directory_path() / "simrv-checkpoint-bad.bin";
        simrv::core::MachineConfig checkpoint_config{};
        checkpoint_config.memory.dram_base = simrv::xlen::PhysAddr{0x80000000};
        checkpoint_config.memory.dram_size = 4096;
        checkpoint_config.isa.vlen = 256;
        std::vector<simrv::xlen::Byte> source_ram(4096, simrv::xlen::Byte{0});
        std::vector<simrv::xlen::Byte> restored_ram(4096, simrv::xlen::Byte{0});
        simrv::core::Machine source(checkpoint_config);
        source.set_ram_for_testing(source_ram.data(), source_ram.size());
        auto& source_state = source.primary_hart().state();
        source_state.pc = simrv::xlen::VirtAddr{0x80000100};
        source_state.regs.vlen = 256;
        source_state.regs.write(simrv::xlen::RegId::T2, 0x12345678);
        source_state.regs.write_fp(simrv::xlen::to_fp_reg_id(static_cast<simrv::xlen::RegId>(5)),
                                   0x7ff8000000001234);
        source_state.regs
            .read_vector(simrv::xlen::to_vec_reg_id(static_cast<simrv::xlen::RegId>(7)))
            .u8[0] = 0xA5;
        source_state.vtype = 0x23;
        source_state.vl = 17;
        source_state.mstatus = 0x1800;
        source_state.mepc = 0x80000200;
        source_state.pmpaddr[0] = 0x1234;
        source.primary_hart().e_icount = 77;
        source.primary_hart().e_ccount = 91;
        source.primary_hart().clint_mmio.mcycle = 105;
        source_ram[123] = simrv::xlen::Byte{0xA5};
        expect(source.save_checkpoint(checkpoint.string()).has_value(),
               "checkpoint saves architectural state");

        simrv::core::Machine restored(checkpoint_config);
        restored.set_ram_for_testing(restored_ram.data(), restored_ram.size());
        expect(restored.load_checkpoint(checkpoint.string()).has_value(),
               "checkpoint restores architectural state");
        const auto& restored_state = restored.primary_hart().state();
        expect(restored_state.pc == source_state.pc &&
                   restored_state.regs.read(simrv::xlen::RegId::T2) == 0x12345678,
               "checkpoint restores PC and integer registers");
        expect(restored_state.vtype == source_state.vtype && restored_state.vl == source_state.vl &&
                   restored_state.mepc == source_state.mepc && restored_state.pmpaddr[0] == 0x1234,
               "checkpoint restores vector, CSR, and PMP state");
        expect(
            restored_state.regs.read_fp(simrv::xlen::to_fp_reg_id(
                static_cast<simrv::xlen::RegId>(5))) == 0x7ff8000000001234 &&
                restored_state.regs
                        .read_vector(simrv::xlen::to_vec_reg_id(static_cast<simrv::xlen::RegId>(7)))
                        .u8[0] == 0xA5,
            "checkpoint restores FP and vector register-file bits");
        expect(restored.primary_hart().e_icount == 77 && restored.primary_hart().e_ccount == 91 &&
                   restored.primary_hart().clint_mmio.mcycle == 105 &&
                   restored_ram[123] == simrv::xlen::Byte{0xA5},
               "checkpoint restores counters and physical RAM");

        {
            std::ofstream bad(malformed, std::ios::binary | std::ios::trunc);
            bad << "SIMRVCP";
        }
        expect(!restored.load_checkpoint(malformed.string()).has_value(),
               "truncated checkpoint is rejected");
        auto mismatched_config = checkpoint_config;
        mismatched_config.isa.vlen = 128;
        simrv::core::Machine mismatched(mismatched_config);
        mismatched.set_ram_for_testing(restored_ram.data(), restored_ram.size());
        expect(!mismatched.load_checkpoint(checkpoint.string()).has_value(),
               "checkpoint with mismatched VLEN is rejected");
        std::error_code cleanup_error;
        std::filesystem::remove(checkpoint, cleanup_error);
        std::filesystem::remove(malformed, cleanup_error);
    }

    {
        using simrv::core::HostExitCode;
        using simrv::core::to_exit_code;
        expect(to_exit_code(HostExitCode::Success) == 0, "HostExitCode::Success is 0");
        expect(to_exit_code(HostExitCode::GeneralError) == 1, "HostExitCode::GeneralError is 1");
        expect(to_exit_code(HostExitCode::UsageError) == 2, "HostExitCode::UsageError is 2");
        expect(to_exit_code(HostExitCode::ConfigurationError) == 3,
               "HostExitCode::ConfigurationError is 3");
        expect(to_exit_code(HostExitCode::InitializationError) == 4,
               "HostExitCode::InitializationError is 4");
        expect(to_exit_code(HostExitCode::ExecutionError) == 5,
               "HostExitCode::ExecutionError is 5");
        expect(to_exit_code(HostExitCode::CheckpointError) == 6,
               "HostExitCode::CheckpointError is 6");
    }

    {
        using namespace simrv::util::elf;
        const auto path =
            std::filesystem::temp_directory_path() /
            ("simrv-offset-segment-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".elf");
        Elf32_Ehdr header{};
        header.e_ident[0] = 0x7f;
        header.e_ident[1] = 'E';
        header.e_ident[2] = 'L';
        header.e_ident[3] = 'F';
        header.e_ident[4] = kClass32;
        header.e_phoff = sizeof(header);
        header.e_phentsize = sizeof(Elf32_Phdr);
        header.e_phnum = 1;
        Elf32_Phdr segment{};
        segment.p_type = kLoadSegment;
        segment.p_offset = sizeof(header) + sizeof(segment);
        segment.p_paddr = 0x100;
        segment.p_filesz = 4;
        segment.p_memsz = 4;
        segment.p_flags = 1;
        {
            std::ofstream out(path, std::ios::binary);
            const uint32_t instruction = 0x00000013;
            out.write(reinterpret_cast<const char*>(&header), sizeof(header));
            out.write(reinterpret_cast<const char*>(&segment), sizeof(segment));
            out.write(reinterpret_cast<const char*>(&instruction), sizeof(instruction));
        }
        simrv::core::MachineConfig cfg{};
        cfg.tui.enabled = true;
        cfg.files.binary_path = path.string();
        simrv::core::Machine machine(cfg);
        const auto initialized = machine.initialize();
        expect(initialized.has_value(), "machine loads RAM-relative ELF segment");
        if (initialized && !machine.loaded_segments().empty()) {
            const auto actual = simrv::xlen::PhysAddr{machine.ram_view().base() + 0x100};
            expect(machine.loaded_segments().front().paddr == actual,
                   "prewarming records the physical destination of a RAM-relative segment");
            expect(machine.ram_view().unchecked_ptr(actual)[0] == simrv::xlen::Byte{0x13},
                   "RAM-relative ELF bytes are loaded at the recorded address");
            machine.prewarm_bram_caches();
            expect(machine.primary_hart().icache.line_state(actual) ==
                       simrv::memory::MesiState::Shared,
                   "cache prewarming uses the loaded segment's physical address");
        } else {
            expect(false, "loaded ELF segment is recorded");
        }
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    {
        simrv::core::MachineConfig cfg{};
        cfg.tui.enabled = true;
        simrv::core::Machine machine(cfg);
        expect(machine.initialize().has_value(), "default Machine initializes successfully");
        if constexpr (simrv::xlen::kIsXLen64) {
            expect(simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                  simrv::isa::IsaExtension::B),
                   "default RVA23S64 profile enables bitmanip extension (B)");
            expect(simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                  simrv::isa::IsaExtension::H),
                   "default RVA23S64 profile enables the H extension");
        } else {
            expect(!simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                   simrv::isa::IsaExtension::B),
                   "default RV32 profile (RVI20U32) does not enable bitmanip extension (B)");
        }
    }

    {
        using simrv::core::SoCDeviceKind;
        simrv::core::MachineConfig cfg{};
        cfg.tui.enabled = true;
        cfg.platform_profile = simrv::core::PlatformProfile::None;
        cfg.soc.disable_unlisted_devices = true;
        auto uart = simrv::core::soc_device_default(SoCDeviceKind::Uart);
        uart.base = simrv::xlen::PhysAddr{0x10010000};
        uart.irq = 5;
        auto rtc = simrv::core::soc_device_default(SoCDeviceKind::Rtc);
        rtc.base = simrv::xlen::PhysAddr{0x10011000};
        auto power = simrv::core::soc_device_default(SoCDeviceKind::Power);
        power.base = simrv::xlen::PhysAddr{0x10012000};
        auto dma = simrv::core::soc_device_default(SoCDeviceKind::DmaController);
        dma.base = simrv::xlen::PhysAddr{0x10013000};
        auto plic = simrv::core::soc_device_default(SoCDeviceKind::Plic);
        plic.base = simrv::xlen::PhysAddr{0x50010000};
        auto clint = simrv::core::soc_device_default(SoCDeviceKind::Clint);
        clint.base = simrv::xlen::PhysAddr{0x60010000};
        auto mtimer = simrv::core::soc_device_default(SoCDeviceKind::AclintMtimer);
        mtimer.base = simrv::xlen::PhysAddr{0x02020000};
        auto mswi = simrv::core::soc_device_default(SoCDeviceKind::AclintMswi);
        mswi.base = simrv::xlen::PhysAddr{0x02030000};
        auto imsic = simrv::core::soc_device_default(SoCDeviceKind::Imsic);
        imsic.base = simrv::xlen::PhysAddr{0x24010000};
        imsic.regions.front().base = simrv::xlen::PhysAddr{0x28010000};
        auto aplic = simrv::core::soc_device_default(SoCDeviceKind::Aplic);
        aplic.base = simrv::xlen::PhysAddr{0x0c010000};
        aplic.regions.front().base = simrv::xlen::PhysAddr{0x0d010000};
        cfg.soc.devices = {uart, rtc, power, dma, plic, clint, mtimer, mswi, imsic, aplic};

        simrv::core::Machine machine(cfg);
        expect(machine.initialize().has_value(), "machine accepts relocated built-in devices");
        const auto& router = machine.memory().system_bus().router();
        for (const auto& device : cfg.soc.devices) {
            auto* runtime_device = router.resolve_device(device.base);
            expect(runtime_device != nullptr,
                   "relocated device is registered at its configured base");
            if (runtime_device != nullptr) {
                expect(runtime_device->base_address() == device.base &&
                           runtime_device->size() == device.size,
                       "runtime device range matches configured descriptor");
            }
        }
        expect(router.resolve_device(imsic.regions.front().base) != nullptr &&
                   router.resolve_device(aplic.regions.front().base) != nullptr,
               "supervisor AIA windows follow their configured auxiliary regions");

        auto* runtime_uart = router.resolve_device(uart.base);
        if (runtime_uart != nullptr) {
            simrv::memory::TlChannelA enable_rx_irq{};
            enable_rx_irq.opcode = simrv::memory::TlOpcodeA::PutFullData;
            enable_rx_irq.address = simrv::xlen::PhysAddr{uart.base + simrv::mmio::kUartRegIerDlm};
            enable_rx_irq.size = 0;
            enable_rx_irq.data = 1;
            simrv::memory::TlChannelD response{};
            expect(runtime_uart->handle_request(enable_rx_irq, response),
                   "relocated UART handles requests relative to its configured base");
            machine.mutable_uart_for_testing()->push_rx_byte('x');
            machine.mutable_uart_for_testing()->advance_cycles(20'000);
            machine.mutable_uart_for_testing()->service_interrupts();
            expect((machine.primary_hart().plic_mmio.plic_pending[0] & (1U << uart.irq)) != 0,
                   "relocated UART raises its configured PLIC source");
        }
        auto& plic_controller = machine.primary_hart().plic_mmio;
        plic_controller.set_irq(simrv::core::kPlicSourceCount, true);
        expect((plic_controller.plic_pending[0] & (1U << simrv::core::kPlicSourceCount)) != 0,
               "PLIC runtime accepts its highest implemented source");
        expect(plic_controller.is_irq_asserted(simrv::core::kPlicSourceCount),
               "PLIC tracks physical line state as asserted");
        const auto pending_at_limit = plic_controller.plic_pending[0];
        plic_controller.set_irq(simrv::core::kPlicSourceCount + 1, true);
        expect(plic_controller.plic_pending[0] == pending_at_limit,
               "PLIC runtime ignores sources above its implemented limit");

        // Verify generic level-sensitive re-assertion upon completion (Finding 1)
        constexpr uint32_t kLevelTestIrq = 7;
        plic_controller.plic_priorities[kLevelTestIrq] = 1;
        plic_controller.plic_enables[0][0] = (1U << kLevelTestIrq);
        plic_controller.set_irq(kLevelTestIrq, true);
        expect((plic_controller.plic_pending[0] & (1U << kLevelTestIrq)) != 0,
               "PLIC pending set on level-assert");
        // Claim on context 0 (offset 0x200004)
        const auto claim_id = plic_controller.mmio_read(simrv::memory::MmioOffset{0x200004});
        expect(claim_id == kLevelTestIrq, "PLIC claim returns active IRQ source");
        expect((plic_controller.plic_pending[0] & (1U << kLevelTestIrq)) == 0,
               "PLIC pending cleared on claim");
        expect(plic_controller.is_irq_asserted(kLevelTestIrq),
               "PLIC still tracks physical line active while claimed");
        // Complete without dropping line -> must re-assert pending
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200004}, kLevelTestIrq);
        expect((plic_controller.plic_pending[0] & (1U << kLevelTestIrq)) != 0,
               "PLIC re-asserts pending on complete when level remains high");
        // Claim again while pending is re-asserted
        const auto claim_id2 = plic_controller.mmio_read(simrv::memory::MmioOffset{0x200004});
        expect(claim_id2 == kLevelTestIrq, "Second claim retrieves re-asserted IRQ");
        expect((plic_controller.plic_pending[0] & (1U << kLevelTestIrq)) == 0,
               "PLIC pending cleared on second claim");
        // Now drop line while claimed, then complete -> must stay clear
        plic_controller.set_irq(kLevelTestIrq, false);
        expect(!plic_controller.is_irq_asserted(kLevelTestIrq), "PLIC line dropped");
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200004}, kLevelTestIrq);
        expect((plic_controller.plic_pending[0] & (1U << kLevelTestIrq)) == 0,
               "PLIC pending stays clear after complete when level is low");
        const auto claim_id3 = plic_controller.mmio_read(simrv::memory::MmioOffset{0x200004});
        expect(claim_id3 == 0, "No pending interrupt after completion with level low");

        // Verify dynamic arbitration re-evaluation upon priority/threshold MMIO write
        constexpr uint32_t kDynIrq = 8;
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200000}, 5);     // Threshold = 5
        plic_controller.mmio_write(simrv::memory::MmioOffset{kDynIrq * 4}, 3);  // Priority = 3
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x2000},
                                   1U << kDynIrq);  // Enable IRQ 8
        plic_controller.set_irq(kDynIrq, true);
        machine.primary_hart().apply_pending_interrupt_lines(machine);
        expect((machine.primary_hart().state().mip & simrv::core::MipBit::Meip) == 0,
               "MEIP suppressed when priority (3) <= threshold (5)");

        // Lower threshold via MMIO -> must dynamically trigger update_mip
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200000},
                                   2);  // Threshold = 2 < Priority (3)
        machine.primary_hart().apply_pending_interrupt_lines(machine);
        expect((machine.primary_hart().state().mip & simrv::core::MipBit::Meip) != 0,
               "MEIP immediately asserts when threshold lowered below pending priority");

        // Raise threshold via MMIO -> must dynamically suppress MEIP
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200000},
                                   4);  // Threshold = 4 > Priority (3)
        machine.primary_hart().apply_pending_interrupt_lines(machine);
        expect((machine.primary_hart().state().mip & simrv::core::MipBit::Meip) == 0,
               "MEIP immediately suppresses when threshold raised above pending priority");

        // Clean up
        plic_controller.set_irq(kDynIrq, false);
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200000},
                                   0);  // Restore threshold to 0
        plic_controller.mmio_write(simrv::memory::MmioOffset{0x200004}, kDynIrq);  // Complete
        machine.primary_hart().apply_pending_interrupt_lines(machine);
    }

    {
        using simrv::core::SoCDeviceKind;
        auto soc = simrv::core::SoCConfig::virt_pcie();
        std::istringstream input{
            "[pcie]\n"
            "ecam_base = 0x34000000\n"
            "ecam_size = 5M\n"
            "mmio_base = 0x44000000\n"
            "mmio_size = 16M\n"
            "first_bus = 0\n"
            "last_bus = 4\n"
            "[device.virtio-block]\n"
            "pci_bus = 0\n"
            "pci_slot = 9\n"
            "pci_function = 2\n"
            "pci_intx_source = 30\n"};
        expect(simrv::core::parse_soc_config_stream(input, soc),
               "PCIe host and endpoint topology parse from SoC configuration");
        expect(soc.pcie.ecam_base == simrv::xlen::PhysAddr{0x34000000} &&
                   soc.pcie.mmio_base == simrv::xlen::PhysAddr{0x44000000},
               "SoC parser stores PCIe windows as physical addresses");
        const auto* endpoint = soc.find(SoCDeviceKind::VirtioMmioBlock);
        expect(endpoint != nullptr && endpoint->pci_slot == 9 && endpoint->pci_function == 2 &&
                   endpoint->pci_intx_source == 30,
               "PCI endpoint descriptor stores configured BDF and INTx source");
        expect(soc.validate().has_value(), "custom PCIe topology validates");
        std::ostringstream manifest;
        expect(simrv::util::serialize_soc_manifest(soc, manifest) &&
                   manifest.str().find("\"ecam_base\": 872415232") != std::string::npos &&
                   manifest.str().find("\"pci_bdf\": [0, 9, 2]") != std::string::npos &&
                   manifest.str().find("\"pci_intx_source\": 30") != std::string::npos,
               "SoC manifest records PCIe host and endpoint topology");

        if constexpr (sizeof(simrv::xlen::Address) == sizeof(uint32_t)) {
            auto invalid_width = simrv::core::SoCConfig::virt_pcie();
            std::istringstream too_wide{"[pcie]\necam_base = 0x100000000\n"};
            expect(!simrv::core::parse_soc_config_stream(too_wide, invalid_width),
                   "RV32 SoC parser rejects a PCIe base outside the address width");
        }

        auto invalid = simrv::core::SoCConfig::virt_pcie();
        invalid.pcie.ecam_size = 1U << 20U;
        expect(!invalid.validate(), "PCIe validation rejects insufficient ECAM capacity");
        invalid = simrv::core::SoCConfig::virt_pcie();
        invalid.pcie.ecam_base = simrv::xlen::PhysAddr{~simrv::xlen::Address{0} - 0x100};
        invalid.pcie.ecam_size = 0x200;
        expect(!invalid.validate(), "PCIe validation rejects overflowing host ranges");

        auto boot_config = simrv::core::SoCConfig::virt_pcie();
        std::istringstream boot_addresses{
            "[memory]\ndram_base = 0x80000000\ndram_size = 0x10000000\n"
            "[boot]\nreset_pc = 0x80200000\ntohost = 0x80001000\n"};
        expect(simrv::core::parse_soc_config_stream(boot_addresses, boot_config) &&
                   boot_config.dram_base == simrv::xlen::PhysAddr{0x80000000} &&
                   boot_config.reset_pc == simrv::xlen::VirtAddr{0x80200000} &&
                   boot_config.tohost == simrv::xlen::PhysAddr{0x80001000},
               "SoC parser preserves physical and virtual address domains for boot settings");
        if constexpr (sizeof(simrv::xlen::Address) == sizeof(uint32_t)) {
            auto invalid_width = simrv::core::SoCConfig::virt_pcie();
            std::istringstream too_wide{"[boot]\nreset_pc = 0x100000000\n"};
            expect(!simrv::core::parse_soc_config_stream(too_wide, invalid_width),
                   "RV32 SoC parser rejects a reset PC outside the address width");
        }
        invalid = simrv::core::SoCConfig::virt_pcie();
        invalid.disable_unlisted_devices = true;
        auto duplicate = simrv::core::soc_device_default(SoCDeviceKind::VirtioMmioBlock);
        duplicate.pci_slot = 2;
        auto duplicate_console = simrv::core::soc_device_default(SoCDeviceKind::VirtioMmioConsole);
        duplicate_console.pci_slot = 2;
        invalid.devices = {duplicate, duplicate_console};
        expect(!invalid.validate(), "PCIe validation rejects duplicate endpoint BDFs");
        invalid = simrv::core::SoCConfig::virt_pcie();
        invalid.disable_unlisted_devices = true;
        auto bad_irq = simrv::core::soc_device_default(SoCDeviceKind::VirtioMmioBlock);
        bad_irq.pci_intx_source = 32;
        invalid.devices = {bad_irq};
        expect(!invalid.validate(), "PCIe validation rejects out-of-range INTx sources");

        auto boundary_irq = simrv::core::SoCConfig::virt_mmio();
        auto uart = simrv::core::soc_device_default(SoCDeviceKind::Uart);
        uart.irq = simrv::core::kPlicSourceCount;
        boundary_irq.devices.push_back(uart);
        expect(boundary_irq.validate().has_value(), "PLIC source 31 is accepted by SoC validation");
        boundary_irq.devices.back().irq = simrv::core::kPlicSourceCount + 1;
        expect(!boundary_irq.validate(), "PLIC source 32 is rejected by SoC validation");

        auto boundary_pci = simrv::core::SoCConfig::virt_pcie();
        boundary_pci.disable_unlisted_devices = true;
        auto pci_block = simrv::core::soc_device_default(SoCDeviceKind::VirtioMmioBlock);
        pci_block.pci_intx_source = simrv::core::kPlicSourceCount;
        boundary_pci.devices = {pci_block};
        expect(boundary_pci.validate().has_value(),
               "PCIe INTx source 31 is accepted by SoC validation");
    }

    {
        using simrv::core::SoCDeviceKind;
        simrv::core::MachineConfig cfg{};
        cfg.tui.enabled = true;
        cfg.soc.disable_unlisted_devices = true;
        cfg.soc.pcie.ecam_base = simrv::xlen::PhysAddr{0x34000000};
        cfg.soc.pcie.ecam_size = 1U << 20U;
        cfg.soc.pcie.first_bus = 4;
        cfg.soc.pcie.last_bus = 4;
        cfg.soc.pcie.mmio_base = simrv::xlen::PhysAddr{0x44000000};
        cfg.soc.pcie.mmio_size = 16U << 20U;
        auto block = simrv::core::soc_device_default(SoCDeviceKind::VirtioMmioBlock);
        block.pci_bus = 4;
        block.pci_slot = 9;
        block.pci_function = 2;
        block.pci_intx_source = 30;
        cfg.soc.devices = {simrv::core::soc_device_default(SoCDeviceKind::Plic), block};
        simrv::core::Machine machine(cfg);
        expect(machine.initialize().has_value(), "machine accepts relocated PCIe topology");
        const auto& router = machine.memory().system_bus().router();
        auto* ecam_node = router.resolve_device(simrv::xlen::PhysAddr{cfg.soc.pcie.ecam_base});
        auto* mmio_node = router.resolve_device(simrv::xlen::PhysAddr{cfg.soc.pcie.mmio_base});
        expect(ecam_node != nullptr && ecam_node->base_address() == cfg.soc.pcie.ecam_base &&
                   ecam_node->size() == cfg.soc.pcie.ecam_size,
               "relocated ECAM window is registered on the system bus");
        expect(mmio_node != nullptr && mmio_node->base_address() == cfg.soc.pcie.mmio_base &&
                   mmio_node->size() == cfg.soc.pcie.mmio_size,
               "relocated PCIe MMIO window is registered on the system bus");
        constexpr simrv::xlen::Address config_offset = (9U << 15U) | (2U << 12U);
        if (machine.pcie_root() != nullptr) {
            machine.pcie_root()->ecam_write(config_offset + 0x10, 0x44001000U, 4);
        }
        if (ecam_node != nullptr && mmio_node != nullptr) {
            simrv::memory::TlChannelA request{};
            simrv::memory::TlChannelD response{};
            request.opcode = simrv::memory::TlOpcodeA::Get;
            request.size = 2;
            request.address = simrv::xlen::PhysAddr{cfg.soc.pcie.ecam_base + config_offset};
            expect(ecam_node->handle_request(request, response) &&
                       (response.data & 0xffffU) == 0x1af4U,
                   "system-bus ECAM node serves the configured endpoint BDF");
            request.opcode = simrv::memory::TlOpcodeA::PutFullData;
            request.address = simrv::xlen::PhysAddr{cfg.soc.pcie.mmio_base + 0x1000};
            request.data = 1;
            expect(mmio_node->handle_request(request, response),
                   "system-bus PCIe MMIO node accepts a feature-selector write");
            request.opcode = simrv::memory::TlOpcodeA::Get;
            request.address = simrv::xlen::PhysAddr{cfg.soc.pcie.mmio_base + 0x1004};
            const bool mmio_read_ok = mmio_node->handle_request(request, response);
            expect(
                mmio_read_ok && response.data == simrv::device::virtio::kVirtioFVersion1FeatureWord,
                "system-bus PCIe MMIO node routes into the configured aperture");
        }
        if (machine.pcie_root() != nullptr) {
            const auto id = machine.pcie_root()->ecam_read(config_offset, 4);
            expect((id & 0xffffU) == 0x1af4U, "configured PCI endpoint is discoverable at its BDF");
            machine.pcie_root()->mmio_write(simrv::xlen::PhysAddr{0x44001000}, 1, 4);
            const auto bar_count = machine.pcie_root()->active_bar_count();
            const auto feature_word =
                machine.pcie_root()->mmio_read(simrv::xlen::PhysAddr{0x44001004}, 4);
            expect(bar_count == 1 &&
                       feature_word == simrv::device::virtio::kVirtioFVersion1FeatureWord,
                   "configured PCI BAR is routed through relocated MMIO aperture");
            if (auto* endpoint = machine.pcie_root()->get_device(
                    simrv::device::PciBusNumber{4}, simrv::device::PciDeviceNumber{9},
                    simrv::device::PciFunctionNumber{2})) {
                endpoint->trigger_irq();
                expect((machine.primary_hart().plic_mmio.plic_pending[0] & (1U << 30U)) != 0,
                       "configured PCI endpoint asserts its configured INTx source");
            } else {
                expect(false, "configured PCI endpoint is attached to the root complex");
            }
        }
    }

    if constexpr (simrv::xlen::kIsXLen64) {
        simrv::core::MachineConfig user_profile_cfg{};
        user_profile_cfg.execution.profile = simrv::isa::ArchitectureProfile::Rva23U64;
        user_profile_cfg.tui.enabled = true;
        simrv::core::Machine user_profile_machine(user_profile_cfg);
        expect(user_profile_machine.initialize().has_value(),
               "RVA23U64 profile machine initializes successfully");
        expect(!simrv::isa::misa_has_extension(user_profile_machine.primary_hart().state().misa,
                                               simrv::isa::IsaExtension::H),
               "RVA23U64 profile does not enable the supervisor hypervisor extension");
    }

    {
        std::array<std::string, 3> args_str = {"SimRV", "-m", "guest.elf"};
        std::array<char*, 3> args{};
        for (size_t i = 0; i < args_str.size(); ++i) args[i] = args_str[i].data();
        auto parsed = simrv::util::parse_command_line(args);
        expect(parsed.has_value(), "default CLI args parse");
        if (parsed) {
            auto cfg = parsed->options.to_machine_config();
            cfg.tui.enabled = true;
            simrv::core::Machine machine(cfg);
            expect(machine.initialize().has_value(),
                   "CLI-configured Machine initializes successfully");
            if constexpr (simrv::xlen::kIsXLen64) {
                expect(simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                      simrv::isa::IsaExtension::B),
                       "CLI-configured Machine initial misa enables bitmanip extension (B)");
                expect(simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                      simrv::isa::IsaExtension::H),
                       "CLI default RVA23S64 profile enables the H extension");
            } else {
                expect(!simrv::isa::misa_has_extension(machine.primary_hart().state().misa,
                                                       simrv::isa::IsaExtension::B),
                       "CLI default RVI20U32 profile omits bitmanip extension (B)");
            }
        }
    }

    {
        const auto parse_cli = [](std::vector<std::string> args_str) {
            std::vector<char*> args;
            for (auto& s : args_str) args.push_back(s.data());
            return simrv::util::parse_command_line(args);
        };

        expect(!parse_cli({"SimRV", "--validate-config", "configs/models/ibex.cfg"}).has_value(),
               "configuration validation is delegated to simrv-config-wizard");

        expect(!parse_cli({"SimRV", "--check-cpu-model", "configs/models/ibex.cfg"}).has_value(),
               "CLI rejects retired alias --check-cpu-model");
        expect(!parse_cli({"SimRV", "--verify-cpu-model", "configs/models/ibex.cfg"}).has_value(),
               "CLI rejects retired alias --verify-cpu-model");
        expect(!parse_cli({"SimRV", "--export-soc-manifest", "virt-pcie"}).has_value(),
               "CLI rejects retired alias --export-soc-manifest");
        expect(!parse_cli({"SimRV", "--export-cpu-model", "tiny"}).has_value(),
               "CLI rejects retired alias --export-cpu-model");

        expect(!parse_cli({"SimRV", "config", "validate", "virt-pcie"}).has_value(),
               "configuration subcommands are delegated to simrv-config-wizard");
    }

    {
        // CPU config parser ISA spec validation
        expect(simrv::isa::parse_isa_spec("rv64gcbv").has_value(),
               "isa::parse_isa_spec accepts canonical GCBV single-letter extensions");
        const auto gcv_zb_spec = simrv::isa::parse_isa_spec("rv64gcv_zba_zbb_zbs");
        expect(gcv_zb_spec.has_value() && gcv_zb_spec->has(simrv::isa::IsaExtension::V) &&
                   !gcv_zb_spec->extensions.empty(),
               "isa::parse_isa_spec accepts ratified GCV with explicit bitmanip extensions");

        std::istringstream stream(
            "[cpu]\nname = \"test_core\"\nisa_preset = \"gcv_zba_zbb_zbs\"\n"
            "[device.clint]\nname = \"clint0\"\nbase = 0x2000000\nsize = 0x10000\n"
            "[device.plic]\nname = \"plic0\"\nbase = 0xc000000\nsize = 0x400000\n"
            "[smp]\nhart_count = 2\n");
        simrv::pipeline::CpuModelConfig cfg{};
        expect(simrv::core::parse_cpu_config_stream(stream, cfg),
               "parse_cpu_config_stream successfully parses config with gcv_zba_zbb_zbs and "
               "device/smp "
               "sections");
        expect(cfg.isa.has(simrv::isa::IsaExtension::V),
               "gcv_zba_zbb_zbs config enables V extension in IsaSpec");
        expect(std::ranges::find(cfg.isa_extensions, "zba") != cfg.isa_extensions.end(),
               "gcv_zba_zbb_zbs config automatically includes zba");
        expect(std::ranges::find(cfg.isa_extensions, "zbb") != cfg.isa_extensions.end(),
               "gcv_zba_zbb_zbs config automatically includes zbb");
        expect(std::ranges::find(cfg.isa_extensions, "zbs") != cfg.isa_extensions.end(),
               "gcv_zba_zbb_zbs config automatically includes zbs");
    }

    {
        // CLI --log-stderr option parsing and Logger control
        std::array<std::string, 4> log_stderr_str = {"SimRV", "--log-stderr", "-m", "guest.bin"};
        std::array<char*, 4> log_stderr_args = {log_stderr_str[0].data(), log_stderr_str[1].data(),
                                                log_stderr_str[2].data(), log_stderr_str[3].data()};
        auto parsed = simrv::util::parse_command_line(log_stderr_args);
        expect(parsed.has_value() && parsed->options.log_stderr,
               "--log-stderr is parsed into runtime options");

        simrv::log::set_log_to_stderr(true);
        expect(simrv::log::get_log_to_stderr(), "simrv::log::get_log_to_stderr() reflects true");
        simrv::log::set_log_to_stderr(false);
        expect(!simrv::log::get_log_to_stderr(), "simrv::log::get_log_to_stderr() reflects false");
    }

    {
        // Terminal mode restoration idempotency and state safety
        expect(!simrv::util::global_termios_active().load(),
               "global_termios_active is initially false");
        simrv::util::global_termios_active().store(true);
        simrv::util::restore_terminal_mode();
        expect(!simrv::util::global_termios_active().load(),
               "restore_terminal_mode atomically resets active flag");
    }

    {
        const auto profile = simrv::isa::parse_isa_spec("rv64gcbvh");
        expect(profile.has_value() && simrv::debug::spike_isa_string(profile->misa_bits) ==
                                          std::format("rv{}gcbvh", simrv::xlen::kXLenBits),
               "Spike ISA string uses canonical C/B/V/H ordering");
    }

    {
        // Stdin platform config parsing with unified [cpu] and [soc] sections
        std::istringstream combined_stream(
            "[cpu]\nname = \"piped_core\"\nisa_preset = \"gcv_zba_zbb_zbs\"\n"
            "[soc]\nname = \"piped_soc\"\ndram_base = 0x80000000\ndram_size = 0x10000000\n");
        simrv::pipeline::CpuModelConfig cpu_cfg{};
        simrv::core::SoCConfig soc_cfg{};
        expect(simrv::core::parse_cpu_config_stream(combined_stream, cpu_cfg),
               "parse_cpu_config_stream parses piped stream");
        combined_stream.clear();
        combined_stream.seekg(0);
        expect(simrv::core::parse_soc_config_stream(combined_stream, soc_cfg),
               "parse_soc_config_stream parses piped stream");
        expect(cpu_cfg.name == "piped_core", "stream populated CPU name");
        expect(soc_cfg.name == "piped_soc", "stream populated SoC name");
    }

    {
        // CPU model export stays in the simulator; scaffolding belongs to simrv-tools.
        std::array<std::string, 4> dump_cpu_str = {"SimRV", "--dump-cpu-model", "balanced", "-"};
        std::array<char*, 4> dump_cpu_args = {dump_cpu_str[0].data(), dump_cpu_str[1].data(),
                                              dump_cpu_str[2].data(), dump_cpu_str[3].data()};
        auto parsed_dump = simrv::util::parse_command_line(dump_cpu_args);
        expect(parsed_dump.has_value() &&
                   parsed_dump->action == simrv::util::CliAction::DumpCpuModel &&
                   parsed_dump->options.dump_cpu_model_target == "balanced" &&
                   parsed_dump->options.dump_cpu_model_output == "-",
               "--dump-cpu-model exports a preset to standard output");

        std::array<std::string, 3> scaffold_str = {"SimRV", "--scaffold-cpu-model", "-"};
        std::array<char*, 3> scaffold_args = {scaffold_str[0].data(), scaffold_str[1].data(),
                                              scaffold_str[2].data()};
        auto parsed_scaffold = simrv::util::parse_command_line(scaffold_args);
        expect(!parsed_scaffold.has_value(), "simrv rejects the removed CPU scaffold flag");

        std::array<std::string, 3> soc_flag = {"SimRV", "--dump-soc-manifest", "virt-pcie"};
        std::array<char*, 3> soc_flag_args = {soc_flag[0].data(), soc_flag[1].data(),
                                              soc_flag[2].data()};
        expect(!simrv::util::parse_command_line(soc_flag_args).has_value(),
               "SoC manifest export has a single config subcommand");

        // -r/--trace-range diagnostics refer to -r
        std::array<std::string, 4> trace_range_str = {"SimRV", "-r", "invalid_start", "100"};
        std::array<char*, 4> trace_range_args = {
            trace_range_str[0].data(), trace_range_str[1].data(), trace_range_str[2].data(),
            trace_range_str[3].data()};
        auto parsed_trace = simrv::util::parse_command_line(trace_range_args);
        expect(!parsed_trace.has_value() && parsed_trace.error().find("-r") != std::string::npos,
               "-r invalid number error message references -r instead of -t");
    }

    {
        for (const std::string_view removed_option :
             {"--server", "--listen-tui", "--attach", "--debug-mode", "--debug", "-d", "-g",
              "--port", "-p", "-M", "-P", "-w", "-x"}) {
            std::array<std::string, 2> storage = {"SimRV", std::string(removed_option)};
            std::array<char*, 2> args = {storage[0].data(), storage[1].data()};
            const auto parsed = simrv::util::parse_command_line(args);
            expect(!parsed.has_value() && parsed.error().contains("unknown option"),
                   "removed debug and attach options are rejected as unknown options");
        }
    }

    {
        // Deterministic clock divider and frequency CLI options
        std::array<std::string, 7> freq_str = {"SimRV", "--cpu-clock", "100MHz",   "--timebase-hz",
                                               "10MHz", "-m",          "guest.elf"};
        std::array<char*, 7> freq_args{};
        for (size_t i = 0; i < freq_str.size(); ++i) freq_args[i] = freq_str[i].data();
        const auto parsed_freq = simrv::util::parse_command_line(freq_args);
        expect(parsed_freq.has_value() && parsed_freq->options.cpu_clock_hz == 100'000'000ULL,
               "--cpu-clock 100MHz parsed correctly");
        expect(parsed_freq.has_value() && parsed_freq->options.timebase_hz == 10'000'000ULL,
               "--timebase-hz 10MHz parsed correctly");

        // Alias --clock-hz
        std::array<std::string, 5> alias_str = {"SimRV", "--clock-hz", "1GHz", "-m", "guest.elf"};
        std::array<char*, 5> alias_args{};
        for (size_t i = 0; i < alias_str.size(); ++i) alias_args[i] = alias_str[i].data();
        const auto parsed_alias = simrv::util::parse_command_line(alias_args);
        expect(parsed_alias.has_value() && parsed_alias->options.cpu_clock_hz == 1'000'000'000ULL,
               "--clock-hz 1GHz parsed correctly");

        // Invalid frequency rejected
        std::array<std::string, 5> bad_freq_str = {"SimRV", "--cpu-clock", "invalid", "-m",
                                                   "guest.elf"};
        std::array<char*, 5> bad_freq_args{};
        for (size_t i = 0; i < bad_freq_str.size(); ++i) bad_freq_args[i] = bad_freq_str[i].data();
        const auto parsed_bad = simrv::util::parse_command_line(bad_freq_args);
        expect(!parsed_bad.has_value(), "invalid frequency string is rejected");

        // Timebase > CPU clock validation failure
        simrv::core::MachineConfig bad_cfg{};
        bad_cfg.execution.cpu_clock_hz = 10'000'000ULL;
        bad_cfg.execution.timebase_hz = 100'000'000ULL;
        expect(!bad_cfg.validate().has_value(),
               "timebase > cpu_clock is rejected by config validation");

        bad_cfg = {};
        bad_cfg.execution.cpu_clock_hz = std::numeric_limits<uint32_t>::max();
        bad_cfg.execution.timebase_hz = std::numeric_limits<uint32_t>::max();
        expect(bad_cfg.validate().has_value(),
               "CPU and timebase frequencies at the FDT u32 boundary are accepted");
        bad_cfg.execution.cpu_clock_hz =
            static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1U;
        bad_cfg.execution.timebase_hz = simrv::core::timing::kTimebaseHz;
        expect(!bad_cfg.validate().has_value(),
               "CPU frequency above the FDT u32 boundary is rejected");
        bad_cfg.execution.cpu_clock_hz =
            static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1U;
        bad_cfg.execution.timebase_hz =
            static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1U;
        const auto invalid_timebase = bad_cfg.validate();
        expect(!invalid_timebase.has_value() &&
                   invalid_timebase.error().contains("timebase-frequency"),
               "timebase frequency above the FDT u32 boundary is rejected precisely");

        // DeterministicClockDivider unit verification: exact divider
        {
            simrv::core::timing::DeterministicClockDivider divider(100'000'000ULL, 10'000'000ULL);
            expect(divider.is_exact_multiple, "100MHz:10MHz is an exact divider");
            expect(divider.exact_cycles_per_tick == 10, "100MHz:10MHz divider ratio is 10");

            std::atomic<simrv::xlen::Counter> mtime{0};
            uint32_t rtc_divider = 0;
            for (size_t c = 0; c < 100; ++c) {
                (void)divider.advance_ca_cycle(rtc_divider, mtime);
            }
            expect(mtime.load() == 10,
                   "100 CA cycles at 10:1 ratio produces exactly 10 mtime ticks");
            expect(rtc_divider == 0, "rtc_divider wrapped cleanly to 0");

            // Fast cycles advancement
            divider.reset();
            mtime.store(0);
            rtc_divider = 0;
            const uint64_t ticks = divider.advance_fast_cycles(100, rtc_divider, mtime);
            expect(ticks == 10, "advance_fast_cycles returns 10 elapsed ticks");
            expect(mtime.load() == 10,
                   "100 fast cycles at 10:1 ratio produces exactly 10 mtime ticks");
            expect(rtc_divider == 0, "rtc_divider wrapped cleanly to 0");
        }

        // DeterministicClockDivider unit verification: fractional divider
        {
            simrv::core::timing::DeterministicClockDivider divider(100'000'000ULL, 30'000'000ULL);
            expect(!divider.is_exact_multiple, "100MHz:30MHz is fractional");

            std::atomic<simrv::xlen::Counter> mtime_ca{0};
            uint32_t rtc_ca = 0;
            for (size_t c = 0; c < 100; ++c) {
                (void)divider.advance_ca_cycle(rtc_ca, mtime_ca);
            }
            expect(mtime_ca.load() == 30,
                   "100 CA cycles at 100MHz:30MHz produces exactly 30 mtime ticks");

            // Equivalence with fast advancement
            divider.reset();
            std::atomic<simrv::xlen::Counter> mtime_fast{0};
            uint32_t rtc_fast = 0;
            const uint64_t fast_ticks = divider.advance_fast_cycles(100, rtc_fast, mtime_fast);
            expect(fast_ticks == 30, "advance_fast_cycles returns 30 fractional ticks");
            expect(mtime_fast.load() == mtime_ca.load(),
                   "Deterministic equivalence: fast advancement matches CA cycle stepping "
                   "exactly");
        }

        // RISC-V Hardware Performance Monitor (Zihpm) and PerformanceCounters verification
        {
            simrv::core::PerformanceCounters perf;
            perf.reset();
            expect(perf.read_hpmevent(3) == 0, "Initial hpmevent3 is 0");
            expect(perf.read_hpmcounter(3) == 0, "Initial hpmcounter3 is 0");

            // Configure counter 3 to monitor instructions (event 2)
            perf.write_hpmevent(3, static_cast<uint64_t>(simrv::core::HpmEvent::Instructions));
            expect(perf.read_hpmevent(3) == 2, "Configured hpmevent3 reads back event ID 2");

            // Event notification increments configured counter
            perf.notify_event(simrv::core::HpmEvent::Instructions, 10);
            expect(perf.read_hpmcounter(3) == 10, "Counter 3 incremented by 10 on matching event");

            // Unrelated event does not affect counter 3
            perf.notify_event(simrv::core::HpmEvent::ICacheMiss, 5);
            expect(perf.read_hpmcounter(3) == 10, "Counter 3 unchanged on non-matching event");

            // Counter write updates value
            perf.write_hpmcounter(3, 100);
            expect(perf.read_hpmcounter(3) == 100, "Counter 3 write updates value to 100");

            // Inhibit bit suppresses counting
            constexpr uint32_t kInhibitCounter3 = 1U << 3;
            perf.notify_event(simrv::core::HpmEvent::Instructions, 15, kInhibitCounter3);
            expect(perf.read_hpmcounter(3) == 100,
                   "Counter 3 suppressed when inhibited via mcountinhibit");

            constexpr uint64_t kVsInhibit = uint64_t{1} << 59;
            constexpr uint64_t kVuInhibit = uint64_t{1} << 58;
            const auto instruction_event =
                static_cast<uint64_t>(simrv::core::HpmEvent::Instructions);
            perf.write_hpmevent(4, instruction_event | kVsInhibit);
            expect(perf.read_hpmevent(4) == (instruction_event | kVsInhibit),
                   "VS inhibit bit reads back when H is implemented");
            perf.notify_event(simrv::core::HpmEvent::Instructions, 1, 0,
                              simrv::xlen::PrivilegeLevel::Supervisor, true);
            expect(perf.read_hpmcounter(4) == 0, "VS inhibit suppresses VS-mode events");
            perf.notify_event(simrv::core::HpmEvent::Instructions, 1, 0,
                              simrv::xlen::PrivilegeLevel::Supervisor, false);
            expect(perf.read_hpmcounter(4) == 1, "VS inhibit does not suppress HS-mode events");

            perf.write_hpmevent(5, instruction_event | kVuInhibit);
            perf.notify_event(simrv::core::HpmEvent::Instructions, 1, 0,
                              simrv::xlen::PrivilegeLevel::User, true);
            expect(perf.read_hpmcounter(5) == 0, "VU inhibit suppresses VU-mode events");
            perf.notify_event(simrv::core::HpmEvent::Instructions, 1, 0,
                              simrv::xlen::PrivilegeLevel::User, false);
            expect(perf.read_hpmcounter(5) == 1, "VU inhibit does not suppress U-mode events");
            perf.write_hpmevent(6, instruction_event | kVuInhibit, false);
            expect(perf.read_hpmevent(6) == instruction_event,
                   "VS/VU inhibit bits are WARL zero without H");

            // Instruction retirement recording with latency and stalls
            perf.record_retire(simrv::isa::ADDI, 4);
            expect(perf.inst_count(simrv::isa::ADDI) == 1, "Instruction count for ADDI is 1");
            expect(perf.inst_cycles(simrv::isa::ADDI) == 4, "Cumulative cycles for ADDI is 4");
            expect(perf.inst_stalls(simrv::isa::ADDI) == 3, "Stall cycles for ADDI is 3");
        }
    }

    {
        std::istringstream uart_config(
            "[soc]\nname = \"uart-clock-test\"\ndram_base = 0x80000000\n"
            "dram_size = 0x10000000\n[device.uart]\nclock_hz = 1843200\n");
        simrv::core::SoCConfig soc{};
        expect(simrv::core::parse_soc_config_stream(uart_config, soc),
               "SoC parser accepts a configured UART input clock");
        const auto uart = std::ranges::find_if(soc.devices, [](const auto& device) {
            return device.kind == simrv::core::SoCDeviceKind::Uart;
        });
        expect(uart != soc.devices.end() && uart->clock_hz == 1'843'200,
               "normalized UART descriptor retains its input clock");
        std::ostringstream manifest;
        expect(simrv::util::serialize_soc_manifest(soc, manifest) &&
                   manifest.str().find("\"clock_hz\": 1843200") != std::string::npos,
               "SoC manifest emits the UART input clock");
    }

    {
        // Machine ownership and testing RAM lifecycle (consolidated from MachineOwnershipTests)
        simrv::core::Machine machine;
        expect(&machine.primary_hart() == &machine.hart(), "primary_hart matches hart(0)");

        machine.add_hart_for_testing(std::make_unique<simrv::core::CPU>());
        expect(machine.num_harts() == 2, "num_harts is 2 after add_hart_for_testing");
        expect(&machine.hart(1) != &machine.primary_hart(),
               "hart(1) is distinct from primary_hart");

        constexpr size_t kRamBytes = 4096;
        expect(machine.allocate_ram_for_testing(kRamBytes), "allocate_ram_for_testing succeeds");
        expect(machine.ram_data() != nullptr, "ram_data is non-null after allocation");
        expect(std::all_of(machine.ram_data(), machine.ram_data() + kRamBytes,
                           [](simrv::xlen::Byte byte) { return byte == simrv::xlen::Byte{0}; }),
               "ram_data is zero-initialized");

        machine.ram_data()[0] = simrv::xlen::Byte{0x5a};
        expect(machine.ram_data()[0] == simrv::xlen::Byte{0x5a}, "ram_data mutation persists");
        machine.release_ram_for_testing();
        expect(machine.ram_data() == nullptr, "ram_data is null after release");

        machine.primary_hart().state().pc = simrv::xlen::VirtAddr{0x80001234};
        machine.primary_hart().e_icount = 42;
        machine.publish_tui_execution_snapshot_for_testing();
        const auto snapshot = machine.tui_execution_snapshot();
        expect(snapshot.pc == 0x80001234 && snapshot.instruction_count == 42,
               "snapshot matches execution state");
    }

    {
        // Modern CLI subcommand tests
        std::array<std::string, 2> doctor_args_str = {"simrv", "doctor"};
        std::array<char*, 2> doctor_args = {doctor_args_str[0].data(), doctor_args_str[1].data()};
        auto parsed_doctor = simrv::util::parse_command_line(doctor_args);
        expect(parsed_doctor.has_value() && parsed_doctor->action == simrv::util::CliAction::Doctor,
               "doctor subcommand maps to CliAction::Doctor");

        std::array<std::string, 3> completion_args_str = {"simrv", "completion", "zsh"};
        std::array<char*, 3> completion_args = {completion_args_str[0].data(),
                                                completion_args_str[1].data(),
                                                completion_args_str[2].data()};
        expect(!simrv::util::parse_command_line(completion_args).has_value(),
               "completion generation is a standalone tool");
        expect(simrv::util::generate_shell_completion("zsh").find("#compdef simrv") !=
                   std::string::npos,
               "generate_shell_completion produces valid zsh completion script");
        expect(simrv::util::generate_shell_completion("bash").find("complete -F _simrv simrv") !=
                   std::string::npos,
               "generate_shell_completion produces valid bash completion script");
        expect(simrv::util::generate_shell_completion("fish").find("complete -c simrv") !=
                   std::string::npos,
               "generate_shell_completion produces valid fish completion script");

        std::array<std::string, 3> explain_args_str = {"simrv", "explain", "0x13"};
        std::array<char*, 3> explain_args = {explain_args_str[0].data(), explain_args_str[1].data(),
                                             explain_args_str[2].data()};
        auto parsed_explain = simrv::util::parse_command_line(explain_args);
        expect(
            parsed_explain.has_value() &&
                parsed_explain->action == simrv::util::CliAction::ExplainQuery &&
                parsed_explain->options.explain_query == "0x13" &&
                parsed_explain->options.explain_query_type == simrv::util::ExplainQueryType::Auto,
            "explain subcommand accepts hexadecimal instruction query");

        std::array<std::string, 4> explain_profile_args_str = {"simrv", "explain", "profile",
                                                               "RVA23S64"};
        std::array<char*, 4> explain_profile_args = {
            explain_profile_args_str[0].data(), explain_profile_args_str[1].data(),
            explain_profile_args_str[2].data(), explain_profile_args_str[3].data()};
        auto parsed_explain_profile = simrv::util::parse_command_line(explain_profile_args);
        expect(parsed_explain_profile.has_value() &&
                   parsed_explain_profile->action == simrv::util::CliAction::ExplainQuery &&
                   parsed_explain_profile->options.explain_query == "RVA23S64" &&
                   parsed_explain_profile->options.explain_query_type ==
                       simrv::util::ExplainQueryType::Profile,
               "typed explain profile query is parsed");

        std::array<std::string, 3> explain_instruction_args_str = {"simrv", "explain", "ADD"};
        std::array<char*, 3> explain_instruction_args = {explain_instruction_args_str[0].data(),
                                                         explain_instruction_args_str[1].data(),
                                                         explain_instruction_args_str[2].data()};
        auto parsed_explain_instruction = simrv::util::parse_command_line(explain_instruction_args);
        expect(parsed_explain_instruction.has_value() &&
                   parsed_explain_instruction->options.explain_query == "ADD" &&
                   parsed_explain_instruction->options.explain_query_type ==
                       simrv::util::ExplainQueryType::Auto,
               "bare explain instruction query is parsed");

        std::array<std::string, 3> removed_explain_flag_args_str = {"simrv", "--explain-inst",
                                                                    "0x13"};
        std::array<char*, 3> removed_explain_flag_args = {removed_explain_flag_args_str[0].data(),
                                                          removed_explain_flag_args_str[1].data(),
                                                          removed_explain_flag_args_str[2].data()};
        expect(!simrv::util::parse_command_line(removed_explain_flag_args).has_value(),
               "removed legacy explain flags are rejected");
        removed_explain_flag_args_str[1] = "--explain";
        removed_explain_flag_args[1] = removed_explain_flag_args_str[1].data();
        expect(!simrv::util::parse_command_line(removed_explain_flag_args).has_value(),
               "removed explain alias is rejected");

        std::array<std::string, 3> run_args_str = {"simrv", "run", "guest.elf"};
        std::array<char*, 3> run_args = {run_args_str[0].data(), run_args_str[1].data(),
                                         run_args_str[2].data()};
        auto parsed_run = simrv::util::parse_command_line(run_args);
        expect(parsed_run.has_value() && parsed_run->action == simrv::util::CliAction::Run &&
                   parsed_run->options.fn_memimg == "guest.elf" &&
                   parsed_run->options.explicit_cli_mode && !parsed_run->options.tuimode,
               "run subcommand defaults to headless CLI execution");

        std::array<std::string, 7> bench_args_str = {"simrv", "bench",     "guest.elf", "--runs",
                                                     "12",    "--warmups", "3"};
        std::array<char*, 7> bench_args = {bench_args_str[0].data(), bench_args_str[1].data(),
                                           bench_args_str[2].data(), bench_args_str[3].data(),
                                           bench_args_str[4].data(), bench_args_str[5].data(),
                                           bench_args_str[6].data()};
        auto parsed_bench = simrv::util::parse_command_line(bench_args);
        expect(!parsed_bench.has_value(), "benchmarking is delegated to simrv-benchmark");

        std::array<std::string, 4> config_args_str = {"simrv", "config", "validate", "virt-pcie"};
        std::array<char*, 4> cfg_val_args = {config_args_str[0].data(), config_args_str[1].data(),
                                             config_args_str[2].data(), config_args_str[3].data()};
        auto parsed_config = simrv::util::parse_command_line(cfg_val_args);
        expect(!parsed_config.has_value(), "config tooling is delegated to simrv-config-wizard");

        std::array<std::string, 4> export_args_str = {"simrv", "config", "export-soc", "virt-pcie"};
        std::array<char*, 4> export_args = {export_args_str[0].data(), export_args_str[1].data(),
                                            export_args_str[2].data(), export_args_str[3].data()};
        const auto parsed_export = simrv::util::parse_command_line(export_args);
        expect(parsed_export.has_value() &&
                   parsed_export->action == simrv::util::CliAction::ExportSoCManifest &&
                   parsed_export->options.soc_manifest_preset == "virt-pcie",
               "config export-soc is the canonical SoC manifest command");

        std::array<std::string, 4> scaffold_args_str = {"simrv", "scaffold", "cpu", "rv64gc"};
        std::array<char*, 4> scaf_args = {scaffold_args_str[0].data(), scaffold_args_str[1].data(),
                                          scaffold_args_str[2].data(), scaffold_args_str[3].data()};
        expect(!simrv::util::parse_command_line(scaf_args).has_value(),
               "scaffolding subcommand has moved out of simrv");
    }

    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

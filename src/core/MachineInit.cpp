#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "MachineRuntime.hpp"
#include "simrv/core/Boot.hpp"
#include "simrv/core/Cpu.hpp"
#include "simrv/core/CpuConfigParser.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/PlatformBuilder.hpp"
#include "simrv/core/PlatformMap.h"
#include "simrv/core/SoCDeviceRegistry.hpp"
#include "simrv/debug/GdbStub.hpp"
#include "simrv/debug/SpikeLockstep.hpp"
#include "simrv/debug/SymbolTable.hpp"
#include "simrv/device/AIA.hpp"
#include "simrv/device/Aclint.hpp"
#include "simrv/device/DmaController.hpp"
#include "simrv/device/ExternalDevicePlugin.hpp"
#include "simrv/device/PlatformDeviceRegistry.hpp"
#include "simrv/device/Power.hpp"
#include "simrv/device/ResetControlMmio.hpp"
#include "simrv/device/Rtc.hpp"
#include "simrv/device/SimpleFramebufferMmio.hpp"
#include "simrv/device/Uart.hpp"
#include "simrv/device/pci/PcieRootComplex.hpp"
#include "simrv/memory/CoherenceHub.hpp"
#include "simrv/memory/MmioRouter.hpp"
#include "simrv/util/ElfTypes.hpp"
#include "simrv/util/FdtGenerator.hpp"
#include "simrv/util/FdtPatcher.hpp"
#include "simrv/xlen/RegisterTypes.hpp"

namespace simrv::core {

namespace {

using util::elf::Elf32_Ehdr;
using util::elf::Elf32_Phdr;
using util::elf::Elf32_Shdr;
using util::elf::Elf64_Ehdr;
using util::elf::Elf64_Phdr;
using util::elf::Elf64_Shdr;
using util::elf::kClass32;
using util::elf::kClass64;
using util::elf::kLoadSegment;

auto read_le32(std::span<const uint8_t> bytes, size_t offset) -> uint32_t {
    return uint32_t{bytes[offset]} | (uint32_t{bytes[offset + 1]} << 8U) |
           (uint32_t{bytes[offset + 2]} << 16U) | (uint32_t{bytes[offset + 3]} << 24U);
}

auto read_uleb128(std::span<const uint8_t> bytes, size_t& offset) -> std::optional<uint32_t> {
    uint32_t value = 0;
    unsigned shift = 0;
    while (offset < bytes.size() && shift < 32) {
        const uint8_t byte = bytes[offset++];
        value |= uint32_t{byte & 0x7fU} << shift;
        if ((byte & 0x80U) == 0) return value;
        shift += 7;
    }
    return std::nullopt;
}

auto isa_letter_bit(char letter) -> std::optional<unsigned> {
    switch (letter) {
        case 'a':
            return 0;
        case 'b':
            return 1;
        case 'c':
            return 2;
        case 'd':
            return 3;
        case 'f':
            return 5;
        case 'h':
            return 7;
        case 'i':
            return 8;
        case 'm':
            return 12;
        case 's':
            return 18;
        case 'u':
            return 20;
        case 'v':
            return 21;
        default:
            return std::nullopt;
    }
}

auto validate_elf_isa(const std::string& path, uint64_t selected_misa)
    -> std::expected<void, std::string> {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto file_size = static_cast<size_t>(input.tellg());
    if (file_size < sizeof(Elf64_Ehdr)) return {};
    input.seekg(0);
    std::array<uint8_t, sizeof(Elf64_Ehdr)> header{};
    if (!input.read(reinterpret_cast<char*>(header.data()), header.size()) || header[0] != 0x7f ||
        header[1] != 'E' || header[2] != 'L' || header[3] != 'F' || header[5] != 1) {
        return {};
    }
    const bool elf64 = header[4] == kClass64;
    if (!elf64 && header[4] != kClass32) return {};
    const size_t shoff_offset = elf64 ? 40 : 32;
    const uint64_t shoff = elf64 ? read_le32(header, shoff_offset) |
                                       (uint64_t{read_le32(header, shoff_offset + 4)} << 32U)
                                 : read_le32(header, shoff_offset);
    const size_t shentsize_offset = elf64 ? 58 : 46;
    const size_t shnum_offset = elf64 ? 60 : 48;
    const uint16_t shentsize = static_cast<uint16_t>(header[shentsize_offset]) |
                               (static_cast<uint16_t>(header[shentsize_offset + 1]) << 8U);
    const uint16_t shnum = static_cast<uint16_t>(header[shnum_offset]) |
                           (static_cast<uint16_t>(header[shnum_offset + 1]) << 8U);
    const size_t expected_shentsize = elf64 ? sizeof(Elf64_Shdr) : sizeof(Elf32_Shdr);
    if (shnum == 0 || shentsize != expected_shentsize || shoff > file_size ||
        static_cast<uint64_t>(shnum) * shentsize > file_size - shoff)
        return {};

    for (uint16_t i = 0; i < shnum; ++i) {
        input.seekg(static_cast<std::streamoff>(shoff + uint64_t{i} * shentsize));
        std::array<uint8_t, sizeof(Elf64_Shdr)> section{};
        if (!input.read(reinterpret_cast<char*>(section.data()), expected_shentsize)) return {};
        const uint32_t type = read_le32(section, 4);
        if (type != 0x70000003U) continue;  // SHT_RISCV_ATTRIBUTES
        const uint64_t offset =
            elf64 ? read_le32(section, 24) | (uint64_t{read_le32(section, 28)} << 32U)
                  : read_le32(section, 16);
        const uint64_t size =
            elf64 ? read_le32(section, 32) | (uint64_t{read_le32(section, 36)} << 32U)
                  : read_le32(section, 20);
        if (offset > file_size || size > file_size - offset || size > 16 * 1024 * 1024) return {};
        std::vector<uint8_t> attributes(static_cast<size_t>(size));
        input.seekg(static_cast<std::streamoff>(offset));
        if (!input.read(reinterpret_cast<char*>(attributes.data()),
                        static_cast<std::streamsize>(attributes.size())) ||
            attributes.empty() || attributes[0] != 'A')
            return {};

        size_t pos = 1;
        while (pos + 4 <= attributes.size()) {
            const auto subsection_size = read_le32(attributes, pos);
            if (subsection_size < 5 || subsection_size > attributes.size() - pos) break;
            const size_t subsection_end = pos + subsection_size;
            size_t vendor_end = pos + 4;
            while (vendor_end < subsection_end && attributes[vendor_end] != 0) ++vendor_end;
            if (vendor_end == subsection_end) break;
            const std::string_view vendor(
                reinterpret_cast<const char*>(attributes.data() + pos + 4), vendor_end - (pos + 4));
            size_t cursor = vendor_end + 1;
            if (vendor == "riscv") {
                while (cursor < subsection_end) {
                    const size_t subsubsection_start = cursor;
                    const auto tag = read_uleb128(attributes, cursor);
                    if (!tag || cursor + 4 > subsection_end) break;
                    const auto length = read_le32(attributes, cursor);
                    cursor += 4;
                    if (length < cursor - subsubsection_start ||
                        length > subsection_end - subsubsection_start)
                        break;
                    const size_t attr_end = subsubsection_start + length;
                    if (*tag == 1) {  // file attributes subsection
                        while (cursor < attr_end) {
                            const auto attr_tag = read_uleb128(attributes, cursor);
                            if (!attr_tag) break;
                            if (*attr_tag == 5) {  // Tag_RISCV_arch (NUL-terminated string)
                                size_t end = cursor;
                                while (end < attr_end && attributes[end] != 0) ++end;
                                if (end == attr_end) break;
                                const std::string_view arch(
                                    reinterpret_cast<const char*>(attributes.data() + cursor),
                                    end - cursor);
                                const bool needs_rv64 = arch.starts_with("rv64");
                                if (needs_rv64 && ((selected_misa >> 62U) & 3U) != 2U) {
                                    return std::unexpected(std::format(
                                        "ELF image '{}' requires RV64 but the selected ISA is RV32",
                                        path));
                                }
                                auto check_letter =
                                    [&](char letter) -> std::expected<void, std::string> {
                                    if (const auto bit = isa_letter_bit(letter);
                                        bit && (selected_misa & (uint64_t{1} << *bit)) == 0) {
                                        return std::unexpected(std::format(
                                            "ELF image '{}' was compiled for ISA '{}' and requires "
                                            "extension '{}', which is disabled in the selected "
                                            "ISA configuration",
                                            path, arch, letter));
                                    }
                                    return {};
                                };
                                size_t token_start = 0;
                                bool first_token = true;
                                while (token_start < arch.size()) {
                                    const size_t token_end = arch.find('_', token_start);
                                    const auto token =
                                        arch.substr(token_start, token_end == std::string_view::npos
                                                                     ? arch.size() - token_start
                                                                     : token_end - token_start);
                                    if (first_token) {
                                        size_t pos =
                                            token.starts_with("rv32") || token.starts_with("rv64")
                                                ? 4
                                                : 0;
                                        while (pos < token.size() && token[pos] >= 'a' &&
                                               token[pos] <= 'z') {
                                            if (token[pos] == 'g') {
                                                for (const char implied : std::string_view("imafd"))
                                                    if (auto result = check_letter(implied);
                                                        !result)
                                                        return result;
                                            } else if (auto result = check_letter(token[pos]);
                                                       !result) {
                                                return result;
                                            }
                                            ++pos;
                                        }
                                        first_token = false;
                                    } else if (token.size() > 1 && token[0] >= 'a' &&
                                               token[0] <= 'z' && token[0] != 'z' &&
                                               token[0] != 's' && token[0] != 'x') {
                                        if (auto result = check_letter(token[0]); !result)
                                            return result;
                                    }
                                    if (token_end == std::string_view::npos) break;
                                    token_start = token_end + 1;
                                }
                                return {};
                            }
                            if (*attr_tag == 4 || *attr_tag == 6 || *attr_tag == 10 ||
                                *attr_tag == 12) {
                                if (!read_uleb128(
                                        std::span<const uint8_t>(attributes).first(attr_end),
                                        cursor))
                                    break;
                            } else {
                                break;
                            }
                        }
                    }
                    cursor = attr_end;
                }
            }
            pos = subsection_end;
        }
        break;
    }
    return {};
}

void apply_cpu_model_dram_defaults(MachineConfig& config,
                                   const simrv::pipeline::CpuModelConfig& model) {
    if (model.mmio_console_redirect) {
        config.memory.dram_base = simrv::xlen::PhysAddr{0};
    }
}

void apply_cpu_model_runtime_config(Machine& machine, MachineConfig& config,
                                    const simrv::pipeline::CpuModelConfig& model) {
    machine.primary_hart().apply_cpu_model_config(model);
    if (config.mmio_console_redirect) {
        machine.primary_hart().cpu_model_config.mmio_console_redirect = true;
    }
    const auto& timing = model.interconnect;
    machine.memory().system_bus().configure_timing(
        timing.request_latency, timing.response_latency, timing.data_request_latency,
        timing.data_response_latency, timing.startup_data_response_latency);
    apply_cpu_model_dram_defaults(config, model);
}

void resolve_start_pc_and_dram_base(simrv::core::Machine& machine,
                                    const simrv::debug::SymbolTable& symbols) {
    simrv::xlen::VirtAddr start_pc = machine.execution_config().start_pc;
    if (start_pc == simrv::boot::kStartPc || start_pc == 0) {
        simrv::xlen::VirtAddr entry = symbols.entry_point().value_or(
            symbols.lookup_name("_start").value_or(simrv::xlen::VirtAddr{simrv::boot::kStartPc}));
        const simrv::xlen::Address dram_base = machine.ram_view().base().raw();
        if (dram_base != 0 && entry < dram_base) {
            entry = simrv::xlen::VirtAddr{entry.raw() + dram_base};
        }
        start_pc = entry;
    }
    machine.set_resolved_boot_state(start_pc,
                                    symbols.lookup_name("tohost")
                                        .or_else([&] { return symbols.lookup_name("_tohost"); })
                                        .transform([](auto addr) { return addr.raw(); }));
    machine.primary_hart().state().pc = machine.resolved_start_pc();
    if (machine.primary_hart().state().regs.xlen == 32) {
        machine.primary_hart().state().canonicalize_pc();
    }
}

void load_image_into_ram(std::string& file_path, simrv::memory::RamView ram_view,
                         const char* image_name, bool tuimode,
                         simrv::core::Machine* machine = nullptr) {
    if (machine != nullptr) {
        machine->clear_loaded_segments();
    }
    simrv::xlen::Byte* const ram = ram_view.data();
    const auto capacity = static_cast<std::size_t>(ram_view.size());
    if (ram == nullptr || capacity == 0) {
        simrv::log::error("invalid destination for {} image load", image_name);
        std::exit(EXIT_FAILURE);
    }

    if (file_path.empty()) {
        if (tuimode) {
            return;
        }
        simrv::log::error("No {} image specified", image_name);
        std::exit(EXIT_FAILURE);
    }

    std::ifstream in(file_path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        if (tuimode) {
            simrv::log::warn("{} image file '{}' not found. Launching TUI in idle state.",
                             image_name, file_path);
            file_path.clear();
            return;
        }
        simrv::log::error("image_file {} cannot be found", file_path);
        std::exit(EXIT_FAILURE);
    }

    const auto end_pos = in.tellg();
    if (end_pos < 0) {
        simrv::log::error("image_file {} size query failed", file_path);
        std::exit(EXIT_FAILURE);
    }
    const auto file_size = static_cast<std::size_t>(end_pos);
    in.seekg(0, std::ios::beg);

    std::array<char, 16> ident{};
    const bool is_elf = (file_size >= 16 && in.read(ident.data(), 16) && ident[0] == 0x7f &&
                         ident[1] == 'E' && ident[2] == 'L' && ident[3] == 'F');

    if (is_elf) {
        bool loaded_segment = false;
        const char class_byte = ident[4];
        in.seekg(0, std::ios::beg);
        auto load_segment = [&](const auto& phdr) {
            if (phdr.p_type != kLoadSegment || phdr.p_memsz == 0 ||
                !std::in_range<std::streamoff>(phdr.p_offset)) {
                return;
            }
            const auto raw_paddr = phdr.p_paddr != 0 ? phdr.p_paddr : phdr.p_vaddr;
            if (!std::in_range<simrv::xlen::Address>(raw_paddr)) return;
            const auto paddr = static_cast<simrv::xlen::Address>(raw_paddr);
            const simrv::xlen::Address dram_base = ram_view.base().raw();
            simrv::xlen::Address dest_offset = 0;
            if (paddr >= dram_base && (paddr - dram_base) < capacity) {
                dest_offset = paddr - dram_base;
            } else if (paddr < capacity) {
                dest_offset = paddr;
            } else {
                return;
            }
            const size_t copy_bytes = std::min<size_t>(phdr.p_filesz, capacity - dest_offset);
            bool segment_read = copy_bytes == 0;
            if (copy_bytes != 0) {
                in.seekg(static_cast<std::streamoff>(phdr.p_offset), std::ios::beg);
                segment_read = static_cast<bool>(in.read(
                    reinterpret_cast<char*>(ram + dest_offset),
                    static_cast<std::streamsize>(
                        copy_bytes)));  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            }
            if (segment_read) {
                loaded_segment = true;
                if (machine != nullptr) {
                    const bool is_exec = (phdr.p_flags & 0x1) != 0;
                    const simrv::xlen::Address seg_memsz =
                        std::in_range<simrv::xlen::Address>(phdr.p_memsz)
                            ? static_cast<simrv::xlen::Address>(phdr.p_memsz)
                            : static_cast<simrv::xlen::Address>(capacity - dest_offset);
                    machine->record_loaded_segment(simrv::xlen::PhysAddr{dram_base + dest_offset},
                                                   seg_memsz, is_exec);
                }
                if (phdr.p_memsz > phdr.p_filesz && phdr.p_filesz < capacity - dest_offset) {
                    const size_t filesz = static_cast<size_t>(phdr.p_filesz);
                    const size_t rem = capacity - dest_offset - filesz;
                    const size_t bss_bytes =
                        static_cast<size_t>(std::min<uint64_t>(phdr.p_memsz - phdr.p_filesz, rem));
                    std::memset(ram + dest_offset + filesz, 0, bss_bytes);
                }
            }
        };

        auto read_phdrs = [&](auto& ehdr, auto& phdrs) -> bool {
            if (!in.read(reinterpret_cast<char*>(&ehdr),
                         sizeof(ehdr))) {  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                return false;
            }
            constexpr uint16_t kMaxElfProgramHeaders = 1024;
            if (ehdr.e_phnum == 0 || ehdr.e_phnum > kMaxElfProgramHeaders ||
                !std::in_range<std::streamoff>(ehdr.e_phoff)) {
                return false;
            }
            phdrs.resize(ehdr.e_phnum);
            in.seekg(static_cast<std::streamoff>(ehdr.e_phoff), std::ios::beg);
            using Phdr = typename std::decay_t<decltype(phdrs)>::value_type;
            return static_cast<bool>(
                in.read(reinterpret_cast<char*>(phdrs.data()),
                        static_cast<std::streamsize>(
                            static_cast<size_t>(ehdr.e_phnum) *
                            sizeof(Phdr))));  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        };

        if (class_byte == kClass32) {
            Elf32_Ehdr ehdr{};
            std::vector<Elf32_Phdr> phdrs;
            if (read_phdrs(ehdr, phdrs)) {
                for (const auto& phdr : phdrs) {
                    load_segment(phdr);
                }
            }
        } else if (class_byte == kClass64) {
            Elf64_Ehdr ehdr{};
            std::vector<Elf64_Phdr> phdrs;
            if (read_phdrs(ehdr, phdrs)) {
                for (const auto& phdr : phdrs) {
                    load_segment(phdr);
                }
            }
        }

        if (!loaded_segment) {
            in.seekg(0, std::ios::beg);
            if (!in.read(reinterpret_cast<char*>(ram),
                         static_cast<std::streamsize>(std::min(
                             file_size,
                             capacity)))) {  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                simrv::log::error("{} image file {} read failed", image_name, file_path);
                std::exit(EXIT_FAILURE);
            }
            if (machine != nullptr) {
                machine->record_loaded_segment(simrv::xlen::PhysAddr{ram_view.base()},
                                               std::min(file_size, capacity), true);
            }
        }
    } else {
        const size_t load_size = std::min(file_size, capacity);
        if (file_size > capacity) {
            if (file_path.ends_with(".img") || file_path.ends_with(".raw") ||
                file_path.ends_with(".bin") || file_path.ends_with(".ext4")) {
                simrv::log::info(
                    "{} image {} ({} bytes) exceeds DRAM capacity ({} bytes); loading initial "
                    "{} bytes into RAM",
                    image_name, file_path, file_size, capacity, load_size);
            } else {
                simrv::log::error("{} image {} is too large ({} bytes > {} bytes capacity)",
                                  image_name, file_path, file_size, capacity);
                std::exit(EXIT_FAILURE);
            }
        }
        in.seekg(0, std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(ram),
                     static_cast<std::streamsize>(
                         load_size))) {  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            simrv::log::error("Failed to read {} image {}", image_name, file_path);
            std::exit(EXIT_FAILURE);
        }
        if (machine != nullptr) {
            machine->record_loaded_segment(simrv::xlen::PhysAddr{ram_view.base()}, load_size, true);
        }
    }
}

}  // namespace

auto Machine::platform_status() const -> PlatformStatusSnapshot {
    PlatformStatusSnapshot snapshot{.profile = platform_profile(),
                                    .has_pcie = runtime_->pcie != nullptr,
                                    .has_mmio = runtime_->mmio_disk != nullptr};
    if (runtime_->pci_disk) {
        snapshot.disk_loaded = runtime_->pci_disk->is_disk_loaded();
        snapshot.disk_status = runtime_->pci_disk->device_status();
        snapshot.disk_isr = runtime_->pci_disk->isr_status();
        snapshot.disk_capacity_sectors = runtime_->pci_disk->capacity_sectors();
    } else if (runtime_->mmio_disk) {
        snapshot.disk_loaded = runtime_->mmio_disk->is_disk_loaded();
        snapshot.disk_status = runtime_->mmio_disk->device_status();
        snapshot.disk_isr = runtime_->mmio_disk->isr_status();
        snapshot.disk_capacity_sectors = runtime_->mmio_disk->capacity_sectors();
    }
    if (runtime_->pci_net) {
        snapshot.network_status = runtime_->pci_net->device_status();
        snapshot.network_tx_packets = runtime_->pci_net->backend().tx_packet_count();
    } else if (runtime_->mmio_net) {
        snapshot.network_status = runtime_->mmio_net->device_status();
        snapshot.network_tx_packets = runtime_->mmio_net->backend().tx_packet_count();
    }
    if (runtime_->pci_console)
        snapshot.console_status = runtime_->pci_console->device_status();
    else if (runtime_->mmio_console)
        snapshot.console_status = runtime_->mmio_console->device_status();
    snapshot.rng_status = runtime_->pci_rng
                              ? runtime_->pci_rng->device_status()
                              : (runtime_->mmio_rng ? runtime_->mmio_rng->device_status() : 0);
    snapshot.gpu_status = runtime_->pci_gpu
                              ? runtime_->pci_gpu->device_status()
                              : (runtime_->mmio_gpu ? runtime_->mmio_gpu->device_status() : 0);
    if (runtime_->pci_sound) {
        snapshot.sound_status = runtime_->pci_sound->device_status();
        snapshot.sound_active = runtime_->pci_sound->backend().is_active();
        snapshot.sound_sample_rate = runtime_->pci_sound->backend().sample_rate();
        snapshot.sound_channels = runtime_->pci_sound->backend().channels();
    } else if (runtime_->mmio_sound) {
        snapshot.sound_status = runtime_->mmio_sound->device_status();
        snapshot.sound_active = runtime_->mmio_sound->backend().is_active();
        snapshot.sound_sample_rate = runtime_->mmio_sound->backend().sample_rate();
        snapshot.sound_channels = runtime_->mmio_sound->backend().channels();
    }
    if (runtime_->dma_controller) {
        snapshot.dma_busy = runtime_->dma_controller->is_busy();
    }
    return snapshot;
}

auto Machine::initialize() -> std::expected<void, std::string> {
    if (config.soc.bus_protocol != simrv::memory::BusProtocol::TileLinkC) {
        memory().configure_bus(config.soc.bus_protocol);
    }
    if (const auto valid = config.validate(); !valid) {
        simrv::log::error("Invalid machine configuration: {}", valid.error());
        return std::unexpected(valid.error());
    }
    auto smp_topology = config.soc.smp;
    if (smp_topology.clusters.empty()) smp_topology.hart_count = config.execution.num_harts;
    if (auto topology_result =
            memory().system_bus().coherence_hub().configure_topology(smp_topology);
        !topology_result) {
        return std::unexpected(topology_result.error());
    }
    if (config.cpu_model_preset.has_value()) {
        auto model = simrv::pipeline::make_cpu_model_preset(*config.cpu_model_preset);
        const auto profile_name = simrv::pipeline::cpu_model_preset_name(*config.cpu_model_preset);
        if (const auto resolved = simrv::core::resolve_cpu_model_path(profile_name)) {
            (void)simrv::core::load_cpu_config(*resolved, model);
        }
        if (config.branch_predictor_type.has_value()) {
            model.pipeline.branch_predictor.type = *config.branch_predictor_type;
        }
        if (config.bht_entries != 0) {
            model.pipeline.branch_predictor.bht_entries = config.bht_entries;
        }
        if (config.btb_entries != 0) {
            model.pipeline.branch_predictor.btb_entries = config.btb_entries;
        }
        if (config.ras_entries != 0) {
            model.pipeline.branch_predictor.ras_entries = config.ras_entries;
        }
        apply_cpu_model_runtime_config(*this, config, model);
    }
    if (!config.files.config_path.empty()) {
        auto model = primary_hart().cpu_model_config;
        if (!simrv::core::load_cpu_config(config.files.config_path, model)) {
            const std::string err =
                "Failed to load configuration file: " + config.files.config_path;
            simrv::log::error("{}", err);
            return std::unexpected(err);
        }
        apply_cpu_model_runtime_config(*this, config, model);
    }
    if (config.cpu_model_config_override) {
        apply_cpu_model_runtime_config(*this, config, *config.cpu_model_config_override);
    }
    const auto& axi_cfg = primary_hart().cpu_model_config.axi;
    if (config.soc.bus_protocol == simrv::memory::BusProtocol::Axi4 && axi_cfg.enabled) {
        auto spec = simrv::memory::kDefaultAxi4Spec;
        if (axi_cfg.data_width_bytes == 4 || axi_cfg.data_width_bytes == 8 ||
            axi_cfg.data_width_bytes == 16) {
            spec.beat_bytes = axi_cfg.data_width_bytes;
        }
        if (axi_cfg.id_width_bits <= 32) {
            spec.id_width_bits = static_cast<uint8_t>(axi_cfg.id_width_bits);
        }
        const uint32_t max_out =
            std::max(axi_cfg.max_outstanding_reads, axi_cfg.max_outstanding_writes);
        if (max_out > 0) {
            spec.max_outstanding = max_out;
        }
        if (axi_cfg.burst_length_max > 0 && axi_cfg.burst_length_max <= 256) {
            spec.max_burst_beats = static_cast<uint16_t>(axi_cfg.burst_length_max);
        }
        memory().configure_bus(spec);
        memory().system_bus().set_axi_trace_enabled(axi_cfg.trace_axi);
    }
    const std::filesystem::path config_dir =
        config.files.config_path.empty()
            ? std::filesystem::path{}
            : std::filesystem::path(config.files.config_path).parent_path();
    std::string cfu_plugin_path = config.files.cfu_plugin_path;
    const bool explicit_cfu_cli = !cfu_plugin_path.empty();
    if (cfu_plugin_path.empty()) cfu_plugin_path = primary_hart().cpu_model_config.cfu.plugin;
    if (!cfu_plugin_path.empty()) {
        if (!primary_hart().cfu_unit.load_plugin(cfu_plugin_path, config_dir)) {
            if (explicit_cfu_cli) {
                const std::string err = "Failed to load CFU plugin: " + cfu_plugin_path;
                simrv::log::error("{}", err);
                return std::unexpected(err);
            }
            simrv::log::warn("Optional CFU plugin '{}' not found; falling back to built-in model",
                             cfu_plugin_path);
        }
    }

    for (const auto& dev_plugin : config.files.device_plugins) {
        if (!simrv::device::load_external_device_plugin(dev_plugin, device_registry(),
                                                        config_dir)) {
            const std::string err = "Failed to load external device plugin: " + dev_plugin;
            simrv::log::error("{}", err);
            return std::unexpected(err);
        }
    }
    for (const auto& dev_plugin : config.soc.plugins) {
        if (!simrv::device::load_external_device_plugin(dev_plugin, device_registry(),
                                                        config_dir)) {
            const std::string err = "Failed to load SoC external device plugin: " + dev_plugin;
            simrv::log::error("{}", err);
            return std::unexpected(err);
        }
    }

    memory().system_bus().router().clear();
    runtime_->framebuffer = nullptr;
    runtime_->input_devices.clear();
    runtime_->ticked_extension_mmios.clear();
    runtime_->extension_mmios.clear();
    runtime_->dummy_mmios.clear();
    runtime_->ring_buffer_ethernet.reset();

    const auto device_descriptor = [this](SoCDeviceKind kind) {
        return SoCDeviceRegistry::descriptor(config.soc, kind).value_or(soc_device_default(kind));
    };
    const auto rtc_config = device_descriptor(SoCDeviceKind::Rtc);
    const auto uart_config = device_descriptor(SoCDeviceKind::Uart);
    const auto power_config = device_descriptor(SoCDeviceKind::Power);
    const auto dma_config = device_descriptor(SoCDeviceKind::DmaController);
    runtime_->rtc =
        std::make_unique<simrv::Rtc>(*this, rtc_config.base, rtc_config.size, rtc_config.irq);
    if (uart_config.enabled && device_registry().has_serial_compatible(uart_config.compatible)) {
        runtime_->uart = device_registry().create_serial(*this, uart_config);
        if (!runtime_->uart) {
            return std::unexpected("Failed to create configured serial device: " +
                                   uart_config.compatible);
        }
    } else {
        if (uart_config.enabled && !uart_config.compatible.empty() &&
            uart_config.compatible != "ns16550a" && uart_config.compatible != "ns16550") {
            return std::unexpected("No serial plugin registered for compatible: " +
                                   uart_config.compatible);
        }
        runtime_->uart = std::make_unique<simrv::device::Uart>(
            *this, uart_config.base, uart_config.size, uart_config.irq, uart_config.clock_hz,
            config.execution.cpu_clock_hz);
    }
    runtime_->power =
        std::make_unique<simrv::device::PowerMmio>(*this, power_config.base, power_config.size);
    runtime_->dma_controller = std::make_unique<simrv::device::DmaController>(
        this, dma_config.base, dma_config.size, dma_config.irq);
    // Standalone MMIO devices have no additional execution-engine ownership. A matching
    // compatible selects the registered implementation; a failed factory must not silently
    // fall back to a different device.
    const auto replace_standalone_mmio = [&](const auto& device, auto& builtin) {
        if (!device.enabled) return true;
        if (!device_registry().has_mmio_compatible(device.compatible)) {
            return device.compatible.empty() ||
                   (device.kind == SoCDeviceKind::Rtc &&
                    device.compatible == "google,goldfish-rtc") ||
                   (device.kind == SoCDeviceKind::Power &&
                    (device.compatible == "sifive,test1" || device.compatible == "sifive,test0"));
        }
        auto replacement = device_registry().create_mmio(*this, device);
        if (!replacement) return false;
        builtin.reset();
        runtime_->extension_mmios.push_back(std::move(replacement));
        return true;
    };
    if (!replace_standalone_mmio(rtc_config, runtime_->rtc) ||
        !replace_standalone_mmio(power_config, runtime_->power)) {
        return std::unexpected("Failed to create configured standalone MMIO replacement");
    }
    if (!runtime_->axi_bridge) {
        runtime_->axi_bridge =
            std::make_unique<simrv::memory::Axi4Bridge>(this, primary_hart().cpu_model_config.axi);
    } else {
        runtime_->axi_bridge->set_config(primary_hart().cpu_model_config.axi);
    }
    if (tui_enabled() || debugger_enabled()) {
        execution_state_.store(ExecutionState::Paused, std::memory_order_release);
    }
    const auto ram = ram_view();
    const auto effective_dram_size = static_cast<size_t>(ram.size());
    config.memory.dram_size = static_cast<simrv::xlen::Address>(effective_dram_size);
    if (!allocate_ram(effective_dram_size)) {
        const std::string err =
            "Failed to allocate main memory (" + std::to_string(effective_dram_size) + " bytes)";
        simrv::log::error("{}", err);
        return std::unexpected(err);
    }

    memory().initialize_mmu();

    const auto mtimer_config = device_descriptor(SoCDeviceKind::AclintMtimer);
    const auto mswi_config = device_descriptor(SoCDeviceKind::AclintMswi);
    runtime_->aclint_mtimer =
        std::make_unique<simrv::device::AclintMtimer>(this, mtimer_config.base, mtimer_config.size);
    runtime_->aclint_mswi =
        std::make_unique<simrv::device::AclintMswi>(this, mswi_config.base, mswi_config.size);
    const auto plic_config = device_descriptor(SoCDeviceKind::Plic);
    const auto clint_config = device_descriptor(SoCDeviceKind::Clint);
    for (size_t hart = 0; hart < num_harts(); ++hart) {
        auto& cpu = this->hart(hart);
        cpu.plic_mmio.configure_address_map(plic_config.base, plic_config.size);
        cpu.clint_mmio.configure_address_map(clint_config.base, clint_config.size);
    }
    const auto imsic_config = device_descriptor(SoCDeviceKind::Imsic);
    const auto default_imsic_config = soc_device_default(SoCDeviceKind::Imsic);
    const auto* imsic_s_region = imsic_config.find_region("supervisor");
    if (imsic_s_region == nullptr) imsic_s_region = default_imsic_config.find_region("supervisor");
    runtime_->imsic_m = std::make_unique<simrv::device::Imsic>(
        this, simrv::device::Imsic::Privilege::Machine, imsic_config.base, imsic_config.size);
    runtime_->imsic_s =
        std::make_unique<simrv::device::Imsic>(this, simrv::device::Imsic::Privilege::Supervisor,
                                               imsic_s_region->base, imsic_s_region->size);
    const auto aplic_config = device_descriptor(SoCDeviceKind::Aplic);
    const auto default_aplic_config = soc_device_default(SoCDeviceKind::Aplic);
    const auto* aplic_s_region = aplic_config.find_region("supervisor");
    if (aplic_s_region == nullptr) aplic_s_region = default_aplic_config.find_region("supervisor");
    runtime_->aplic_m = std::make_unique<simrv::device::Aplic>(
        this, simrv::device::Aplic::Privilege::Machine, aplic_config.base, aplic_config.size,
        runtime_->imsic_m.get());
    runtime_->aplic_s = std::make_unique<simrv::device::Aplic>(
        this, simrv::device::Aplic::Privilege::Supervisor, aplic_s_region->base,
        aplic_s_region->size, runtime_->imsic_s.get());
    runtime_->aplic_m->set_child(runtime_->aplic_s.get());
    runtime_->aplic_m->set_act_test_hooks(config.execution.act_test_hooks);
    PlatformBuilder::compose(*this);
    for (const auto& device : simrv::core::SoCDeviceRegistry::resolve(config.soc)) {
        if (device.enabled && device.kind == SoCDeviceKind::DummyMmio) {
            runtime_->dummy_mmios.push_back(std::make_unique<simrv::device::DummyMmio>(
                device.name, device.base, device.size, device.read_value));
        } else if (device.enabled && (device.kind == SoCDeviceKind::CustomMmio ||
                                      device.kind == SoCDeviceKind::ResetControl)) {
            auto extension = device_registry().create_mmio(*this, device);
            if (extension) {
                runtime_->extension_mmios.push_back(std::move(extension));
            } else if (device.kind == SoCDeviceKind::CustomMmio) {
                runtime_->dummy_mmios.push_back(std::make_unique<simrv::device::DummyMmio>(
                    device.name, device.base, device.size, device.read_value));
            }
        }
    }

    const auto device_enabled = [&](simrv::core::SoCDeviceKind kind) {
        return simrv::core::SoCDeviceRegistry::enabled(config.soc, kind);
    };
    const auto add_base_node = [&](simrv::core::SoCDeviceKind kind,
                                   simrv::memory::TileLinkNode* node) -> bool {
        if (device_enabled(kind) && node != nullptr) {
            return memory().system_bus().add_node(node);
        }
        return true;
    };
    if (!add_base_node(SoCDeviceKind::AclintMtimer, runtime_->aclint_mtimer.get()) ||
        !add_base_node(SoCDeviceKind::AclintMswi, runtime_->aclint_mswi.get()) ||
        !add_base_node(SoCDeviceKind::Imsic, runtime_->imsic_m.get()) ||
        !add_base_node(SoCDeviceKind::Imsic, runtime_->imsic_s.get()) ||
        !add_base_node(SoCDeviceKind::Aplic, runtime_->aplic_m.get()) ||
        !add_base_node(SoCDeviceKind::Aplic, runtime_->aplic_s.get()) ||
        !add_base_node(SoCDeviceKind::Rtc, runtime_->rtc.get()) ||
        !add_base_node(SoCDeviceKind::Uart, runtime_->uart.get()) ||
        !add_base_node(SoCDeviceKind::Power, runtime_->power.get()) ||
        !add_base_node(SoCDeviceKind::DmaController, runtime_->dma_controller.get())) {
        return std::unexpected("Failed to register core SoC devices on system bus");
    }
    if (runtime_->ring_buffer_ethernet) {
        if (!memory().system_bus().add_node(runtime_->ring_buffer_ethernet->csr_node()) ||
            !memory().system_bus().add_node(runtime_->ring_buffer_ethernet->rx_node()) ||
            !memory().system_bus().add_node(runtime_->ring_buffer_ethernet->tx_node())) {
            return std::unexpected("Failed to register ring buffer ethernet on system bus");
        }
    }
    for (const auto& device : runtime_->dummy_mmios) {
        if (!memory().system_bus().add_node(device.get())) {
            return std::unexpected("Failed to register dummy MMIO device on system bus");
        }
    }
    for (const auto& device : runtime_->extension_mmios) {
        if (!memory().system_bus().add_node(device.get())) {
            return std::unexpected("Failed to register custom MMIO device on system bus");
        }
        if (auto* framebuffer = dynamic_cast<simrv::device::FramebufferDevice*>(device.get())) {
            runtime_->framebuffer = framebuffer;
        }
        if (auto* input = dynamic_cast<simrv::device::InputDevice*>(device.get())) {
            runtime_->input_devices.push_back(input);
        }
        if (device->has_cycle_ticking()) {
            runtime_->ticked_extension_mmios.push_back(device.get());
        }
    }

    if (runtime_->pcie) {
        if (!memory().system_bus().add_node(&runtime_->pcie->ecam_node()) ||
            !memory().system_bus().add_node(&runtime_->pcie->mmio_node())) {
            return std::unexpected("Failed to register PCIe nodes on system bus");
        }
    }

    if (runtime_->pflash0 && !memory().system_bus().add_node(runtime_->pflash0.get())) {
        return std::unexpected("Failed to register PFlash0 on system bus");
    }
    if (runtime_->pflash1 && !memory().system_bus().add_node(runtime_->pflash1.get())) {
        return std::unexpected("Failed to register PFlash1 on system bus");
    }

    const std::array<std::shared_ptr<simrv::device::VirtioMmioDevice>, 8> mmio_devs = {
        runtime_->mmio_disk,  runtime_->mmio_console, runtime_->mmio_rng, runtime_->mmio_gpu,
        runtime_->mmio_input, runtime_->mmio_sound,   runtime_->mmio_net, runtime_->mmio_fs,
    };
    for (const auto& dev : mmio_devs) {
        if (dev && !memory().system_bus().add_node(dev.get())) {
            return std::unexpected("Failed to register VirtIO MMIO device on system bus");
        }
    }

    if (!add_base_node(SoCDeviceKind::Plic, &primary_hart().plic_mmio) ||
        !add_base_node(SoCDeviceKind::Clint, &primary_hart().clint_mmio)) {
        return std::unexpected("Failed to register interrupt controller on system bus");
    }
    const bool linux_boot = !config.execution.appmode;
    if (linux_boot && effective_dram_size < static_cast<size_t>(0x00100000U)) {
        simrv::log::error("DRAM must be at least 1 MiB for an OS device tree");
        return std::unexpected("DRAM must be at least 1 MiB for an OS device tree");
    }
    const simrv::xlen::Address dtb_offset =
        linux_boot ? static_cast<simrv::xlen::Address>(effective_dram_size -
                                                       static_cast<size_t>(0x00100000U))
                   : simrv::boot::kInitDataAddress;

    auto effective_isa_preset_bits = [&]() -> simrv::xlen::CsrValue {
        if (config.cpu_model_config_override) {
            const auto& cfg = *config.cpu_model_config_override;
            auto bits = cfg.isa.misa_bits;
            if (cfg.has_isa_extension("zba") && cfg.has_isa_extension("zbb") &&
                cfg.has_isa_extension("zbs")) {
                bits |= isa::misa_extension_bit(isa::IsaExtension::B);
            }
            return bits;
        }
        if (!config.files.config_path.empty()) {
            simrv::pipeline::CpuModelConfig cfg{};
            if (simrv::core::load_cpu_config(config.files.config_path, cfg)) {
                auto bits = cfg.isa.misa_bits;
                if (cfg.has_isa_extension("zba") && cfg.has_isa_extension("zbb") &&
                    cfg.has_isa_extension("zbs")) {
                    bits |= isa::misa_extension_bit(isa::IsaExtension::B);
                }
                return bits;
            }
        }
        if (config.cpu_model_preset.has_value()) {
            const auto profile_name =
                simrv::pipeline::cpu_model_preset_name(*config.cpu_model_preset);
            simrv::pipeline::CpuModelConfig cfg{};
            if (const auto resolved = simrv::core::resolve_cpu_model_path(profile_name)) {
                if (simrv::core::load_cpu_config(*resolved, cfg)) {
                    auto bits = cfg.isa.misa_bits;
                    if (cfg.has_isa_extension("zba") && cfg.has_isa_extension("zbb") &&
                        cfg.has_isa_extension("zbs")) {
                        bits |= isa::misa_extension_bit(isa::IsaExtension::B);
                    }
                    return bits;
                }
            }
            cfg = pipeline::make_cpu_model_preset(*config.cpu_model_preset);
            auto bits = cfg.isa.misa_bits;
            if (cfg.has_isa_extension("zba") && cfg.has_isa_extension("zbb") &&
                cfg.has_isa_extension("zbs")) {
                bits |= isa::misa_extension_bit(isa::IsaExtension::B);
            }
            return bits;
        }
        if (const auto profile_isa =
                isa::parse_isa_spec(isa::profile_default_isa_string(config.execution.profile))) {
            return profile_isa->misa_bits;
        }
        return config.isa.isa_preset;
    };

    const bool has_model_override = config.cpu_model_config_override ||
                                    config.cpu_model_preset.has_value() ||
                                    !config.files.config_path.empty();

    auto effective_extensions = [&]() -> isa::ExtensionSet {
        isa::ExtensionSet ext_set = config.isa.enabled_extensions;
        const auto add_model_exts = [&](const simrv::pipeline::CpuModelConfig& cfg) {
            ext_set.merge(cfg.isa.extension_set);
            for (const auto& ext : cfg.isa_extensions) {
                isa::add_extension_to_set(ext_set, ext);
            }
        };
        if (config.cpu_model_config_override) {
            add_model_exts(*config.cpu_model_config_override);
        } else if (!config.files.config_path.empty()) {
            simrv::pipeline::CpuModelConfig cfg{};
            if (simrv::core::load_cpu_config(config.files.config_path, cfg)) {
                add_model_exts(cfg);
            }
        } else if (config.cpu_model_preset.has_value()) {
            const auto profile_name =
                simrv::pipeline::cpu_model_preset_name(*config.cpu_model_preset);
            simrv::pipeline::CpuModelConfig cfg{};
            if (const auto resolved = simrv::core::resolve_cpu_model_path(profile_name)) {
                if (simrv::core::load_cpu_config(*resolved, cfg)) {
                    add_model_exts(cfg);
                }
            } else {
                add_model_exts(pipeline::make_cpu_model_preset(*config.cpu_model_preset));
            }
        }
        if (!config.isa.misa_override && !has_model_override) {
            if (const auto prof_spec = isa::parse_isa_spec(
                    isa::profile_default_isa_string(config.execution.profile))) {
                ext_set.merge(prof_spec->extension_set);
            }
        }
        return ext_set;
    };

    const unsigned int model_xlen = primary_hart().cpu_model_config.supported_xlen;
    const auto* selected_profile = isa::profile_info(config.execution.profile);
    const unsigned int target_xlen =
        config.isa.misa_override
            ? ((config.isa.misa_xlen != 0)
                   ? config.isa.misa_xlen
                   : ((model_xlen != 0) ? model_xlen : simrv::xlen::kXLenBits))
            : ((has_model_override && model_xlen != 0)
                   ? model_xlen
                   : ((selected_profile != nullptr)
                          ? selected_profile->xlen
                          : ((model_xlen != 0) ? model_xlen : simrv::xlen::kXLenBits)));
    simrv::xlen::CsrValue initial_misa = isa::misa_with_mxl(
        config.isa.misa_override ? config.isa.isa_preset : effective_isa_preset_bits(),
        target_xlen);
    initial_misa &= ~isa::misa_extension_bit(isa::IsaExtension::X);
    config.isa.enabled_extensions = effective_extensions();
    if constexpr (simrv::xlen::kIsXLen64) {
        bool is_32bit = (target_xlen == 32);
        if (config.isa.misa_override && config.isa.misa_xlen == 32) {
            is_32bit = true;
        } else if (!config.isa.misa_override || config.isa.misa_xlen == 0) {
            bool is_elf = false;
            auto check_elf = [&](const std::string& path) -> void {
                if (path.empty()) return;
                std::ifstream file(path, std::ios::binary);
                if (file.is_open()) {
                    std::array<char, 5> header{};
                    if (file.read(header.data(), 5)) {
                        if (header[0] == 0x7f && header[1] == 'E' && header[2] == 'L' &&
                            header[3] == 'F') {
                            is_elf = true;
                            if (header[4] == kClass32) {
                                is_32bit = true;
                            }
                        }
                    }
                }
            };
            check_elf(config.files.binary_path);
            check_elf(config.debug.spike_elf);
            if (!is_32bit && !is_elf && !config.files.binary_path.empty()) {
                std::string base_path = config.files.binary_path;
                size_t last_dot = base_path.find_last_of('.');
                size_t last_slash = base_path.find_last_of("/\\");
                if (last_dot != std::string::npos &&
                    (last_slash == std::string::npos || last_dot > last_slash)) {
                    base_path = base_path.substr(0, last_dot);
                }
                if (base_path != config.files.binary_path) {
                    static constexpr std::array kSuffixes = {".elf", ".ELF", ".out", ".OUT",
                                                             ".axf", ".AXF", ""};
                    for (const auto* suffix : kSuffixes) {
                        check_elf(base_path + suffix);
                    }
                }
            }
            if (!is_32bit) {
                if (config.files.binary_path.find("rv32") != std::string::npos ||
                    config.debug.spike_elf.find("rv32") != std::string::npos) {
                    is_32bit = true;
                }
            }
        }
        if (is_32bit) {
            initial_misa = isa::misa_with_mxl(initial_misa, 32);
        }
        const bool guest_xlen64 = ((static_cast<uint64_t>(initial_misa) >> 62U) & 0x3U) == 0x2U;
        if (!config.isa.misa_override && guest_xlen64 &&
            config.execution.profile == isa::ArchitectureProfile::Rva23S64 && !has_model_override) {
            initial_misa |= isa::misa_extension_bit(isa::IsaExtension::H);
        }
    }
    config.isa.isa_preset = initial_misa;
    primary_hart().state().pc = resolved_start_pc_;
    primary_hart().state().regs.write(static_cast<simrv::xlen::RegId>(10), 0);  // a0 = hartid
    primary_hart().state().regs.write(
        static_cast<simrv::xlen::RegId>(11),
        linux_boot ? static_cast<simrv::xlen::Register>(config.memory.dram_base + dtb_offset)
                   : 0);  // a1 = dtb
    primary_hart().state().misa = initial_misa;
    primary_hart().state().supervisor_mode_supported =
        isa::profile_info(config.execution.profile)->supervisor_profile;
    primary_hart().state().user_mode_supported = true;
    primary_hart().state().enabled_extensions = config.isa.enabled_extensions;
    primary_hart().state().refresh_misa_status();
    primary_hart().state().priv = kPrivMachine;
    primary_hart().state().regs.vlen = config.isa.vlen ? config.isa.vlen : 256;
    primary_hart().state().initialize_lower_xlen_fields();
    if (primary_hart().state().regs.xlen == 32) {
        primary_hart().state().canonicalize_pc();
    }
    primary_hart().dcache.flush();
    primary_hart().TLB_flush();

    if (config.files.uefi_enabled) {
        if (!config.files.uefi_code_path.empty() && runtime_->pflash0) {
            if (!runtime_->pflash0->load_image(config.files.uefi_code_path)) {
                return std::unexpected("failed to load UEFI code image from " +
                                       config.files.uefi_code_path);
            }
        }
        if (!config.files.uefi_vars_path.empty() && runtime_->pflash1) {
            if (!runtime_->pflash1->load_image(config.files.uefi_vars_path)) {
                return std::unexpected("failed to load UEFI variables image from " +
                                       config.files.uefi_vars_path);
            }
            runtime_->pflash1->set_backing_file(config.files.uefi_vars_path);
        }
        primary_hart().use_opensbi = true;
    }

    if (!config.files.binary_path.empty()) {
        if (auto compatible = validate_elf_isa(config.files.binary_path, initial_misa);
            !compatible) {
            return std::unexpected(compatible.error());
        }
        load_image_into_ram(config.files.binary_path, ram_view(), "memory", tui_enabled(), this);
        symbol_table().load_from_elf(
            config.debug.spike_elf.empty() ? config.files.binary_path : config.debug.spike_elf,
            true,
            (runtime_profile.interaction == InteractionMode::Tui ||
             !config.debug.architecture_trace_path.empty() || !config.debug.trace_function.empty())
                ? simrv::debug::SymbolLoadMode::FullDebug
                : simrv::debug::SymbolLoadMode::RuntimeEssentials);
    }

    resolve_start_pc_and_dram_base(*this, symbol_table());

    runtime_->secondary_harts.clear();
    if (config.execution.num_harts > 1) {
        runtime_->secondary_harts.reserve(config.execution.num_harts - 1);
        for (uint32_t i = 1; i < config.execution.num_harts; ++i) {
            auto sec_cpu = std::make_unique<simrv::core::CPU>();
            sec_cpu->machine_ = this;
            sec_cpu->apply_cpu_model_config(primary_hart().cpu_model_config);
            if (!cfu_plugin_path.empty() &&
                !sec_cpu->cfu_unit.load_plugin(cfu_plugin_path, config_dir) && explicit_cfu_cli) {
                const std::string err =
                    std::format("Failed to load CFU plugin '{}' on hart {}", cfu_plugin_path, i);
                simrv::log::error("{}", err);
                return std::unexpected(err);
            }
            sec_cpu->state().mhartid = i;
            sec_cpu->state().misa = initial_misa;
            sec_cpu->state().supervisor_mode_supported =
                isa::profile_info(config.execution.profile)->supervisor_profile;
            sec_cpu->state().user_mode_supported = true;
            sec_cpu->state().enabled_extensions = config.isa.enabled_extensions;
            sec_cpu->state().refresh_misa_status();
            sec_cpu->state().regs.vlen = config.isa.vlen ? config.isa.vlen : 256;
            sec_cpu->state().initialize_lower_xlen_fields();
            // When OpenSBI firmware is active, secondary harts must execute its M-mode wait
            // loop so its IPI can release them into the Linux entry point. When direct-SBI is
            // active, secondary harts must start Stopped so Sbi::handle_hsm(HartStart) can claim
            // and launch them.
            // Keep recognizing older FW_PAYLOAD bundles by their original filename.
            const bool is_fw_payload =
                (config.files.binary_path.find("fw_payload") != std::string::npos ||
                 config.files.binary_path.find("opensbi") != std::string::npos);
            const bool opensbi_active =
                primary_hart().use_opensbi || !config.files.dvtree_path.empty() || is_fw_payload;
            sec_cpu->use_opensbi = opensbi_active;
            const bool sec_started = appmode_enabled() || (linux_boot && opensbi_active);
            sec_cpu->hart_status.store(sec_started ? HartStatus::Started : HartStatus::Stopped,
                                       std::memory_order_relaxed);
            for (std::size_t r = 0; r < 32; ++r) {
                sec_cpu->state().regs.write(static_cast<simrv::xlen::RegId>(r), 0);
            }
            sec_cpu->state().pc = resolved_start_pc_;
            if (sec_cpu->state().regs.xlen == 32) {
                sec_cpu->state().canonicalize_pc();
            }
            sec_cpu->state().priv = kPrivMachine;
            sec_cpu->state().regs.write(static_cast<simrv::xlen::RegId>(10), i);
            sec_cpu->state().regs.write(static_cast<simrv::xlen::RegId>(11),
                                        linux_boot ? static_cast<simrv::xlen::Register>(
                                                         config.memory.dram_base + dtb_offset)
                                                   : 0);
            sec_cpu->soft_tlb_flush();
            sec_cpu->TLB_flush();
            runtime_->secondary_harts.push_back(std::move(sec_cpu));
        }
        runtime_->refresh_secondary_hart_ptrs();
    }

    if (config.bram_prewarm) {
        prewarm_bram_caches();
    }

    // If launched without a binary in TUI mode, skip image-dependent init --
    // the TUI will open the LoadBinary modal and call load_program_binary() later.
    if (config.files.binary_path.empty() && !config.files.uefi_enabled && tui_enabled()) {
        execution_state_.store(ExecutionState::Paused, std::memory_order_release);
        return {};
    }

    if (linux_boot) {
        std::vector<uint8_t> final_blob;
        simrv::util::FdtFramebufferInfo fb_info{};
        if (config.files.auto_fdt || config.files.dvtree_path.empty()) {
            if (config.files.dvtree_path.empty() && !config.files.auto_fdt) {
                return std::unexpected("Linux boot requires a device tree blob");
            }
            final_blob = simrv::util::generate_platform_fdt(config, device_registry_.get());
        } else {
            std::ifstream input(config.files.dvtree_path, std::ios::binary);
            if (!input)
                return std::unexpected("cannot open device tree: " + config.files.dvtree_path);
            std::vector<uint8_t> input_blob{std::istreambuf_iterator<char>(input),
                                            std::istreambuf_iterator<char>()};
            if (auto compatible = simrv::util::validate_fdt_isa(input_blob, initial_misa);
                !compatible) {
                return std::unexpected(std::format("device tree '{}' is incompatible: {}",
                                                   config.files.dvtree_path, compatible.error()));
            }
            std::vector<simrv::util::FdtCustomDevice> fdt_devices;
            auto patched = simrv::util::patch_fdt(
                input_blob, config.memory.dram_base, effective_dram_size,
                config.execution.num_harts, &fb_info, config.execution.timebase_hz,
                config.execution.cpu_clock_hz, &fdt_devices, config.files.bootargs);
            if (!patched) return std::unexpected(patched.error());
            final_blob = std::move(*patched);
            for (const auto& dev : fdt_devices) {
                const auto base = dev.base;
                if (memory().system_bus().router().is_range_mapped(base, dev.size)) {
                    continue;
                }
                SoCDeviceConfig custom_cfg{};
                custom_cfg.kind = SoCDeviceKind::CustomMmio;
                custom_cfg.name = dev.name;
                custom_cfg.compatible = dev.compatible;
                custom_cfg.base = base;
                custom_cfg.size = dev.size;
                custom_cfg.enabled = true;
                auto extension = device_registry().create_mmio(*this, custom_cfg);
                if (!extension && !dev.compatible.empty()) {
                    std::string default_args;
                    const bool is_storage_compat =
                        dev.compatible.contains("mmc") || dev.compatible.contains("sd") ||
                        dev.compatible.contains("blk") || dev.compatible.contains("block") ||
                        dev.compatible.contains("disk") || dev.compatible.contains("nvme") ||
                        dev.compatible.contains("flash");
                    if (is_storage_compat) {
                        if (!config.files.disk_path.empty()) {
                            default_args = config.files.disk_path;
                        } else if (config.files.binary_path.ends_with(".img") ||
                                   config.files.binary_path.ends_with(".raw") ||
                                   config.files.binary_path.ends_with(".ext4") ||
                                   config.files.binary_path.ends_with(".bin")) {
                            default_args = config.files.binary_path;
                        }
                    }
                    if (simrv::device::autodiscover_external_device_plugin(
                            dev.compatible, default_args, device_registry())) {
                        extension = device_registry().create_mmio(*this, custom_cfg);
                    }
                }
                if (extension) {
                    if (memory().system_bus().add_node(extension.get())) {
                        if (auto* framebuffer =
                                dynamic_cast<simrv::device::FramebufferDevice*>(extension.get())) {
                            runtime_->framebuffer = framebuffer;
                        }
                        if (auto* input =
                                dynamic_cast<simrv::device::InputDevice*>(extension.get())) {
                            runtime_->input_devices.push_back(input);
                        }
                        if (extension->has_cycle_ticking()) {
                            runtime_->ticked_extension_mmios.push_back(extension.get());
                        }
                        runtime_->extension_mmios.push_back(std::move(extension));
                    }
                } else {
                    auto dummy =
                        std::make_unique<simrv::device::DummyMmio>(dev.name, base, dev.size, 0);
                    if (memory().system_bus().add_node(dummy.get())) {
                        runtime_->dummy_mmios.push_back(std::move(dummy));
                    }
                }
            }
        }

        if (dtb_offset >= effective_dram_size)
            return std::unexpected("device-tree load offset is outside DRAM");

        if (fb_info.width > 0 && fb_info.height > 0) {
            framebuffer_geometry_.width = fb_info.width;
            framebuffer_geometry_.height = fb_info.height;
            framebuffer_geometry_.stride = fb_info.stride;
            framebuffer_geometry_.bpp = fb_info.bpp;
            framebuffer_geometry_.format =
                (fb_info.format == simrv::util::FdtFramebufferFormat::R5G6B5)
                    ? FramebufferFormat::R5G6B5
                    : FramebufferFormat::A8R8G8B8;
            framebuffer_geometry_.base = fb_info.base;
            const auto fb_size = std::max<simrv::xlen::Address>(
                static_cast<simrv::xlen::Address>(fb_info.size),
                static_cast<simrv::xlen::Address>(framebuffer_geometry_.size_bytes()));
            if (runtime_->framebuffer == nullptr &&
                !ram_view().contains(framebuffer_geometry_.base,
                                     static_cast<std::size_t>(fb_size)) &&
                !memory().system_bus().router().is_range_mapped(framebuffer_geometry_.base,
                                                                fb_size)) {
                auto fb = std::make_unique<simrv::device::SimpleFramebufferMmio>(
                    "simple-framebuffer", framebuffer_geometry_.base, fb_size,
                    framebuffer_geometry_);
                if (memory().system_bus().add_node(fb.get())) {
                    runtime_->framebuffer = fb.get();
                    runtime_->extension_mmios.push_back(std::move(fb));
                }
            }
        }
        const auto dt_cap = static_cast<std::size_t>(effective_dram_size - dtb_offset);
        if (final_blob.size() > dt_cap)
            return std::unexpected("device tree does not fit in guest DRAM");
        const auto initialized_ram = ram_view();
        const simrv::xlen::Address dtb_address = (initialized_ram.base() + dtb_offset).raw();
        if (!initialized_ram.contains(simrv::xlen::PhysAddr{dtb_address}, final_blob.size()))
            return std::unexpected("device-tree region is outside DRAM");
        std::memcpy(initialized_ram.unchecked_ptr(simrv::xlen::PhysAddr{dtb_address}),
                    final_blob.data(), final_blob.size());

        if (config.files.uefi_enabled) {
            // OpenSBI FW_DYNAMIC reads this six-word structure from a2, then enters the S-mode
            // EDK2 volume at SimRV's PFlash0 base with the generated FDT still in a1.
            constexpr uint64_t kFwDynamicMagic = 0x4942534f;
            constexpr uint64_t kFwDynamicVersion = 2;
            constexpr uint64_t kFwDynamicModeSupervisor = 1;
            constexpr uint64_t kNoPreferredHart = UINT64_MAX;
            const simrv::xlen::Address fw_info_address =
                (initialized_ram.base() + dtb_offset - 4096).raw();
            constexpr std::array<uint64_t, 6> fw_info = {kFwDynamicMagic,
                                                         kFwDynamicVersion,
                                                         SIMRV_PLATFORM_PFLASH0_BASE,
                                                         kFwDynamicModeSupervisor,
                                                         0,
                                                         kNoPreferredHart};
            if (!initialized_ram.contains(simrv::xlen::PhysAddr{fw_info_address},
                                          sizeof(fw_info))) {
                return std::unexpected("OpenSBI FW_DYNAMIC info does not fit in guest DRAM");
            }
            std::memcpy(initialized_ram.unchecked_ptr(simrv::xlen::PhysAddr{fw_info_address}),
                        fw_info.data(), sizeof(fw_info));
            primary_hart().state().regs.write(simrv::xlen::RegId::A2,
                                              static_cast<simrv::xlen::Register>(fw_info_address));
            primary_hart().use_opensbi = true;
        }
    }

    if (config.files.disk_enabled) {
        if (runtime_->pci_disk) runtime_->pci_disk->load_disk(config.files.disk_path);
        if (runtime_->mmio_disk) runtime_->mmio_disk->load_disk(config.files.disk_path);
    }

    if (instruction_mix_enabled()) {
        primary_hart().e_instmix.fill(0);
        primary_hart().perf_counters.reset();
        primary_hart().last_retire_cycle_ = 0;
    }

    // ---- GDB stub initialization ----
    if (debugger_enabled()) {
        try {
            runtime_->gdb_stub = std::make_unique<simrv::debug::GdbStub>(debugger_port());
            execution_state_.store(ExecutionState::Paused, std::memory_order_release);
            runtime_->gdb_stub->start([this]() { notify_control_event(); });
            simrv::log::info("GDB server listening on port {}; target paused",
                             runtime_->gdb_stub->bound_port());
        } catch (const std::exception& ex) {
            const std::string err = std::string("GDB stub init failed: ") + ex.what();
            simrv::log::error("{}", err);
            return std::unexpected(err);
        }
    }

    // ---- Spike lockstep initialization ----
    if (lockstep_enabled()) {
        // Derive the ISA string from the active ISA preset and compile-time XLEN
        const std::string isa_str = simrv::debug::spike_isa_string(primary_hart().state().misa);
        const std::string spike_img = spike_elf().empty() ? binary_path() : spike_elf();
        runtime_->spike_lockstep = std::make_unique<simrv::debug::SpikeLockstep>(
            spike_binary(), spike_img, disk_path(), config.files.dvtree_path, isa_str);
        simrv::log::info("Spike lockstep co-simulation active (isa={})", isa_str);
        if (!runtime_->spike_lockstep->start()) {
            simrv::log::error("Failed to launch Spike for lockstep verification");
            return std::unexpected("Failed to launch Spike for lockstep verification");
        }
    }

    if (tui_enabled()) {
        execution_state_.store(ExecutionState::Paused, std::memory_order_release);
    }

    publish_lifecycle_event(LifecycleEventKind::Initialized);
    return {};
}

auto Machine::load_program_binary(const std::string& filepath) -> std::expected<void, std::string> {
    if (filepath.empty()) {
        return std::unexpected("Binary file path is empty");
    }
    auto next = configuration();
    next.files.binary_path = filepath;
    return stage_reconfiguration(std::move(next));
}

auto Machine::load_disk_image(const std::string& filepath) -> std::expected<void, std::string> {
    if (filepath.empty()) {
        return std::unexpected("Disk image file path is empty");
    }
    auto next = configuration();
    next.files.disk_path = filepath;
    next.files.disk_enabled = true;
    return stage_reconfiguration(std::move(next));
}

}  // namespace simrv::core

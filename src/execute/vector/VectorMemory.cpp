#include <cstring>

#include "VectorHelpers.hpp"
#include "VectorSubunits.hpp"
#include "simrv/CompilerHints.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/Pmp.hpp"
#include "simrv/debug/BreakpointManager.hpp"
#include "simrv/memory/MemoryAccess.hpp"
#include "simrv/memory/MemorySubsystem.hpp"

namespace simrv::execute::vector {

namespace {

[[nodiscard]] inline auto is_tohost_addr_range(core::CPU& cpu, simrv::xlen::PhysAddr paddr,
                                               uint32_t size) noexcept -> bool {
    const simrv::xlen::PhysAddr th = (cpu.machine_ != nullptr)
                                         ? simrv::xlen::PhysAddr{cpu.machine_->isa_test_tohost()}
                                         : simrv::xlen::PhysAddr{};
    return (th != 0 && paddr < th + 8 && paddr + size > th) ||
           (paddr < 0x80001008ULL && paddr + size > 0x80001000ULL) ||
           (paddr < 0x40008008ULL && paddr + size > 0x40008000ULL);
}

[[nodiscard]] auto get_direct_host_memory_for_range(
    core::CPU& cpu, simrv::xlen::VirtAddr base_addr, uint32_t total_bytes, bool is_write,
    simrv::xlen::PhysAddr* physical_address = nullptr) -> simrv::xlen::Byte* {
    if (total_bytes == 0 || cpu.machine_ == nullptr) return nullptr;
    // A direct RAM copy would bypass dirty cache lines and the modeled interconnect. Keep it
    // for instruction-mode execution only; cycle-accurate vector accesses must use MemoryAccess.
    if (cpu.machine_->runtime_profile.is_cycle_mode()) return nullptr;
    // The contiguous host-pointer path cannot preserve per-element translation
    // and privilege checks for vector accesses. Lower-privilege accesses must
    // go through MemoryAccess for every element.
    if (cpu.effective_data_privilege() != kPrivMachine) return nullptr;
    // The element-wise vector memory path applies pointer masking in
    // MemoryAccess::target_read/target_write. A contiguous direct-RAM access
    // would bypass that transform, and masking only the base is not equivalent
    // when address arithmetic crosses the PMLEN boundary. Keep the fast path
    // for already-canonical pointers and fall back for tagged pointers.
    if (simrv::memory::MemoryAccess::mask_user_pointer(cpu, base_addr) != base_addr) {
        return nullptr;
    }
    auto& machine = *cpu.machine_;
    // Direct copies must not bypass per-element triggers or store reservation effects.
    const bool store_needs_checks =
        is_write &&
        (cpu.cpu_model_config.mmio_console_redirect || cpu.state().lr_reservation_active ||
         machine.memory().reservation_table().may_have_reservations());
    if (simrv::compiler::unlikely(machine.breakpoint_manager().has_any() ||
                                  cpu.state().has_active_triggers || store_needs_checks)) {
        return nullptr;
    }
    const bool single_page = ((base_addr >> 12) == ((base_addr + total_bytes - 1) >> 12));
    if (!single_page) return nullptr;

    const bool m_mode_flat =
        (cpu.state().priv == kPrivMachine && (cpu.state().mstatus & core::MstatusBit::Mprv) == 0);
    if (m_mode_flat) {
        if (simrv::compiler::likely(
                machine.memory_geometry().contains(simrv::xlen::PhysAddr{base_addr.raw()},
                                                   total_bytes) &&
                machine.ram_view().contains(simrv::xlen::PhysAddr{base_addr.raw()}, total_bytes))) {
            const auto acc_type = is_write ? core::PmpAccessType::Write : core::PmpAccessType::Read;
            if (simrv::compiler::likely(
                    core::pmp::check_access(cpu.state(), simrv::xlen::PhysAddr{base_addr.raw()},
                                            total_bytes, acc_type, kPrivMachine))) {
                if (is_write && simrv::compiler::unlikely(is_tohost_addr_range(
                                    cpu, simrv::xlen::PhysAddr{base_addr.raw()}, total_bytes))) {
                    return nullptr;
                }
                if (physical_address != nullptr)
                    *physical_address = simrv::xlen::PhysAddr{base_addr.raw()};
                return machine.ram_view().unchecked_ptr(simrv::xlen::PhysAddr{base_addr.raw()});
            }
        }
        return nullptr;
    }

    const unsigned active_xlen = cpu.effective_data_xlen();
    simrv::xlen::VirtAddr lookup_addr = base_addr;
    if (active_xlen == 32) lookup_addr &= 0xFFFFFFFFULL;
    const unsigned page_offset = static_cast<unsigned>(lookup_addr.raw() & 0xFFFu);
    if (page_offset + total_bytes > 4096u) return nullptr;

    if (simrv::compiler::likely(
            simrv::xlen::satp_translation_enabled(cpu.state().satp, active_xlen))) {
        const simrv::xlen::PrivilegeLevel eff_priv = cpu.effective_data_privilege();
        const simrv::xlen::Word current_asid =
            simrv::xlen::satp_asid(cpu.state().satp, active_xlen);
        const simrv::xlen::Address vpn = lookup_addr.raw() >> 12;
        const size_t tlb_idx = core::CPU::soft_tlb_index(vpn);
        if (is_write) {
            const auto& entry = cpu.soft_tlb_write[tlb_idx];
            if (simrv::compiler::likely(
                    entry.matches(vpn, current_asid, eff_priv, cpu.soft_tlb_epoch))) {
                const simrv::xlen::PhysAddr physical = entry.paddr_base + page_offset;
                if (simrv::compiler::unlikely(cpu.state().num_active_pmp > 0) &&
                    simrv::compiler::unlikely(
                        !core::pmp::check_access(cpu.state(), physical, total_bytes,
                                                 core::PmpAccessType::Write, eff_priv))) {
                    return nullptr;
                }
                if (simrv::compiler::likely(entry.has_host_ptr())) {
                    if (simrv::compiler::unlikely(
                            is_tohost_addr_range(cpu, physical, total_bytes))) {
                        return nullptr;
                    }
                    if (physical_address != nullptr) *physical_address = physical;
                    return entry.host_ptr(simrv::xlen::VirtAddr{lookup_addr});
                }
            }
        } else {
            const auto& entry = cpu.soft_tlb_read[tlb_idx];
            if (simrv::compiler::likely(
                    entry.matches(vpn, current_asid, eff_priv, cpu.soft_tlb_epoch))) {
                const simrv::xlen::PhysAddr paddr = entry.paddr_base + page_offset;
                if (simrv::compiler::unlikely(cpu.state().num_active_pmp > 0) &&
                    simrv::compiler::unlikely(!core::pmp::check_access(
                        cpu.state(), paddr, total_bytes, core::PmpAccessType::Read, eff_priv))) {
                    return nullptr;
                }
                if (simrv::compiler::likely(entry.has_host_ptr())) {
                    return entry.host_ptr(simrv::xlen::VirtAddr{lookup_addr});
                }
            }
        }
    } else {
        if (simrv::compiler::likely(machine.memory_geometry().contains(
                                        simrv::xlen::PhysAddr{lookup_addr.raw()}, total_bytes) &&
                                    machine.ram_view().contains(
                                        simrv::xlen::PhysAddr{lookup_addr.raw()}, total_bytes))) {
            const auto acc_type = is_write ? core::PmpAccessType::Write : core::PmpAccessType::Read;
            if (simrv::compiler::likely(core::pmp::check_access(
                    cpu.state(), simrv::xlen::PhysAddr{lookup_addr.raw()}, total_bytes, acc_type,
                    cpu.effective_data_privilege()))) {
                if (is_write && simrv::compiler::unlikely(is_tohost_addr_range(
                                    cpu, simrv::xlen::PhysAddr{lookup_addr.raw()}, total_bytes))) {
                    return nullptr;
                }
                if (physical_address != nullptr)
                    *physical_address = simrv::xlen::PhysAddr{lookup_addr.raw()};
                return machine.ram_view().unchecked_ptr(simrv::xlen::PhysAddr{lookup_addr.raw()});
            }
        }
    }

    return nullptr;
}

// Whole vector load helper
void execute_vl_whole(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                      simrv::xlen::Register base_addr, uint32_t nr, uint32_t element_bytes) {
    const uint32_t vlen_bytes = cpu.state().regs.vlen_bytes();
    const uint32_t total_bytes = nr * vlen_bytes;
    if (cpu.state().vstart == 0 && total_bytes > 0) {
        if (element_bytes == 8 && !simrv::xlen::kIsXLen64) {
            if ((base_addr & 7) != 0) {
                cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                cpu.active_context().pending_tval = base_addr;
                cpu.state().vstart = 0;
                return;
            }
        }
        uint32_t byte_idx = 0;
        while (byte_idx < total_bytes) {
            const simrv::xlen::Address cur_addr = base_addr + byte_idx;
            const uint32_t page_offset = cur_addr & 0xFFFu;
            const uint32_t page_remain_bytes = 4096u - page_offset;
            const uint32_t chunk_bytes = std::min(total_bytes - byte_idx, page_remain_bytes);
            simrv::xlen::Byte* host_src = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{cur_addr}, chunk_bytes, false);
            if (host_src == nullptr) {
                break;
            }
            uint32_t chunk_rem = chunk_bytes;
            uint32_t chunk_copied = 0;
            while (chunk_rem > 0) {
                const uint32_t cur_byte = byte_idx + chunk_copied;
                const uint32_t r = cur_byte / vlen_bytes;
                const uint32_t in_reg = cur_byte % vlen_bytes;
                const uint32_t reg_chunk = std::min(chunk_rem, vlen_bytes - in_reg);
                const auto reg_idx =
                    static_cast<simrv::xlen::RegId>((static_cast<uint32_t>(rd) + r) % 32);
                auto& vreg = cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(reg_idx));
                std::memcpy(&vreg.u8[in_reg], host_src + chunk_copied, reg_chunk);
                chunk_copied += reg_chunk;
                chunk_rem -= reg_chunk;
            }
            byte_idx += chunk_bytes;
        }
        if (byte_idx == total_bytes) {
            return;
        }
        cpu.state().vstart = byte_idx / element_bytes;
    }

    const uint32_t elements = nr * vlen_bytes / element_bytes;
    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < elements; ++i) {
        const simrv::xlen::VirtAddr addr{base_addr + i * element_bytes};
        uint64_t val = 0;
        if (element_bytes == 8 && !simrv::xlen::kIsXLen64) {
            if ((addr & 7) != 0) {
                cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                cpu.active_context().pending_tval = addr.raw();
                cpu.state().vstart = i;
                return;
            }
            const simrv::xlen::Word lo =
                simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, isa::Funct3::Lw);
            if (cpu.ca_state.waiting_for_interconnect ||
                cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
            const simrv::xlen::Word hi =
                simrv::memory::MemoryAccess::loadInt(mem, cpu, addr + 4, isa::Funct3::Lw);
            val = static_cast<uint32_t>(lo) | (static_cast<uint64_t>(hi) << 32);
        } else {
            const isa::Funct3 width = element_bytes == 1   ? isa::Funct3::Lbu
                                      : element_bytes == 2 ? isa::Funct3::Lhu
                                      : element_bytes == 4 ? isa::Funct3::Lw
                                                           : isa::Funct3::Ld;
            val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, width);
        }
        if (cpu.ca_state.waiting_for_interconnect ||
            cpu.active_context().pending_exception.has_value()) {
            cpu.state().vstart = i;
            return;
        }
        for (uint32_t byte = 0; byte < element_bytes; ++byte) {
            const uint32_t offset = i * element_bytes + byte;
            const auto reg_idx =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(rd) + offset / vlen_bytes);
            cpu.state()
                .regs.read_vector(simrv::xlen::to_vec_reg_id(reg_idx))
                .u8[offset % vlen_bytes] = static_cast<uint8_t>(val >> (byte * 8));
        }
    }
}

// Whole vector store helper
void execute_vs_whole(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                      simrv::xlen::Register base_addr, uint32_t nr) {
    const uint32_t vlen_bytes = cpu.state().regs.vlen_bytes();
    const uint32_t total_bytes = nr * vlen_bytes;
    if (cpu.state().vstart == 0 && total_bytes > 0) {
        uint32_t byte_idx = 0;
        while (byte_idx < total_bytes) {
            const simrv::xlen::Address cur_addr = base_addr + byte_idx;
            const uint32_t page_offset = cur_addr & 0xFFFu;
            const uint32_t page_remain_bytes = 4096u - page_offset;
            const uint32_t chunk_bytes = std::min(total_bytes - byte_idx, page_remain_bytes);
            simrv::xlen::PhysAddr physical_address{};
            simrv::xlen::Byte* host_dst = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{cur_addr}, chunk_bytes, true, &physical_address);
            if (host_dst == nullptr) {
                break;
            }
            uint32_t chunk_rem = chunk_bytes;
            uint32_t chunk_copied = 0;
            while (chunk_rem > 0) {
                const uint32_t cur_byte = byte_idx + chunk_copied;
                const uint32_t r = cur_byte / vlen_bytes;
                const uint32_t in_reg = cur_byte % vlen_bytes;
                const uint32_t reg_chunk = std::min(chunk_rem, vlen_bytes - in_reg);
                const auto reg_idx =
                    static_cast<simrv::xlen::RegId>((static_cast<uint32_t>(vs3) + r) % 32);
                const auto& vreg =
                    cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(reg_idx));
                std::memcpy(host_dst + chunk_copied, &vreg.u8[in_reg], reg_chunk);
                chunk_copied += reg_chunk;
                chunk_rem -= reg_chunk;
            }
            if (simrv::compiler::unlikely(cpu.machine_ != nullptr &&
                                          mem.reservation_table().may_have_reservations())) {
                mem.reservation_table().invalidate_range(physical_address, chunk_bytes,
                                                         cpu.hart_id());
            }
            byte_idx += chunk_bytes;
        }
        if (byte_idx == total_bytes) {
            return;
        }
        cpu.state().vstart = byte_idx;
    }

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < total_bytes; i++) {
        simrv::xlen::VirtAddr addr{base_addr + i};
        uint32_t reg_idx = (static_cast<uint32_t>(vs3) + (i / cpu.state().regs.vlen_bytes())) % 32;
        uint8_t val =
            cpu.state()
                .regs
                .read_vector(simrv::xlen::to_vec_reg_id(static_cast<simrv::xlen::RegId>(reg_idx)))
                .u8[i % cpu.state().regs.vlen_bytes()];
        simrv::memory::MemoryAccess::storeInt(mem, cpu, addr, static_cast<simrv::xlen::Word>(val),
                                              isa::Funct3::Sb);
        if (cpu.ca_state.waiting_for_interconnect) {
            cpu.state().vstart = i;
            return;
        }
        if (cpu.active_context().pending_exception.has_value()) {
            cpu.state().vstart = i;
            return;
        }
    }
}

// Vector load helper (supports unit-stride load vle and unit-stride segment load vlseg)
template <typename T>
void execute_vle(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                 simrv::xlen::Register base_addr, bool vm, uint32_t vl, uint32_t nfields,
                 uint32_t field_registers, isa::Funct3 mem_f3, bool fault_only_first = false) {
    if (vm && nfields == 1 && !fault_only_first && cpu.state().vstart == 0 && vl > 0) {
        if constexpr (sizeof(T) == 8 && !simrv::xlen::kIsXLen64) {
            if ((base_addr & 7) != 0) {
                cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                cpu.active_context().pending_tval = base_addr;
                cpu.state().vstart = 0;
                return;
            }
        }
        uint32_t elem_idx = 0;
        const uint32_t elems_per_reg = cpu.state().regs.vlen_bytes() / sizeof(T);
        while (elem_idx < vl) {
            const simrv::xlen::Address cur_addr = base_addr + elem_idx * sizeof(T);
            const uint32_t page_offset = cur_addr & 0xFFFu;
            const uint32_t page_remain_bytes = 4096u - page_offset;
            const uint32_t page_remain_elems = page_remain_bytes / sizeof(T);
            if (page_remain_elems == 0) {
                break;
            }
            const uint32_t chunk_elems = std::min(vl - elem_idx, page_remain_elems);
            const uint32_t chunk_bytes = chunk_elems * sizeof(T);
            simrv::xlen::Byte* host_src = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{cur_addr}, chunk_bytes, false);
            if (host_src == nullptr) {
                break;
            }
            uint32_t chunk_rem = chunk_elems;
            uint32_t chunk_copied = 0;
            while (chunk_rem > 0) {
                const uint32_t cur_elem = elem_idx + chunk_copied;
                const uint32_t reg_offset = cur_elem / elems_per_reg;
                const uint32_t in_reg = cur_elem % elems_per_reg;
                const uint32_t chunk = std::min(chunk_rem, elems_per_reg - in_reg);
                const auto actual_reg =
                    static_cast<simrv::xlen::RegId>((std::to_underlying(rd) + reg_offset) & 0x1F);
                auto& vreg = cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(actual_reg));
                std::memcpy(&vreg.u8[in_reg * sizeof(T)], host_src + chunk_copied * sizeof(T),
                            chunk * sizeof(T));
                chunk_copied += chunk;
                chunk_rem -= chunk;
            }
            elem_idx += chunk_elems;
        }
        if (elem_idx == vl) {
            return;
        }
        cpu.state().vstart = elem_idx;
    }

    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        for (uint32_t f = 0; f < nfields; f++) {
            simrv::xlen::VirtAddr addr{
                static_cast<simrv::xlen::Word>(base_addr + (i * nfields + f) * sizeof(T))};
            uint64_t val = 0;
            if constexpr (sizeof(T) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::xlen::Word lo =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, isa::Funct3::Lw);
                    if (cpu.ca_state.waiting_for_interconnect) {
                        cpu.state().vstart = i;
                        return;
                    }
                    if (cpu.active_context().pending_exception.has_value()) {
                        if (fault_only_first && i != 0) {
                            cpu.active_context().pending_exception.reset();
                            cpu.active_context().pending_tval = 0;
                            cpu.state().vl = i;
                        } else {
                            cpu.state().vstart = i;
                        }
                        return;
                    }
                    simrv::xlen::Word hi =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr + 4, isa::Funct3::Lw);
                    val = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
                }
            } else {
                val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect) {
                cpu.state().vstart = i;
                return;
            }
            if (cpu.active_context().pending_exception.has_value()) {
                if (fault_only_first && i != 0) {
                    cpu.active_context().pending_exception.reset();
                    cpu.active_context().pending_tval = 0;
                    cpu.state().vl = i;
                    return;
                }
                cpu.state().vstart = i;
                return;
            }
            auto target_reg =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(rd) + f * field_registers);
            vector::set_group_element<T>(cpu.state().regs, target_reg, i, static_cast<T>(val));
        }
    }
}

void execute_vlm(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                 simrv::xlen::Register base_addr, uint32_t vl) {
    const uint32_t evl = (vl + 7) / 8;
    if (cpu.state().vstart == 0 && evl > 0) {
        simrv::xlen::Byte* host_src =
            get_direct_host_memory_for_range(cpu, simrv::xlen::VirtAddr{base_addr}, evl, false);
        if (host_src != nullptr) {
            std::memcpy(cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(rd)).u8.data(),
                        host_src, evl);
            return;
        }
    }
    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < evl; ++i) {
        const auto value = simrv::memory::MemoryAccess::loadInt(
            mem, cpu, simrv::xlen::VirtAddr{base_addr + i}, isa::Funct3::Lbu);
        if (cpu.ca_state.waiting_for_interconnect ||
            cpu.active_context().pending_exception.has_value()) {
            cpu.state().vstart = i;
            return;
        }
        vector::set_group_element<uint8_t>(cpu.state().regs, rd, i, static_cast<uint8_t>(value));
    }
}

void execute_vsm(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                 simrv::xlen::Register base_addr, uint32_t vl) {
    const uint32_t evl = (vl + 7) / 8;
    if (cpu.state().vstart == 0 && evl > 0) {
        simrv::xlen::PhysAddr physical_address{};
        simrv::xlen::Byte* host_dst = get_direct_host_memory_for_range(
            cpu, simrv::xlen::VirtAddr{base_addr}, evl, true, &physical_address);
        if (host_dst != nullptr) {
            std::memcpy(host_dst,
                        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(vs3)).u8.data(),
                        evl);
            if (simrv::compiler::unlikely(cpu.machine_ != nullptr &&
                                          mem.reservation_table().may_have_reservations())) {
                mem.reservation_table().invalidate_range(physical_address, evl, cpu.hart_id());
            }
            return;
        }
    }
    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < evl; ++i) {
        const auto value = vector::get_group_element<uint8_t>(cpu.state().regs, vs3, i);
        simrv::memory::MemoryAccess::storeInt(mem, cpu, simrv::xlen::VirtAddr{base_addr + i}, value,
                                              isa::Funct3::Sb);
        if (cpu.ca_state.waiting_for_interconnect ||
            cpu.active_context().pending_exception.has_value()) {
            cpu.state().vstart = i;
            return;
        }
    }
}

// Vector store helper (supports unit-stride store vse and unit-stride segment store vsseg)
template <typename T>
void execute_vse(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                 simrv::xlen::Register base_addr, bool vm, uint32_t vl, uint32_t nfields,
                 uint32_t field_registers, isa::Funct3 mem_f3) {
    if (vm && nfields == 1 && cpu.state().vstart == 0 && vl > 0) {
        if constexpr (sizeof(T) == 8 && !simrv::xlen::kIsXLen64) {
            if ((base_addr & 7) != 0) {
                cpu.active_context().pending_exception = ExceptionCode::MisalignedStore;
                cpu.active_context().pending_tval = base_addr;
                cpu.state().vstart = 0;
                return;
            }
        }
        uint32_t elem_idx = 0;
        const uint32_t elems_per_reg = cpu.state().regs.vlen_bytes() / sizeof(T);
        while (elem_idx < vl) {
            const simrv::xlen::Address cur_addr = base_addr + elem_idx * sizeof(T);
            const uint32_t page_offset = cur_addr & 0xFFFu;
            const uint32_t page_remain_bytes = 4096u - page_offset;
            const uint32_t page_remain_elems = page_remain_bytes / sizeof(T);
            if (page_remain_elems == 0) {
                break;
            }
            const uint32_t chunk_elems = std::min(vl - elem_idx, page_remain_elems);
            const uint32_t chunk_bytes = chunk_elems * sizeof(T);
            simrv::xlen::PhysAddr physical_address{};
            simrv::xlen::Byte* host_dst = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{cur_addr}, chunk_bytes, true, &physical_address);
            if (host_dst == nullptr) {
                break;
            }
            uint32_t chunk_rem = chunk_elems;
            uint32_t chunk_copied = 0;
            while (chunk_rem > 0) {
                const uint32_t cur_elem = elem_idx + chunk_copied;
                const uint32_t reg_offset = cur_elem / elems_per_reg;
                const uint32_t in_reg = cur_elem % elems_per_reg;
                const uint32_t chunk = std::min(chunk_rem, elems_per_reg - in_reg);
                const auto source_reg =
                    static_cast<simrv::xlen::RegId>((std::to_underlying(vs3) + reg_offset) & 0x1F);
                const auto& vreg =
                    cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(source_reg));
                std::memcpy(host_dst + chunk_copied * sizeof(T), &vreg.u8[in_reg * sizeof(T)],
                            chunk * sizeof(T));
                chunk_copied += chunk;
                chunk_rem -= chunk;
            }
            if (simrv::compiler::unlikely(cpu.machine_ != nullptr &&
                                          mem.reservation_table().may_have_reservations())) {
                mem.reservation_table().invalidate_range(physical_address, chunk_bytes,
                                                         cpu.hart_id());
            }
            elem_idx += chunk_elems;
        }
        if (elem_idx == vl) {
            return;
        }
        cpu.state().vstart = elem_idx;
    }

    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        for (uint32_t f = 0; f < nfields; f++) {
            simrv::xlen::VirtAddr addr{
                static_cast<simrv::xlen::Word>(base_addr + (i * nfields + f) * sizeof(T))};
            auto source_reg =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(vs3) + f * field_registers);
            T val = vector::get_group_element<T>(cpu.state().regs, source_reg, i);
            if constexpr (sizeof(T) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val), mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedStore;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                    if (cpu.ca_state.waiting_for_interconnect ||
                        cpu.active_context().pending_exception.has_value()) {
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr + 4,
                        static_cast<simrv::xlen::Word>((val >> 32) & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                }
            } else {
                simrv::memory::MemoryAccess::storeInt(mem, cpu, addr,
                                                      static_cast<simrv::xlen::Word>(val), mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect) {
                cpu.state().vstart = i;
                return;
            }
            if (cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
        }
    }
}

// Vector strided load helper
template <typename T>
void execute_vlse(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                  simrv::xlen::Register base_addr, simrv::xlen::Register stride_reg_val, bool vm,
                  uint32_t vl, uint32_t nfields, uint32_t field_registers, isa::Funct3 mem_f3) {
    if (vl == 0 || static_cast<uint32_t>(cpu.state().vstart) >= vl) return;
    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));
    auto stride = static_cast<int64_t>(
        static_cast<std::make_signed_t<simrv::xlen::Register>>(stride_reg_val));

    // Direct host DRAM fast-path when strided span resides within a single physical page
    if (stride >= 0 && stride <= 4096 && cpu.state().vstart == 0 &&
        (simrv::xlen::kIsXLen64 || sizeof(T) != 8 ||
         ((base_addr | static_cast<uint64_t>(stride)) & 7u) == 0)) {
        const uint64_t total_span = static_cast<uint64_t>(vl - 1) * static_cast<uint64_t>(stride) +
                                    static_cast<uint64_t>(nfields) * sizeof(T);
        if (total_span <= 4096u) {
            auto* host_ptr = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{base_addr}, static_cast<uint32_t>(total_span), false);
            if (host_ptr != nullptr) {
                for (uint32_t i = 0; i < vl; ++i) {
                    if (!vector::is_element_active(mask_reg, i, vm)) continue;
                    for (uint32_t f = 0; f < nfields; ++f) {
                        const size_t offset = static_cast<size_t>(i * stride + f * sizeof(T));
                        T val = 0;
                        std::memcpy(&val, host_ptr + offset, sizeof(T));
                        const auto target = static_cast<simrv::xlen::RegId>(
                            static_cast<uint32_t>(rd) + f * field_registers);
                        vector::set_group_element<T>(cpu.state().regs, target, i, val);
                    }
                }
                return;
            }
        }
    }

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        for (uint32_t f = 0; f < nfields; ++f) {
            simrv::xlen::VirtAddr addr{
                static_cast<simrv::xlen::Word>(base_addr + i * stride + f * sizeof(T))};
            uint64_t val = 0;
            if constexpr (sizeof(T) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::xlen::Word lo =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, isa::Funct3::Lw);
                    if (cpu.ca_state.waiting_for_interconnect ||
                        cpu.active_context().pending_exception.has_value()) {
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::xlen::Word hi =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr + 4, isa::Funct3::Lw);
                    val = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
                }
            } else {
                val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect ||
                cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
            const auto target =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(rd) + f * field_registers);
            vector::set_group_element<T>(cpu.state().regs, target, i, static_cast<T>(val));
        }
    }
}

// Vector strided store helper
template <typename T>
void execute_vsse(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                  simrv::xlen::Register base_addr, simrv::xlen::Register stride_reg_val, bool vm,
                  uint32_t vl, uint32_t nfields, uint32_t field_registers, isa::Funct3 mem_f3) {
    if (vl == 0 || static_cast<uint32_t>(cpu.state().vstart) >= vl) return;
    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));
    auto stride = static_cast<int64_t>(
        static_cast<std::make_signed_t<simrv::xlen::Register>>(stride_reg_val));

    // Direct host DRAM fast-path when strided span resides within a single physical page
    if (stride >= 0 && stride <= 4096 && cpu.state().vstart == 0 &&
        (simrv::xlen::kIsXLen64 || sizeof(T) != 8 ||
         ((base_addr | static_cast<uint64_t>(stride)) & 7u) == 0)) {
        const uint64_t total_span = static_cast<uint64_t>(vl - 1) * static_cast<uint64_t>(stride) +
                                    static_cast<uint64_t>(nfields) * sizeof(T);
        if (total_span <= 4096u) {
            auto* host_ptr = get_direct_host_memory_for_range(
                cpu, simrv::xlen::VirtAddr{base_addr}, static_cast<uint32_t>(total_span), true);
            if (host_ptr != nullptr) {
                for (uint32_t i = 0; i < vl; ++i) {
                    if (!vector::is_element_active(mask_reg, i, vm)) continue;
                    for (uint32_t f = 0; f < nfields; ++f) {
                        const size_t offset = static_cast<size_t>(i * stride + f * sizeof(T));
                        const auto source = static_cast<simrv::xlen::RegId>(
                            static_cast<uint32_t>(vs3) + f * field_registers);
                        T val = vector::get_group_element<T>(cpu.state().regs, source, i);
                        std::memcpy(host_ptr + offset, &val, sizeof(T));
                    }
                }
                return;
            }
        }
    }

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        for (uint32_t f = 0; f < nfields; ++f) {
            simrv::xlen::VirtAddr addr{
                static_cast<simrv::xlen::Word>(base_addr + i * stride + f * sizeof(T))};
            const auto source =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(vs3) + f * field_registers);
            T val = vector::get_group_element<T>(cpu.state().regs, source, i);
            if constexpr (sizeof(T) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val), mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedStore;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                    if (cpu.ca_state.waiting_for_interconnect ||
                        cpu.active_context().pending_exception.has_value()) {
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr + 4,
                        static_cast<simrv::xlen::Word>((val >> 32) & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                }
            } else {
                simrv::memory::MemoryAccess::storeInt(mem, cpu, addr,
                                                      static_cast<simrv::xlen::Word>(val), mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect ||
                cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
        }
    }
}

// Vector indexed load helper
template <typename T_data, typename T_idx>
void execute_vluxei(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                    simrv::xlen::Register base_addr, simrv::xlen::RegId vs2, bool vm, uint32_t vl,
                    uint32_t nfields, uint32_t field_registers, isa::Funct3 mem_f3) {
    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        auto offset = vector::get_group_element<T_idx>(cpu.state().regs, vs2, i);
        for (uint32_t f = 0; f < nfields; ++f) {
            simrv::xlen::VirtAddr addr{static_cast<simrv::xlen::Word>(
                base_addr + static_cast<int64_t>(offset) + f * sizeof(T_data))};

            uint64_t val = 0;
            if constexpr (sizeof(T_data) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedLoad;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::xlen::Word lo =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, isa::Funct3::Lw);
                    if (cpu.ca_state.waiting_for_interconnect ||
                        cpu.active_context().pending_exception.has_value()) {
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::xlen::Word hi =
                        simrv::memory::MemoryAccess::loadInt(mem, cpu, addr + 4, isa::Funct3::Lw);
                    val = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
                }
            } else {
                val = simrv::memory::MemoryAccess::loadInt(mem, cpu, addr, mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect ||
                cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
            const auto target =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(rd) + f * field_registers);
            vector::set_group_element<T_data>(cpu.state().regs, target, i,
                                              static_cast<T_data>(val));
        }
    }
}

template <typename T_idx>
void dispatch_vluxei(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId rd,
                     simrv::xlen::Register base_addr, simrv::xlen::RegId vs2, bool vm, uint32_t vl,
                     uint32_t sew, uint32_t nfields, uint32_t field_registers) {
    if (sew == 8) {
        execute_vluxei<uint8_t, T_idx>(cpu, mem, rd, base_addr, vs2, vm, vl, nfields,
                                       field_registers, isa::Funct3::Lbu);
    } else if (sew == 16) {
        execute_vluxei<uint16_t, T_idx>(cpu, mem, rd, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Lhu);
    } else if (sew == 32) {
        execute_vluxei<uint32_t, T_idx>(cpu, mem, rd, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Lw);
    } else {
        execute_vluxei<uint64_t, T_idx>(cpu, mem, rd, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Ld);
    }
}

// Vector indexed store helper
template <typename T_data, typename T_idx>
void execute_vsuxei(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                    simrv::xlen::Register base_addr, simrv::xlen::RegId vs2, bool vm, uint32_t vl,
                    uint32_t nfields, uint32_t field_registers, isa::Funct3 mem_f3) {
    const auto& mask_reg =
        cpu.state().regs.read_vector(simrv::xlen::to_vec_reg_id(simrv::xlen::RegId::Zero));

    for (auto i = static_cast<uint32_t>(cpu.state().vstart); i < vl; i++) {
        if (!vector::is_element_active(mask_reg, i, vm)) continue;
        auto offset = vector::get_group_element<T_idx>(cpu.state().regs, vs2, i);
        for (uint32_t f = 0; f < nfields; ++f) {
            simrv::xlen::VirtAddr addr{static_cast<simrv::xlen::Word>(
                base_addr + static_cast<int64_t>(offset) + f * sizeof(T_data))};
            const auto source =
                static_cast<simrv::xlen::RegId>(static_cast<uint32_t>(vs3) + f * field_registers);
            auto val = vector::get_group_element<T_data>(cpu.state().regs, source, i);
            if constexpr (sizeof(T_data) == 8) {
                if constexpr (simrv::xlen::kIsXLen64) {
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val), mem_f3);
                } else {
                    if (simrv::compiler::unlikely((addr & 7) != 0)) {
                        cpu.active_context().pending_exception = ExceptionCode::MisalignedStore;
                        cpu.active_context().pending_tval = addr.raw();
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr, static_cast<simrv::xlen::Word>(val & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                    if (cpu.ca_state.waiting_for_interconnect ||
                        cpu.active_context().pending_exception.has_value()) {
                        cpu.state().vstart = i;
                        return;
                    }
                    simrv::memory::MemoryAccess::storeInt(
                        mem, cpu, addr + 4,
                        static_cast<simrv::xlen::Word>((val >> 32) & 0xFFFFFFFFULL),
                        isa::Funct3::Sw);
                }
            } else {
                simrv::memory::MemoryAccess::storeInt(mem, cpu, addr,
                                                      static_cast<simrv::xlen::Word>(val), mem_f3);
            }
            if (cpu.ca_state.waiting_for_interconnect ||
                cpu.active_context().pending_exception.has_value()) {
                cpu.state().vstart = i;
                return;
            }
        }
    }
}

template <typename T_idx>
void dispatch_vsuxei(core::CPU& cpu, simrv::memory::MemorySubsystem& mem, simrv::xlen::RegId vs3,
                     simrv::xlen::Register base_addr, simrv::xlen::RegId vs2, bool vm, uint32_t vl,
                     uint32_t sew, uint32_t nfields, uint32_t field_registers) {
    if (sew == 8) {
        execute_vsuxei<uint8_t, T_idx>(cpu, mem, vs3, base_addr, vs2, vm, vl, nfields,
                                       field_registers, isa::Funct3::Sb);
    } else if (sew == 16) {
        execute_vsuxei<uint16_t, T_idx>(cpu, mem, vs3, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Sh);
    } else if (sew == 32) {
        execute_vsuxei<uint32_t, T_idx>(cpu, mem, vs3, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Sw);
    } else {
        execute_vsuxei<uint64_t, T_idx>(cpu, mem, vs3, base_addr, vs2, vm, vl, nfields,
                                        field_registers, isa::Funct3::Sd);
    }
}

}  // namespace

void execute_vector_memory(core::CPU& cpu, memory::MemorySubsystem& mem, isa::OperationId op_id,
                           simrv::xlen::RegId rd, simrv::xlen::RegId rs1, simrv::xlen::RegId rs2,
                           bool vm, uint32_t vl, uint32_t sew, uint32_t nfields,
                           uint32_t field_registers) {
    const bool cycle_mode =
        cpu.machine_ != nullptr && cpu.machine_->runtime_profile.is_cycle_mode();
    const auto operand = [&](simrv::xlen::RegId reg, simrv::xlen::Register forwarded) {
        return cycle_mode ? forwarded : cpu.state().regs.read(reg);
    };
    const auto base_addr = operand(rs1, cpu.active_context().rrs1);
    switch (op_id) {
        case isa::OperationId::VLE8_V:
            execute_vle<uint8_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                 isa::Funct3::Lbu);
            break;
        case isa::OperationId::VLE16_V:
            execute_vle<uint16_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Lhu);
            break;
        case isa::OperationId::VLE32_V:
            execute_vle<uint32_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Lw);
            break;
        case isa::OperationId::VLE64_V:
            execute_vle<uint64_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Ld);
            break;
        case isa::OperationId::VLE8FF_V:
            execute_vle<uint8_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                 isa::Funct3::Lbu, true);
            break;
        case isa::OperationId::VLE16FF_V:
            execute_vle<uint16_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Lhu, true);
            break;
        case isa::OperationId::VLE32FF_V:
            execute_vle<uint32_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Lw, true);
            break;
        case isa::OperationId::VLE64FF_V:
            execute_vle<uint64_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Ld, true);
            break;
        case isa::OperationId::VLM_V:
            execute_vlm(cpu, mem, rd, base_addr, vl);
            break;
        case isa::OperationId::VSE8_V:
            execute_vse<uint8_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                 isa::Funct3::Sb);
            break;
        case isa::OperationId::VSE16_V:
            execute_vse<uint16_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Sh);
            break;
        case isa::OperationId::VSE32_V:
            execute_vse<uint32_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Sw);
            break;
        case isa::OperationId::VSE64_V:
            execute_vse<uint64_t>(cpu, mem, rd, base_addr, vm, vl, nfields, field_registers,
                                  isa::Funct3::Sd);
            break;
        case isa::OperationId::VSM_V:
            execute_vsm(cpu, mem, rd, base_addr, vl);
            break;

        case isa::OperationId::VLSE8_V:
            execute_vlse<uint8_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                  vm, vl, nfields, field_registers, isa::Funct3::Lbu);
            break;
        case isa::OperationId::VLSE16_V:
            execute_vlse<uint16_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Lhu);
            break;
        case isa::OperationId::VLSE32_V:
            execute_vlse<uint32_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Lw);
            break;
        case isa::OperationId::VLSE64_V:
            execute_vlse<uint64_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Ld);
            break;

        case isa::OperationId::VSSE8_V:
            execute_vsse<uint8_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                  vm, vl, nfields, field_registers, isa::Funct3::Sb);
            break;
        case isa::OperationId::VSSE16_V:
            execute_vsse<uint16_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Sh);
            break;
        case isa::OperationId::VSSE32_V:
            execute_vsse<uint32_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Sw);
            break;
        case isa::OperationId::VSSE64_V:
            execute_vsse<uint64_t>(cpu, mem, rd, base_addr, operand(rs2, cpu.active_context().rrs2),
                                   vm, vl, nfields, field_registers, isa::Funct3::Sd);
            break;

        case isa::OperationId::VLUXEI8_V:
        case isa::OperationId::VLOXEI8_V:
            dispatch_vluxei<uint8_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                     field_registers);
            break;
        case isa::OperationId::VLUXEI16_V:
        case isa::OperationId::VLOXEI16_V:
            dispatch_vluxei<uint16_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;
        case isa::OperationId::VLUXEI32_V:
        case isa::OperationId::VLOXEI32_V:
            dispatch_vluxei<uint32_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;
        case isa::OperationId::VLUXEI64_V:
        case isa::OperationId::VLOXEI64_V:
            dispatch_vluxei<uint64_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;

        case isa::OperationId::VSUXEI8_V:
        case isa::OperationId::VSOXEI8_V:
            dispatch_vsuxei<uint8_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                     field_registers);
            break;
        case isa::OperationId::VSUXEI16_V:
        case isa::OperationId::VSOXEI16_V:
            dispatch_vsuxei<uint16_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;
        case isa::OperationId::VSUXEI32_V:
        case isa::OperationId::VSOXEI32_V:
            dispatch_vsuxei<uint32_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;
        case isa::OperationId::VSUXEI64_V:
        case isa::OperationId::VSOXEI64_V:
            dispatch_vsuxei<uint64_t>(cpu, mem, rd, base_addr, rs2, vm, vl, sew, nfields,
                                      field_registers);
            break;

        // Whole loads
        case isa::OperationId::VL1RE8_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 1, 1);
            break;
        case isa::OperationId::VL1RE16_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 1, 2);
            break;
        case isa::OperationId::VL1RE32_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 1, 4);
            break;
        case isa::OperationId::VL1RE64_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 1, 8);
            break;
        case isa::OperationId::VL2RE8_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 2, 1);
            break;
        case isa::OperationId::VL2RE16_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 2, 2);
            break;
        case isa::OperationId::VL2RE32_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 2, 4);
            break;
        case isa::OperationId::VL2RE64_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 2, 8);
            break;
        case isa::OperationId::VL4RE8_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 4, 1);
            break;
        case isa::OperationId::VL4RE16_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 4, 2);
            break;
        case isa::OperationId::VL4RE32_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 4, 4);
            break;
        case isa::OperationId::VL4RE64_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 4, 8);
            break;
        case isa::OperationId::VL8RE8_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 8, 1);
            break;
        case isa::OperationId::VL8RE16_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 8, 2);
            break;
        case isa::OperationId::VL8RE32_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 8, 4);
            break;
        case isa::OperationId::VL8RE64_V:
            execute_vl_whole(cpu, mem, rd, base_addr, 8, 8);
            break;

        // Whole stores
        case isa::OperationId::VS1R_V:
            execute_vs_whole(cpu, mem, rd, base_addr, 1);
            break;
        case isa::OperationId::VS2R_V:
            execute_vs_whole(cpu, mem, rd, base_addr, 2);
            break;
        case isa::OperationId::VS4R_V:
            execute_vs_whole(cpu, mem, rd, base_addr, 4);
            break;
        case isa::OperationId::VS8R_V:
            execute_vs_whole(cpu, mem, rd, base_addr, 8);
            break;

        default:
            break;
    }
}

}  // namespace simrv::execute::vector

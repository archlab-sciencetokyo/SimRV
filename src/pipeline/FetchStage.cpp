/**
 * @file FetchStage.cpp
 * @brief Instruction Fetch (IF) stage implementation.
 */
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <utility>

#include "simrv/CompilerHints.hpp"
#include "simrv/core/Cpu.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/Pmp.hpp"
#include "simrv/debug/GdbStub.hpp"
#include "simrv/debug/SpikeLockstep.hpp"
#include "simrv/device/Uart.hpp"
#include "simrv/isa/Common.hpp"
#include "simrv/isa/Zk.hpp"
#include "simrv/memory/MemoryAccess.hpp"
#include "simrv/memory/MemorySubsystem.hpp"
#include "simrv/memory/MemoryUtil.hpp"
#include "simrv/memory/Mmu.hpp"
#include "simrv/pipeline/Decoder.hpp"
#include "simrv/pipeline/OperationTraits.hpp"
#include "simrv/tui/Tui.hpp"
#include "simrv/xlen/AddressTypes.hpp"
#include "simrv/xlen/Constants.hpp"
#include "simrv/xlen/IdentifierTypes.hpp"
#include "simrv/xlen/RegisterTypes.hpp"

namespace simrv::core {

using namespace simrv::isa;

namespace {
[[nodiscard]] inline auto fetch_translation_enabled(const ArchState& state) noexcept -> bool {
    if (state.priv == kPrivMachine) return false;
    if (simrv::xlen::satp_translation_enabled(state.virt ? state.vsatp : state.satp,
                                              state.regs.xlen)) {
        return true;
    }
    return state.virt && state.regs.xlen == 64 &&
           simrv::xlen::satp_translation_enabled(state.hgatp, state.regs.xlen);
}

[[nodiscard]] inline auto is_guest_page_fault(simrv::xlen::TrapCause cause) noexcept -> bool {
    return cause == to_trap_cause(ExceptionCode::GuestInstructionPageFault) ||
           cause == to_trap_cause(ExceptionCode::GuestLoadPageFault) ||
           cause == to_trap_cause(ExceptionCode::GuestStorePageFault);
}

void release_instruction_eviction(Machine& machine, CPU& cpu) {
    const auto evicted = cpu.icache.take_last_eviction();
    if (!evicted.has_value()) return;
    simrv::memory::TlChannelC release{};
    release.opcode = simrv::memory::TlOpcodeC::Release;
    release.report = simrv::memory::report_for(evicted->state, simrv::memory::TlCap::ToN);
    release.size = simrv::memory::kTlBlockSize;
    release.source =
        simrv::memory::make_tl_source(cpu.hart_id(), simrv::memory::TlPort::Instruction);
    release.hart = cpu.hart_id();
    release.address = evicted->address;
    simrv::memory::TlChannelD acknowledgement{};
    (void)machine.memory().system_bus().release_line(release, acknowledgement);
}

[[nodiscard]] inline auto check_fetch_alignment(ArchState& state,
                                                simrv::pipeline::PipelineContext& ctx) noexcept
    -> bool {
    state.canonicalize_pc();
    ctx.tlb_miss = false;
    const bool has_c = misa_has_extension(state.misa, isa::IsaExtension::C);
    const simrv::xlen::Word alignment_mask = has_c ? 1u : 3u;
    if ((state.pc & alignment_mask) != 0) {
        ctx.pending_exception = ExceptionCode::MisalignedFetch;
        ctx.pending_tval = state.pc.raw();
        ctx.ir = isa::kNop32;
        ctx.op_id = isa::ILLEGAL;
        return false;
    }
    return true;
}

}  // namespace

// ==========================================
// IF (Instruction Fetch) Stage
// ==========================================

void CPU::run_fetch_stage(Machine& machine) {
    auto& ctx = active_context();
    ctx.hypervisor_memory_access_fault = false;
    if (!check_fetch_alignment(state_, ctx)) return;

    const bool split_page =
        ((state_.pc & ~simrv::memory::kPageMask) != ((state_.pc + 2) & ~simrv::memory::kPageMask));
    const bool translation_enabled = fetch_translation_enabled(state_);

    fetch_address_translate(machine);

    if (simrv::compiler::unlikely(translation_enabled)) {
        fetch_resolve_page_walk(machine, 1);
        if (ca_state.waiting_for_interconnect) return;
        if (simrv::compiler::likely(!split_page)) {
            if (!ctx.pending_exception.has_value() && ctx.padr1 != simrv::xlen::kWordAllOnes) {
                ctx.padr2 = ctx.padr1 + 2;
            }
        } else {
            fetch_resolve_page_walk(machine, 2);
            if (ca_state.waiting_for_interconnect) return;
        }
    }

    fetch_read_instruction_word(machine);
    if (ca_state.waiting_for_interconnect) return;

    // Decode cache hit: skip decompression and decode dispatch for instructions fetched
    // from this virtual PC before in cycle-accurate pipeline mode. The cache holds the
    // fully-decoded result including the decompressed ir, op_id, imm, and all register fields.
    if (machine.runtime_profile.is_cycle_mode()) {
        if (auto* cached = decode_cache.lookup(ctx.cpc);
            simrv::compiler::likely(cached != nullptr)) {
            cached->copy_to(ctx);
            return;
        }
    }

    decode_and_normalize_instruction(machine);

    // Insert successful decode results into the cache for future fetches of this PC.
    // Instructions that raised exceptions are not cached; they re-decode each time,
    // which is correct since the exception path must re-evaluate validity in context.
    if (machine.runtime_profile.is_cycle_mode()) {
        if (simrv::compiler::likely(!ctx.pending_exception.has_value())) {
            CachedOp op;
            op.copy_from(ctx);
            decode_cache.insert(ctx.cpc, op);
        }
    }
}

void CPU::fetch_address_translate(Machine& machine) {
    auto& ctx = active_context();
    simrv::xlen::Word w_padr1 = simrv::xlen::kWordAllOnes;
    simrv::xlen::Word w_padr2 = simrv::xlen::kWordAllOnes;
    simrv::xlen::Word const w_vadr1 = state_.pc.raw();
    simrv::xlen::Word const w_vadr2 = w_vadr1 + 2;

    ctx.cpc = state_.pc;

    if (!fetch_translation_enabled(state_)) {
        w_padr1 = (state_.regs.xlen == 32) ? (w_vadr1 & 0xFFFFFFFFULL) : w_vadr1;
        w_padr2 = (state_.regs.xlen == 32) ? (w_vadr2 & 0xFFFFFFFFULL) : w_vadr2;
    } else {
        const bool split_page =
            ((w_vadr1 & ~simrv::memory::kPageMask) != (w_vadr2 & ~simrv::memory::kPageMask));
        const simrv::xlen::Word current_asid =
            simrv::xlen::satp_asid(active_satp(), state_.regs.xlen);

        const simrv::xlen::Address vpn1 = w_vadr1 >> 12;
        const size_t tlb_idx1 = core::CPU::soft_tlb_index(vpn1);
        const auto& se1 = soft_tlb_inst[tlb_idx1];
        if (simrv::compiler::likely(se1.matches(vpn1, current_asid, state_.priv, soft_tlb_epoch))) {
            w_padr1 = (se1.paddr_base + (w_vadr1 & simrv::memory::kPageMask)).raw();
        } else {
            TLBEntry* tlb_e1 =
                tlb.lookup_inst_r(simrv::xlen::VirtAddr{w_vadr1}, current_asid, state_.priv);
            if (tlb_e1) {
                w_padr1 = (tlb_e1->p_addr + (w_vadr1 & simrv::memory::kPageMask)).raw();
                simrv::xlen::Byte* const host_base =
                    (machine.ram_view().contains(tlb_e1->p_addr, 4096) &&
                     (state_.num_active_pmp == 0 ||
                      core::pmp::check_access(state_, tlb_e1->p_addr, 4096,
                                              core::PmpAccessType::Execute, state_.priv)))
                        ? machine.ram_view().unchecked_ptr(tlb_e1->p_addr)
                        : nullptr;
                soft_tlb_inst[tlb_idx1].set(vpn1, current_asid, state_.priv, soft_tlb_epoch,
                                            tlb_e1->p_addr, host_base, tlb_e1->global);
            }
        }

        if (simrv::compiler::likely(!split_page)) {
            if (w_padr1 != simrv::xlen::kWordAllOnes) {
                w_padr2 = w_padr1 + 2;
            }
        } else {
            const simrv::xlen::Address vpn2 = w_vadr2 >> 12;
            const size_t tlb_idx2 = core::CPU::soft_tlb_index(vpn2);
            const auto& se2 = soft_tlb_inst[tlb_idx2];
            if (simrv::compiler::likely(
                    se2.matches(vpn2, current_asid, state_.priv, soft_tlb_epoch))) {
                w_padr2 = (se2.paddr_base + (w_vadr2 & simrv::memory::kPageMask)).raw();
            } else {
                TLBEntry* tlb_e2 =
                    tlb.lookup_inst_r(simrv::xlen::VirtAddr{w_vadr2}, current_asid, state_.priv);
                if (tlb_e2) {
                    w_padr2 = (tlb_e2->p_addr + (w_vadr2 & simrv::memory::kPageMask)).raw();
                    simrv::xlen::Byte* const host_base =
                        (machine.ram_view().contains(tlb_e2->p_addr, 4096) &&
                         (state_.num_active_pmp == 0 ||
                          core::pmp::check_access(state_, tlb_e2->p_addr, 4096,
                                                  core::PmpAccessType::Execute, state_.priv)))
                            ? machine.ram_view().unchecked_ptr(tlb_e2->p_addr)
                            : nullptr;
                    soft_tlb_inst[tlb_idx2].set(vpn2, current_asid, state_.priv, soft_tlb_epoch,
                                                tlb_e2->p_addr, host_base, tlb_e2->global);
                }
            }
        }
    }
    ctx.padr1 = simrv::xlen::PhysAddr{w_padr1};
    ctx.padr2 = simrv::xlen::PhysAddr{w_padr2};
}

void CPU::fetch_resolve_page_walk(Machine& machine, int state) {
    auto& ctx = active_context();
    if (ctx.pending_exception.has_value()) {
        return;
    }

    simrv::xlen::PhysAddr w_padr = (state == 1) ? ctx.padr1 : ctx.padr2;
    simrv::xlen::PhysAddr* r_padr = (state == 1) ? &ctx.padr1 : &ctx.padr2;
    simrv::xlen::VirtAddr const w_vadr = state_.pc + (state == 1 ? 0 : 2);
    if constexpr (simrv::xlen::kIsXLen64) {
        if (simrv::compiler::unlikely(
                !simrv::Mmu::is_canonical(w_vadr, active_satp(), state_.regs.xlen))) {
            ctx.pending_exception = ExceptionCode::FetchPageFault;
            ctx.pending_tval = w_vadr.raw();
            return;
        }
    }
    if (w_padr == simrv::xlen::kWordAllOnes) {
        ctx.tlb_miss = true;
        record_hpm_event(HpmEvent::ITlbMiss);

        auto translate_res =
            translate_stage_address(machine, w_vadr, PteAccess::Code, state_.priv, state_.regs.xlen,
                                    simrv::memory::TlPort::Instruction, ca_state.instruction_walk);
        if (!translate_res.has_value()) return;
        static_cast<void>(
            (*translate_res)
                .and_then([&](PageWalkResult res) -> std::expected<void, simrv::xlen::TrapCause> {
                    w_padr = res.physical_address;
                    const simrv::xlen::Word asid =
                        simrv::xlen::satp_asid(active_satp(), state_.regs.xlen);
                    tlb.insert_inst_r(w_vadr, w_padr, asid, state_.priv, res.global());
                    const simrv::xlen::Address vpn = w_vadr.raw() >> 12;
                    const simrv::xlen::PhysAddr page_base = w_padr & ~simrv::memory::kPageMask;
                    simrv::xlen::Byte* const host_base =
                        (machine.ram_view().contains(page_base, 4096) &&
                         (state_.num_active_pmp == 0 ||
                          core::pmp::check_access(state_, page_base, 4096,
                                                  core::PmpAccessType::Execute, state_.priv)))
                            ? machine.ram_view().unchecked_ptr(page_base)
                            : nullptr;
                    soft_tlb_inst[core::CPU::soft_tlb_index(vpn)].set(
                        vpn, asid, state_.priv, soft_tlb_epoch, page_base, host_base, res.global());
                    return {};
                })
                .or_else([&](simrv::xlen::TrapCause error)
                             -> std::expected<void, simrv::xlen::TrapCause> {
                    ctx.pending_exception = to_exception_code(error);
                    ctx.pending_tval = w_vadr.raw();
                    return {};
                }));
    }
    *r_padr = w_padr;
}

auto CPU::translate_stage_address(Machine& machine, simrv::xlen::VirtAddr virtual_address,
                                  PteAccess access, simrv::xlen::PrivilegeLevel privilege,
                                  unsigned active_xlen, simrv::memory::TlPort port,
                                  simrv::pipeline::TimedPageWalkState& timed_walk)
    -> std::optional<std::expected<PageWalkResult, simrv::xlen::TrapCause>> {
    auto* mmu = machine.memory_.mmu();
    const bool force_virt =
        (port == simrv::memory::TlPort::Data) ? effective_data_virt() : state_.virt;
    const auto satp = (port == simrv::memory::TlPort::Data)
                          ? active_satp()
                          : (state_.virt ? state_.vsatp : state_.satp);
    const auto status = (port == simrv::memory::TlPort::Data)
                            ? active_translation_status()
                            : (state_.virt ? (state_.vsstatus | (state_.mstatus & MstatusBit::Mxr))
                                           : state_.mstatus);
    const bool allow_ad_update =
        state_.enabled_extensions.has(isa::MultiLetterExtension::Svadu) &&
        ((static_cast<uint64_t>(force_virt ? state_.henvcfg : state_.menvcfg) &
          (uint64_t{1} << 61U)) != 0);
    if (machine.runtime_profile.is_instruction_mode()) {
        simrv::memory::GuestPhysAddr guest_fault_address{};
        bool implicit_vs_stage_page_table_fault = false;
        const bool saved_virt = state_.virt;
        state_.virt = force_virt;
        auto result = mmu->translate(virtual_address, access, privilege, status, satp, active_xlen,
                                     allow_ad_update, &state_, &guest_fault_address,
                                     &implicit_vs_stage_page_table_fault);
        state_.virt = saved_virt;
        active_context().pending_htval =
            result || !is_guest_page_fault(result.error()) ? 0 : guest_fault_address.raw() >> 2U;
        active_context().pending_htinst =
            !result && is_guest_page_fault(result.error()) && implicit_vs_stage_page_table_fault
                ? 0x3000
                : 0;
        return result;
    }

    if (!timed_walk.active || timed_walk.walk.virtual_address != virtual_address ||
        timed_walk.walk.access != access || timed_walk.walk.privilege != privilege) {
        if (timed_walk.active && timed_walk.request_pending) {
            machine.memory_.system_bus().cancel_source(timed_walk.source);
        }
        const bool saved_virt = state_.virt;
        state_.virt = force_virt;
        timed_walk.walk = mmu->begin_page_walk(virtual_address, access, privilege, status, satp,
                                               active_xlen, allow_ad_update, &state_);
        state_.virt = saved_virt;
        timed_walk.source = simrv::memory::make_tl_source(hart_id(), port);
        timed_walk.active = true;
        timed_walk.request_pending = false;
    }

    auto& walk = timed_walk.walk;
    if (timed_walk.request_pending) {
        simrv::memory::Bus::TimedResponse response{};
        if (!machine.memory_.system_bus().try_get_timed_response(timed_walk.source, response)) {
            ca_state.waiting_for_interconnect = true;
            return std::nullopt;
        }
        timed_walk.request_pending = false;
        if (response.payload.failed()) {
            Mmu::fail_page_walk_access(walk);
        } else if (walk.status == PageWalkStatus::ReadPte) {
            mmu->accept_page_walk_pte(walk, response.payload.data);
        } else if (walk.status == PageWalkStatus::WritePte) {
            Mmu::accept_page_walk_write(walk);
        }
    }

    if (walk.status == PageWalkStatus::Complete) {
        active_context().pending_htval = 0;
        active_context().pending_htinst = 0;
        const PageWalkResult result{
            .physical_address = walk.physical_address, .pte = walk.pte, .pbmt = walk.pbmt};
        timed_walk.reset();
        return std::expected<PageWalkResult, simrv::xlen::TrapCause>{result};
    }
    if (walk.status == PageWalkStatus::Fault) {
        const simrv::xlen::TrapCause fault = walk.fault;
        active_context().pending_htval =
            is_guest_page_fault(fault) ? walk.guest_fault_address.raw() >> 2U : 0;
        active_context().pending_htinst =
            is_guest_page_fault(fault) && walk.implicit_vs_stage_page_table_fault ? 0x3000 : 0;
        timed_walk.reset();
        return std::expected<PageWalkResult, simrv::xlen::TrapCause>{std::unexpected(fault)};
    }

    simrv::memory::TlChannelA request{};
    request.opcode = walk.status == PageWalkStatus::ReadPte ? simrv::memory::TlOpcodeA::Get
                                                            : simrv::memory::TlOpcodeA::LogicalData;
    request.size = walk.pte_size == 4 ? 2 : 3;
    request.source = timed_walk.source;
    request.hart = hart_id();
    request.address = walk.pte_address;
    request.data = walk.status == PageWalkStatus::WritePte ? walk.pte_update_mask : walk.pte;
    if (!machine.memory_.system_bus().send_request(request)) {
        ca_state.waiting_for_interconnect = false;
        Mmu::fail_page_walk_access(walk);
        const auto fault = walk.fault;
        timed_walk.reset();
        return std::expected<PageWalkResult, simrv::xlen::TrapCause>{std::unexpected(fault)};
    }
    timed_walk.request_pending = true;
    ca_state.waiting_for_interconnect = true;
    return std::nullopt;
}

void CPU::fetch_read_instruction_word(Machine& machine) {
    std::shared_lock<std::shared_mutex> memory_read_lock;
    if (machine.is_smp_enabled() && machine.runtime_profile.is_instruction_mode()) {
        memory_read_lock = std::shared_lock(machine.instruction_memory_mutex());
    }
    auto& ctx = active_context();
    if (ctx.pending_exception.has_value()) {
        return;
    }

    if (machine.runtime_profile.is_instruction_mode()) {
        if (simrv::compiler::likely(ctx.padr2 == ctx.padr1 + 2 &&
                                    machine.ram_view().contains(ctx.padr1, sizeof(uint32_t)))) {
            uint32_t val = 0;
            std::memcpy(&val, machine.ram_view().unchecked_ptr(ctx.padr1), 4);
            if ((val & 0x3) != 0x3) {
                ctx.ir_org = val & 0xFFFF;
            } else {
                ctx.ir_org = val;
            }
            return;
        }
        if (machine.ram_view().contains(ctx.padr1, sizeof(uint16_t))) {
            uint16_t lo = 0;
            std::memcpy(&lo, machine.ram_view().unchecked_ptr(ctx.padr1), sizeof(lo));
            if ((lo & 0x3U) != 0x3U) {
                ctx.ir_org = lo;
                return;
            }
            if (machine.ram_view().contains(ctx.padr2, sizeof(uint16_t))) {
                uint16_t hi = 0;
                std::memcpy(&hi, machine.ram_view().unchecked_ptr(ctx.padr2), sizeof(hi));
                ctx.ir_org = (static_cast<uint32_t>(hi) << 16) | lo;
                return;
            }
        }
    }

    if (simrv::compiler::likely(machine.memory_geometry().contains(ctx.padr1, sizeof(uint16_t)) &&
                                machine.memory_geometry().contains(ctx.padr2, sizeof(uint16_t)))) {
        const simrv::xlen::PhysAddr line_base =
            ctx.padr1 & ~(static_cast<simrv::xlen::Address>(icache.line_mask()));
        const bool refill_in_progress = machine.runtime_profile.is_cycle_mode() &&
                                        ca_state.instruction_fill.active &&
                                        ca_state.instruction_fill.line_base == line_base;
        if (machine.runtime_profile.is_cycle_mode() && ca_state.instruction_prefetch.active &&
            ca_state.instruction_prefetch.request_pending) {
            simrv::memory::Bus::TimedResponse pf_timed{};
            if (machine.memory_.system_bus().try_get_timed_response(
                    ca_state.instruction_prefetch.source, pf_timed)) {
                ca_state.instruction_prefetch.request_pending = false;
                ca_state.instruction_prefetch.reset();
            }
        }

        auto trigger_prefetch = [&](simrv::xlen::PhysAddr base) {
            if (machine.runtime_profile.is_cycle_mode() &&
                pipeline_sim.config.enable_instruction_prefetch &&
                !ca_state.instruction_fill.active && !ca_state.instruction_prefetch.active) {
                const simrv::xlen::PhysAddr next_line = base + icache.line_bytes();
                if (machine.memory_geometry().contains(next_line, icache.line_bytes()) &&
                    icache.line_state(next_line) == simrv::memory::MesiState::Invalid) {
                    simrv::memory::TlChannelA pf_req{};
                    pf_req.opcode = simrv::memory::TlOpcodeA::Intent;
                    pf_req.intent = simrv::memory::TlIntent::PrefetchRead;
                    pf_req.size = simrv::memory::kTlBeatSize;
                    pf_req.hart = hart_id();
                    pf_req.source = simrv::memory::make_tl_source(
                        pf_req.hart, simrv::memory::TlPort::Instruction);
                    pf_req.address = next_line;
                    pf_req.mask =
                        simrv::memory::TlChannelA::compute_mask(pf_req.size, pf_req.address);
                    if (machine.memory_.system_bus().send_request(pf_req)) {
                        ca_state.instruction_prefetch.active = true;
                        ca_state.instruction_prefetch.request_pending = true;
                        ca_state.instruction_prefetch.line_base = next_line;
                        ca_state.instruction_prefetch.source = pf_req.source;
                    }
                }
            }
        };

        const bool single_line =
            (ctx.padr2 == ctx.padr1 + 2) &&
            ((ctx.padr1.raw() & icache.line_mask()) <= (icache.line_bytes() - 4u));
        if (single_line) {
            if (!machine.memory_.system_bus().has_coherence() &&
                !machine.runtime_profile.is_cycle_mode()) {
                const auto fetch_halfword =
                    [&](simrv::xlen::PhysAddr address,
                        simrv::xlen::VirtAddr vaddr) -> std::optional<uint16_t> {
                    if (machine.ram_view().contains(address, sizeof(uint16_t))) {
                        uint16_t halfword = 0;
                        std::memcpy(&halfword, machine.ram_view().unchecked_ptr(address),
                                    sizeof(halfword));
                        return halfword;
                    }
                    simrv::memory::TlChannelA half_req{};
                    half_req.opcode = simrv::memory::TlOpcodeA::Get;
                    half_req.size = static_cast<uint8_t>(Funct3::Lhu) & 0x3;
                    half_req.hart = hart_id();
                    half_req.source = simrv::memory::make_tl_source(
                        half_req.hart, simrv::memory::TlPort::Instruction);
                    half_req.address = address;
                    half_req.mask =
                        simrv::memory::TlChannelA::compute_mask(half_req.size, half_req.address);
                    if (!machine.memory_.system_bus().send_request(half_req)) {
                        ctx.pending_exception = ExceptionCode::FaultFetch;
                        ctx.pending_tval = vaddr.raw();
                        return std::nullopt;
                    }
                    simrv::memory::TlChannelD half_resp{};
                    if (!machine.memory_.system_bus().get_response(half_req.source, half_resp) ||
                        half_resp.failed()) {
                        ctx.pending_exception = ExceptionCode::FaultFetch;
                        ctx.pending_tval = vaddr.raw();
                        return std::nullopt;
                    }
                    return static_cast<uint16_t>(half_resp.data);
                };
                const auto lo = fetch_halfword(ctx.padr1, state_.pc);
                if (!lo) return;
                if ((*lo & 0x3) != 0x3) {
                    ctx.ir_org = *lo;
                    return;
                }
                const auto hi = fetch_halfword(ctx.padr2, state_.pc + 2);
                if (!hi) return;
                ctx.ir_org = (static_cast<uint32_t>(*hi) << 16) | *lo;
                return;
            }
            uint32_t w_data = 0;
            if (!refill_in_progress) {
                const auto misses_before = icache.miss_count();
                if (icache.read(state_.pc, ctx.padr1, w_data)) {
                    trigger_prefetch(line_base);
                    if ((w_data & 0x3) != 0x3) {
                        ctx.ir_org = w_data & 0xFFFF;
                    } else {
                        ctx.ir_org = w_data;
                    }
                    return;
                }
                if (icache.miss_count() != misses_before)
                    record_hpm_event(HpmEvent::ICacheMiss, icache.miss_count() - misses_before);
            }

            if (machine.runtime_profile.is_cycle_mode()) {
                static_assert(simrv::cache::ICache::kLineBytes ==
                              pipeline::InstructionFillState::kLineBytes);
                auto& fill = ca_state.instruction_fill;
                if (fill.active && fill.line_base != line_base) fill.reset();
                if (!fill.active) {
                    fill.active = true;
                    fill.line_base = line_base;
                    fill.source = simrv::memory::make_tl_source(hart_id(),
                                                                simrv::memory::TlPort::Instruction);
                }

                if (fill.request_pending) {
                    simrv::memory::Bus::TimedResponse timed{};
                    if (!machine.memory_.system_bus().try_get_timed_response(fill.source, timed)) {
                        ca_state.waiting_for_interconnect = true;
                        return;
                    }
                    fill.request_pending = false;
                    if (timed.payload.failed() || !timed.has_line_data) {
                        ctx.pending_exception = ExceptionCode::FaultFetch;
                        ctx.pending_tval = state_.pc.raw();
                        fill.reset();
                        return;
                    }
                    const auto fill_state = machine.memory_.system_bus().has_coherence()
                                                ? simrv::memory::mesi_for(timed.payload.cap)
                                                : simrv::memory::MesiState::Exclusive;
                    const simrv::xlen::VirtAddr line_vaddr{
                        state_.pc.raw() & ~static_cast<simrv::xlen::Address>(icache.line_mask())};
                    icache.insert(line_vaddr, line_base, timed.line_data.data(), fill_state);
                    release_instruction_eviction(machine, *this);
                    machine.memory_.system_bus().grant_ack(
                        simrv::memory::TlChannelE{.sink = timed.payload.sink});
                    fill.reset();
                    trigger_prefetch(line_base);

                    const auto byte_offset = static_cast<size_t>(ctx.padr1.raw() - line_base.raw());
                    std::memcpy(&w_data, timed.line_data.data() + byte_offset, sizeof(w_data));
                    if ((w_data & 0x3) != 0x3) {
                        ctx.ir_org = w_data & 0xFFFF;
                    } else {
                        ctx.ir_org = w_data;
                    }
                    return;
                }

                simrv::memory::TlChannelA req{};
                req.opcode = machine.memory_.system_bus().has_coherence()
                                 ? simrv::memory::TlOpcodeA::AcquireBlock
                                 : simrv::memory::TlOpcodeA::Get;
                req.grow = simrv::memory::TlGrow::NtoB;
                req.size = static_cast<uint8_t>(icache.line_shift());
                req.hart = hart_id();
                req.source = fill.source;
                req.address = line_base;
                req.mask = simrv::memory::TlChannelA::compute_mask(req.size, req.address);
                if (!machine.memory_.system_bus().send_request(req)) {
                    ca_state.waiting_for_interconnect = false;
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = state_.pc.raw();
                    fill.reset();
                    return;
                }
                fill.request_pending = true;
                ca_state.waiting_for_interconnect = true;
                return;
            }

            std::array<simrv::xlen::Byte, simrv::cache::ICache::kLineBytes> line_data{};
            simrv::memory::TlChannelA req{};
            req.opcode = simrv::memory::TlOpcodeA::AcquireBlock;
            req.grow = simrv::memory::TlGrow::NtoB;
            req.size = simrv::memory::kTlBlockSize;
            req.hart = hart_id();
            req.source =
                simrv::memory::make_tl_source(req.hart, simrv::memory::TlPort::Instruction);
            req.address = line_base;
            req.mask = simrv::memory::TlChannelA::compute_mask(req.size, req.address);
            simrv::memory::TlChannelD resp{};
            if (!machine.memory_.system_bus().acquire_block(req, resp, line_data) ||
                resp.failed()) {
                ctx.pending_exception = ExceptionCode::FaultFetch;
                ctx.pending_tval = state_.pc.raw();
                return;
            }
            const simrv::xlen::VirtAddr line_vaddr{
                state_.pc.raw() & ~static_cast<simrv::xlen::Address>(icache.line_mask())};
            icache.insert(line_vaddr, line_base, line_data.data(),
                          simrv::memory::mesi_for(resp.cap));
            release_instruction_eviction(machine, *this);
            machine.memory_.system_bus().grant_ack(simrv::memory::TlChannelE{.sink = resp.sink});
            const auto byte_offset = static_cast<size_t>(ctx.padr1.raw() - line_base.raw());
            std::memcpy(&w_data, line_data.data() + byte_offset, sizeof(w_data));
            if ((w_data & 0x3) != 0x3) {
                ctx.ir_org = w_data & 0xFFFF;
            } else {
                ctx.ir_org = w_data;
            }
            return;
        }

        auto fetch_halfword = [&](simrv::xlen::PhysAddr paddr,
                                  simrv::xlen::VirtAddr vaddr) -> std::optional<uint16_t> {
            uint16_t h_data = 0;
            if (!machine.memory_.system_bus().has_coherence() &&
                !machine.runtime_profile.is_cycle_mode()) {
                if (machine.ram_view().contains(paddr, sizeof(uint16_t))) {
                    std::memcpy(&h_data, machine.ram_view().unchecked_ptr(paddr), sizeof(h_data));
                    return h_data;
                }
                simrv::memory::TlChannelA req{};
                req.opcode = simrv::memory::TlOpcodeA::Get;
                req.size = static_cast<uint8_t>(Funct3::Lhu) & 0x3;
                req.hart = hart_id();
                req.source =
                    simrv::memory::make_tl_source(req.hart, simrv::memory::TlPort::Instruction);
                req.address = paddr;
                req.mask = simrv::memory::TlChannelA::compute_mask(req.size, req.address);
                if (!machine.memory_.system_bus().send_request(req)) {
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = vaddr.raw();
                    return std::nullopt;
                }
                simrv::memory::TlChannelD resp{};
                if (!machine.memory_.system_bus().get_response(req.source, resp) || resp.failed()) {
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = vaddr.raw();
                    return std::nullopt;
                }
                return static_cast<uint16_t>(resp.data);
            }
            const simrv::xlen::PhysAddr h_line_base =
                paddr & ~(static_cast<simrv::xlen::Address>(icache.line_mask()));
            const bool h_refill_in_progress = machine.runtime_profile.is_cycle_mode() &&
                                              ca_state.instruction_fill.active &&
                                              ca_state.instruction_fill.line_base == h_line_base;

            if (!h_refill_in_progress) {
                const auto misses_before = icache.miss_count();
                if (icache.read16(vaddr, paddr, h_data)) {
                    trigger_prefetch(h_line_base);
                    return h_data;
                }
                if (icache.miss_count() != misses_before)
                    record_hpm_event(HpmEvent::ICacheMiss, icache.miss_count() - misses_before);
            }

            std::array<simrv::xlen::Byte, simrv::cache::ICache::kLineBytes> line_data{};
            if (machine.runtime_profile.is_cycle_mode()) {
                static_assert(simrv::cache::ICache::kLineBytes ==
                              pipeline::InstructionFillState::kLineBytes);
                auto& fill = ca_state.instruction_fill;
                if (fill.active && fill.line_base != h_line_base) fill.reset();
                if (!fill.active) {
                    fill.active = true;
                    fill.line_base = h_line_base;
                    fill.source = simrv::memory::make_tl_source(hart_id(),
                                                                simrv::memory::TlPort::Instruction);
                }

                if (fill.request_pending) {
                    simrv::memory::Bus::TimedResponse timed{};
                    if (!machine.memory_.system_bus().try_get_timed_response(fill.source, timed)) {
                        ca_state.waiting_for_interconnect = true;
                        return std::nullopt;
                    }
                    fill.request_pending = false;
                    if (timed.payload.failed() || !timed.has_line_data) {
                        ctx.pending_exception = ExceptionCode::FaultFetch;
                        ctx.pending_tval = vaddr.raw();
                        fill.reset();
                        return std::nullopt;
                    }
                    const auto fill_state = machine.memory_.system_bus().has_coherence()
                                                ? simrv::memory::mesi_for(timed.payload.cap)
                                                : simrv::memory::MesiState::Exclusive;
                    const simrv::xlen::VirtAddr h_line_vaddr{
                        vaddr.raw() & ~static_cast<simrv::xlen::Address>(icache.line_mask())};
                    icache.insert(h_line_vaddr, h_line_base, timed.line_data.data(), fill_state);
                    release_instruction_eviction(machine, *this);
                    machine.memory_.system_bus().grant_ack(
                        simrv::memory::TlChannelE{.sink = timed.payload.sink});
                    fill.reset();
                    trigger_prefetch(h_line_base);

                    const auto byte_offset = static_cast<size_t>(paddr.raw() - h_line_base.raw());
                    std::memcpy(&h_data, timed.line_data.data() + byte_offset, sizeof(h_data));
                    return h_data;
                }

                simrv::memory::TlChannelA req{};
                req.opcode = machine.memory_.system_bus().has_coherence()
                                 ? simrv::memory::TlOpcodeA::AcquireBlock
                                 : simrv::memory::TlOpcodeA::Get;
                req.grow = simrv::memory::TlGrow::NtoB;
                req.size = static_cast<uint8_t>(icache.line_shift());
                req.hart = hart_id();
                req.source = fill.source;
                req.address = h_line_base;
                req.mask = simrv::memory::TlChannelA::compute_mask(req.size, req.address);
                if (!machine.memory_.system_bus().send_request(req)) {
                    ca_state.waiting_for_interconnect = false;
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = vaddr.raw();
                    fill.reset();
                    return std::nullopt;
                }
                fill.request_pending = true;
                ca_state.waiting_for_interconnect = true;
                return std::nullopt;
            }

            simrv::memory::TlChannelA req{};
            req.opcode = simrv::memory::TlOpcodeA::AcquireBlock;
            req.grow = simrv::memory::TlGrow::NtoB;
            req.size = simrv::memory::kTlBlockSize;
            req.hart = hart_id();
            req.source =
                simrv::memory::make_tl_source(req.hart, simrv::memory::TlPort::Instruction);
            req.address = h_line_base;
            req.mask = simrv::memory::TlChannelA::compute_mask(req.size, req.address);
            simrv::memory::TlChannelD resp{};
            if (!machine.memory_.system_bus().acquire_block(req, resp, line_data) ||
                resp.failed()) {
                ctx.pending_exception = ExceptionCode::FaultFetch;
                ctx.pending_tval = vaddr.raw();
                return std::nullopt;
            }
            const simrv::xlen::VirtAddr h_line_vaddr{
                vaddr.raw() & ~static_cast<simrv::xlen::Address>(icache.line_mask())};
            icache.insert(h_line_vaddr, h_line_base, line_data.data(),
                          simrv::memory::mesi_for(resp.cap));
            release_instruction_eviction(machine, *this);
            machine.memory_.system_bus().grant_ack(simrv::memory::TlChannelE{.sink = resp.sink});
            const auto byte_offset = static_cast<size_t>(paddr.raw() - h_line_base.raw());
            std::memcpy(&h_data, line_data.data() + byte_offset, sizeof(h_data));
            return h_data;
        };

        const auto h1 = fetch_halfword(ctx.padr1, state_.pc);
        if (!h1.has_value()) {
            return;
        }
        if ((*h1 & 0x3) != 0x3) {
            ctx.ir_org = *h1;
        } else {
            const auto h2 = fetch_halfword(ctx.padr2, state_.pc + 2);
            if (!h2.has_value()) {
                return;
            }
            ctx.ir_org = (static_cast<uint32_t>(*h2) << 16) | *h1;
        }
    } else {
        simrv::xlen::Word ir_l = 0;
        simrv::xlen::Word ir_h = 0;

        simrv::memory::TlChannelA req_l{};
        req_l.opcode = simrv::memory::TlOpcodeA::Get;
        req_l.size = static_cast<uint8_t>(Funct3::Lhu) & 0x3;
        req_l.hart = hart_id();
        req_l.source =
            simrv::memory::make_tl_source(req_l.hart, simrv::memory::TlPort::Instruction);
        req_l.address = ctx.padr1;
        if (!machine.memory_.system_bus().send_request(req_l)) {
            ca_state.waiting_for_interconnect = false;
            ctx.pending_exception = ExceptionCode::FaultFetch;
            ctx.pending_tval = state_.pc.raw();
            return;
        }
        simrv::memory::TlChannelD resp_l{};
        if (!machine.memory_.system_bus().get_response(req_l.source, resp_l) || resp_l.failed()) {
            ctx.pending_exception = ExceptionCode::FaultFetch;
            ctx.pending_tval = state_.pc.raw();
            return;
        }
        ir_l = resp_l.data;

        simrv::pipeline::Decoder dec_temp(ir_l);
        if (!dec_temp.is_compressed()) {
            const bool translation_enabled = fetch_translation_enabled(state_);
            if (translation_enabled && ctx.padr2 == simrv::xlen::kWordAllOnes) {
                fetch_resolve_page_walk(machine, 2);
            }

            if (!ctx.pending_exception.has_value()) {
                simrv::memory::TlChannelA req_h{};
                req_h.opcode = simrv::memory::TlOpcodeA::Get;
                req_h.size = static_cast<uint8_t>(Funct3::Lhu) & 0x3;
                req_h.hart = hart_id();
                req_h.source =
                    simrv::memory::make_tl_source(req_h.hart, simrv::memory::TlPort::Instruction);
                req_h.address = ctx.padr2;
                if (!machine.memory_.system_bus().send_request(req_h)) {
                    ca_state.waiting_for_interconnect = false;
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = (state_.pc + 2).raw();
                    return;
                }
                simrv::memory::TlChannelD resp_h{};
                if (!machine.memory_.system_bus().get_response(req_h.source, resp_h) ||
                    resp_h.failed()) {
                    ctx.pending_exception = ExceptionCode::FaultFetch;
                    ctx.pending_tval = (state_.pc + 2).raw();
                    return;
                }
                ir_h = resp_h.data;
            }
        }

        ctx.ir_org = (ir_h << 16) | (ir_l & 0xFFFF);
    }
}

void CPU::decode_and_normalize_instruction(Machine& machine) {
    auto& ctx = active_context();
    if (simrv::compiler::unlikely(ctx.pending_exception.has_value())) {
        ctx.ir = isa::kNop32;
        return;
    }

    // Instruction fetch shortcuts can read DRAM without going through MemoryAccess. Apply
    // execute permissions here for both the physical and translated fetch paths before the
    // instruction is decoded or admitted to the decode cache.
    if (simrv::compiler::unlikely(!core::pmp::check_access(
            state_, ctx.padr1, sizeof(uint16_t), core::PmpAccessType::Execute, state_.priv))) {
        ctx.pending_exception = ExceptionCode::FaultFetch;
        ctx.pending_tval = state_.pc.raw();
        ctx.ir = isa::kNop32;
        return;
    }
    if (simrv::compiler::unlikely((ctx.ir_org & 0x3u) == 0x3u &&
                                  !core::pmp::check_access(state_, ctx.padr2, sizeof(uint16_t),
                                                           core::PmpAccessType::Execute,
                                                           state_.priv))) {
        ctx.pending_exception = ExceptionCode::FaultFetch;
        ctx.pending_tval = state_.pc.raw();
        ctx.ir = isa::kNop32;
        return;
    }

    simrv::pipeline::Decoder dec_org(ctx.ir_org);
    bool const w_compressed = dec_org.is_compressed();
    auto effective_extensions = state_.enabled_extensions;
    if (cpu_model_config.has_isa_extension("zkn")) {
        add_extension_to_set(effective_extensions, "zkn");
    }
    isa::OperationId op_id = isa::ILLEGAL;
    simrv::xlen::Instruction w_ir_tmp = ctx.ir_org;
    if (w_compressed && ((ctx.ir_org & 0xE003U) == 0xA002U) &&
        (effective_extensions.has(isa::MultiLetterExtension::Zcmp) ||
         effective_extensions.has(isa::MultiLetterExtension::Zcmt))) {
        op_id = simrv::pipeline::decode_compressed_op(static_cast<uint16_t>(ctx.ir_org & 0xFFFFU));
    } else {
        if (w_compressed && state_.zicfiss_enabled_in_current_mode() &&
            ((ctx.ir_org & 0xFFFFU) == 0x6081U || (ctx.ir_org & 0xFFFFU) == 0x6281U)) {
            w_ir_tmp = ((ctx.ir_org & 0xFFFFU) == 0x6081U) ? 0xCE104073U : 0xCDC2C073U;
        } else {
            w_ir_tmp = w_compressed ? simrv::pipeline::decompressInstruction(
                                          ctx.ir_org, state_.current_xlen() == 64)
                                    : ctx.ir_org;
        }
        op_id = simrv::pipeline::decoder(w_ir_tmp);
    }
    bool is_valid = instruction_enabled(state_.misa, effective_extensions, op_id, w_compressed);
    if (is_valid && misa_has_extension(state_.misa, isa::IsaExtension::E) &&
        state_.regs.xlen == 32) {
        const auto decoded = simrv::pipeline::Decoder(w_ir_tmp);
        const auto traits = simrv::pipeline::operation::make_dependency_traits(
            op_id, decoded.opcode(), decoded.rd(), (w_ir_tmp >> 27) & 0x1Fu);
        if (!rv32e_register_operands_valid(traits.writes_int, decoded.rd(), traits.reads_rs1_int,
                                           decoded.rs1(), traits.reads_rs2_int, decoded.rs2())) {
            is_valid = false;
        } else if (effective_extensions.has(isa::MultiLetterExtension::Zfinx) &&
                   !misa_has_extension(state_.misa, isa::IsaExtension::F) &&
                   !misa_has_extension(state_.misa, isa::IsaExtension::D)) {
            const auto rs3_reg = static_cast<simrv::xlen::RegId>((w_ir_tmp >> 27U) & 0x1FU);
            if (!rv32e_register_operands_valid(traits.writes_fp, decoded.rd(), traits.reads_rs1_fp,
                                               decoded.rs1(), traits.reads_rs2_fp, decoded.rs2()) ||
                (traits.reads_rs3_fp && !rv32e_register_is_valid(rs3_reg))) {
                is_valid = false;
            }
        }
    }
    if (simrv::compiler::unlikely(op_id == isa::ILLEGAL)) {
        if (!machine.tui_enabled()) {
            simrv::log::debug("[DECODER] Illegal instruction: PC=0x{:x}, HEX=0x{:x}",
                              state_.pc.raw(), w_ir_tmp);
        }
        is_valid = false;
    }

    if (is_valid && state_.regs.xlen == 32 && requires_rv64(op_id)) {
        is_valid = false;
    }

    if (is_valid && state_.regs.xlen == 32) {
        if (op_id == OperationId::SLLI || op_id == OperationId::SRLI ||
            op_id == OperationId::SRAI) {
            if ((funct7_of(w_ir_tmp) & 0x01) != 0) {
                is_valid = false;
            }
        }
    }

    if (is_valid) {
        const auto op = opcode_of(w_ir_tmp);
        if (op == Opcode::Amo) {
            const auto f3 = std::to_underlying(funct3_of(w_ir_tmp));
            if (state_.regs.xlen == 32) {
                if (f3 > 3) {
                    is_valid = false;
                } else if (f3 == 3) {
                    const auto rd_idx = (w_ir_tmp >> 7U) & 0x1FU;
                    const auto rs2_idx = (w_ir_tmp >> 20U) & 0x1FU;
                    if (op_id != isa::OperationId::AMOCAS_D || (rd_idx & 1U) != 0U ||
                        (rs2_idx & 1U) != 0U) {
                        is_valid = false;
                    }
                }
            } else {
                if (f3 > 4) {
                    is_valid = false;
                }
            }
        }
    }

    if (is_valid) {
        const auto op = opcode_of(w_ir_tmp);
        const bool is_vector = isa::is_vector_op(op_id);
        const bool is_fp_op =
            !is_vector && ((op == Opcode::LoadFp) || (op == Opcode::StoreFp) ||
                           (op == Opcode::OpFp) || (op == Opcode::MAdd) || (op == Opcode::MSub) ||
                           (op == Opcode::NMAdd) || (op == Opcode::NMSub));
        if (is_vector) {
            if (simrv::compiler::unlikely(!state_.extension_state_enabled(MstatusBit::Vs))) {
                if (!machine.tui_enabled()) {
                    simrv::log::debug("[DECODER] Vector state disabled at PC=0x{:x}",
                                      state_.pc.raw());
                }
                is_valid = false;
            }
        } else if (is_fp_op) {
            const bool zfinx_active = effective_extensions.has(isa::MultiLetterExtension::Zfinx) &&
                                      !misa_has_extension(state_.misa, isa::IsaExtension::F) &&
                                      !misa_has_extension(state_.misa, isa::IsaExtension::D);
            if (!zfinx_active &&
                simrv::compiler::unlikely(!state_.extension_state_enabled(MstatusBit::Fs))) {
                is_valid = false;
            }
        }
    }

    if (simrv::compiler::likely(is_valid)) {
        ctx.ir = w_ir_tmp;
        ctx.op_id = op_id;
        ctx.cinsn = w_compressed ? 1U : 0U;

        pipeline::operation::unpack_instruction(ctx, w_ir_tmp, op_id);
    } else {
        ctx.pending_exception = ExceptionCode::IllegalInstruction;
        ctx.pending_tval = ctx.ir_org;
        ctx.ir = isa::kNop32;
        ctx.op_id = isa::ILLEGAL;
        ctx.cinsn = w_compressed ? 1U : 0U;
        ctx.opcode = static_cast<Opcode>(0);
        ctx.rd = simrv::xlen::RegId::Zero;
        ctx.rs1 = simrv::xlen::RegId::Zero;
        ctx.rs2 = simrv::xlen::RegId::Zero;
        ctx.traits = {};
    }
}

void CPU::run_fetch_stage_baremetal(Machine& machine) {
    auto& ctx = active_context();
    // The bare-metal cycle path enters fetch directly instead of going through
    // CPU::fetch_stage.  Start each instruction with fresh memory-operation
    // latches, while leaving them intact across memory-stage retries.
    ctx.sc_reservation_checked = false;
    ctx.sc_reservation_succeeded = false;
    ctx.mem_paddr = simrv::xlen::PhysAddr{0};
    ctx.memory_load_complete = false;
    ctx.hypervisor_memory_access_fault = false;
    if (!check_fetch_alignment(state_, ctx)) return;
    ctx.cpc = state_.pc;

    if constexpr (simrv::xlen::kIsXLen64) {
        const simrv::xlen::Word address_mask =
            state_.regs.xlen == 32 ? 0xFFFFFFFFULL : simrv::xlen::kWordAllOnes;
        ctx.padr1 = simrv::xlen::PhysAddr{state_.pc.raw() & address_mask};
        ctx.padr2 = simrv::xlen::PhysAddr{(state_.pc + 2).raw() & address_mask};
    } else {
        ctx.padr1 = simrv::xlen::PhysAddr{state_.pc.raw()};
        ctx.padr2 = simrv::xlen::PhysAddr{(state_.pc + 2).raw()};
    }

    // Fast path: DRAM physical fetch - valid only before translation has been
    // used and when the current guest state does not need a G-stage walk.
    // The latch covers SATP use globally; the active-state check also catches
    // guest-only translation when VSATP is Bare.
    if (simrv::compiler::likely(machine.memory_geometry().contains(ctx.padr1, sizeof(uint16_t)) &&
                                !machine.s_mmu_ever_used && !fetch_translation_enabled(state_))) {
        const uint16_t h1 = simrv::memory::ram_read_fast(
            ctx.padr1, static_cast<simrv::xlen::Instruction>(Funct3::Lhu), machine.ram_view());
        if ((h1 & 0x3) != 0x3) {
            ctx.ir_org = h1;
        } else {
            if (simrv::compiler::unlikely(
                    !machine.memory_geometry().contains(ctx.padr2, sizeof(uint16_t)))) {
                ctx.pending_exception = ExceptionCode::FaultFetch;
                ctx.pending_tval = (state_.pc + 2).raw();
                ctx.ir = isa::kNop32;
                ctx.op_id = isa::ILLEGAL;
                return;
            }
            const uint16_t h2 = simrv::memory::ram_read_fast(
                ctx.padr2, static_cast<simrv::xlen::Instruction>(Funct3::Lhu), machine.ram_view());
            ctx.ir_org = (static_cast<uint32_t>(h2) << 16) | h1;
        }
    } else {
        // Slow path: MMU may be active.  Compute translation_enabled here (not
        // on every cycle in the fast path above).
        const bool split_page = ((state_.pc & ~simrv::memory::kPageMask) !=
                                 ((state_.pc + 2) & ~simrv::memory::kPageMask));
        const bool translation_enabled = fetch_translation_enabled(state_);

        fetch_address_translate(machine);

        if (simrv::compiler::unlikely(translation_enabled)) {
            fetch_resolve_page_walk(machine, 1);
            if (simrv::compiler::likely(!split_page)) {
                if (!ctx.pending_exception.has_value() && ctx.padr1 != simrv::xlen::kWordAllOnes) {
                    ctx.padr2 = ctx.padr1 + 2;
                }
            }
        }

        fetch_read_instruction_word(machine);
    }
    decode_and_normalize_instruction(machine);
}

}  // namespace simrv::core

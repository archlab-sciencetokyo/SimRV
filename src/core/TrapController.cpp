/**
 * @file TrapController.cpp
 * @brief RISC-V architectural trap vectoring, exception escalation, and privilege management.
 */
#include "simrv/core/TrapController.hpp"

#include <cstdint>
#include <string>

#include "simrv/CompilerHints.hpp"
#include "simrv/core/Cpu.hpp"
#include "simrv/core/CsrTypes.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/Sbi.hpp"
#include "simrv/core/TelemetrySink.hpp"
#include "simrv/core/Tracer.hpp"
#include "simrv/isa/Common.hpp"
#include "simrv/isa/Priv.hpp"
#include "simrv/xlen/ScalarTypes.hpp"

namespace simrv::core {

namespace {

[[nodiscard]] constexpr auto calculate_trap_target(simrv::xlen::CsrValue tvec,
                                                   simrv::xlen::TrapCause cause) noexcept
    -> simrv::xlen::VirtAddr {
    const simrv::xlen::Address tvec_base = tvec & ~simrv::xlen::Address{3};
    const simrv::xlen::Word tvec_mode = tvec & 3;
    if (tvec_mode == 1 && trap_is_interrupt(cause)) {
        return simrv::xlen::VirtAddr{tvec_base + 4 * trap_exception_code(cause)};
    }
    return simrv::xlen::VirtAddr{tvec_base};
}

auto trap_delegated_to_supervisor(const ArchState& state, simrv::xlen::TrapCause cause) -> bool {
    if (state.priv > kPrivSupervisor || !state.supervisor_mode_supported) {
        return false;
    }
    const auto cause_code = static_cast<simrv::xlen::CsrValue>(trap_exception_code(cause));
    if (trap_is_interrupt(cause) && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
        (cause_code == 2U || cause_code == 6U || cause_code == 10U)) {
        // VS-level interrupts are always delegated past M-mode to HS-mode.
        return true;
    }
    if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
        !trap_is_interrupt(cause) &&
        (cause_code == 10U || (cause_code >= 20U && cause_code <= 23U))) {
        // VS ecall, guest-page-fault, and virtual-instruction traps are routed to HS-mode.
        return true;
    }
    if (cause_code >= xlen::kXLenBits) return false;
    const simrv::xlen::CsrValue delegation =
        trap_is_interrupt(cause) ? state.mideleg : state.medeleg;
    return ((delegation >> cause_code) & 1U) != 0;
}

auto trap_delegated_to_virtual_supervisor(const ArchState& state, simrv::xlen::TrapCause cause)
    -> bool {
    if (!state.virt || !isa::misa_has_extension(state.misa, isa::IsaExtension::H)) return false;
    const auto cause_code = static_cast<simrv::xlen::CsrValue>(trap_exception_code(cause));
    if (!trap_is_interrupt(cause) &&
        (cause_code == 10U || (cause_code >= 20U && cause_code <= 23U))) {
        return false;
    }
    const simrv::xlen::CsrValue delegation =
        trap_is_interrupt(cause) ? state.hideleg : state.hedeleg;
    return cause_code < xlen::kXLenBits && ((delegation >> cause_code) & 1U) != 0;
}

void stack_trap_interrupt_state(ArchState& state, MstatusBit interrupt_enable,
                                MstatusBit previous_interrupt_enable) {
    if ((state.mstatus & interrupt_enable) != 0) {
        state.mstatus |= previous_interrupt_enable;
    } else {
        state.mstatus &= ~static_cast<simrv::xlen::CsrValue>(previous_interrupt_enable);
    }
    state.mstatus &= ~static_cast<simrv::xlen::CsrValue>(interrupt_enable);
}

void restore_trap_interrupt_state(simrv::xlen::CsrValue& mstatus, MstatusBit interrupt_enable,
                                  MstatusBit previous_interrupt_enable) {
    if ((mstatus & previous_interrupt_enable) != 0) {
        mstatus |= interrupt_enable;
    } else {
        mstatus &= ~static_cast<simrv::xlen::CsrValue>(interrupt_enable);
    }
    mstatus |= previous_interrupt_enable;
}

auto sign_extend_return_pc(const ArchState& state, simrv::xlen::VirtAddr pc) noexcept
    -> simrv::xlen::VirtAddr {
    if (state.regs.xlen == 32) {
        return simrv::xlen::VirtAddr{static_cast<simrv::xlen::Register>(
            static_cast<int64_t>(static_cast<int32_t>(pc.raw())))};
    }
    return pc;
}

[[nodiscard]] constexpr auto is_implemented_supervisor_csr(uint16_t address) noexcept -> bool {
    switch (address) {
        case csr_addr(Csr::Sstatus):
        case csr_addr(Csr::Sie):
        case csr_addr(Csr::Stvec):
        case csr_addr(Csr::Scounteren):
        case csr_addr(Csr::Sscratch):
        case csr_addr(Csr::Sepc):
        case csr_addr(Csr::Scause):
        case csr_addr(Csr::Stval):
        case csr_addr(Csr::Sip):
        case csr_addr(Csr::Satp):
        case csr_addr(Csr::Senvcfg):
        case csr_addr(Csr::Stimecmp):
        case csr_addr(Csr::Siselect):
        case csr_addr(Csr::Sireg):
        case csr_addr(Csr::Sireg2):
        case csr_addr(Csr::Sireg3):
        case csr_addr(Csr::Sireg4):
        case csr_addr(Csr::Sireg5):
        case csr_addr(Csr::Sireg6):
        case csr_addr(Csr::Sstateen0):
        case csr_addr(Csr::Sstateen1):
        case csr_addr(Csr::Sstateen2):
        case csr_addr(Csr::Sstateen3):
        case csr_addr(Csr::Scountovf):
            return true;
        default:
            return false;
    }
}

auto trap_value_is_guest_virtual_address(simrv::xlen::TrapCause cause) -> bool {
    if (trap_is_interrupt(cause)) return false;
    switch (to_exception_code(cause)) {
        case isa::ExceptionCode::MisalignedFetch:
        case isa::ExceptionCode::FaultFetch:
        case isa::ExceptionCode::Breakpoint:
        case isa::ExceptionCode::MisalignedLoad:
        case isa::ExceptionCode::FaultLoad:
        case isa::ExceptionCode::MisalignedStore:
        case isa::ExceptionCode::FaultStore:
        case isa::ExceptionCode::FetchPageFault:
        case isa::ExceptionCode::LoadPageFault:
        case isa::ExceptionCode::StorePageFault:
        case isa::ExceptionCode::GuestInstructionPageFault:
        case isa::ExceptionCode::GuestLoadPageFault:
        case isa::ExceptionCode::GuestStorePageFault:
            return true;
        default:
            return false;
    }
}

}  // namespace

auto trap_cause_name(simrv::xlen::TrapCause cause) -> std::string {
    const bool is_interrupt = trap_is_interrupt(cause);
    const auto code = to_exception_code(cause);
    const uint64_t numeric_code = trap_exception_code(cause);
    if (is_interrupt) {
        const auto irq = to_interrupt_code(cause);
        switch (irq) {
            case InterruptCode::SupervisorSoftware:
                return "Supervisor software interrupt";
            case InterruptCode::VirtualSupervisorSoftware:
                return "Virtual supervisor software interrupt";
            case InterruptCode::MachineSoftware:
                return "Machine software interrupt";
            case InterruptCode::SupervisorTimer:
                return "Supervisor timer interrupt";
            case InterruptCode::VirtualSupervisorTimer:
                return "Virtual supervisor timer interrupt";
            case InterruptCode::MachineTimer:
                return "Machine timer interrupt";
            case InterruptCode::SupervisorExternal:
                return "Supervisor external interrupt";
            case InterruptCode::VirtualSupervisorExternal:
                return "Virtual supervisor external interrupt";
            case InterruptCode::MachineExternal:
                return "Machine external interrupt";
            case InterruptCode::SupervisorGuestExternal:
                return "Supervisor guest external interrupt";
            case InterruptCode::CounterOverflow:
                return "Counter overflow interrupt";
            default:
                return "Unknown interrupt " + std::to_string(numeric_code);
        }
    } else {
        switch (code) {
            case ExceptionCode::MisalignedFetch:
                return "Instruction address misaligned";
            case ExceptionCode::FaultFetch:
                return "Instruction access fault";
            case ExceptionCode::IllegalInstruction:
                return "Illegal instruction";
            case ExceptionCode::VirtualInstruction:
                return "Virtual instruction";
            case ExceptionCode::Breakpoint:
                return "Breakpoint";
            case ExceptionCode::MisalignedLoad:
                return "Load address misaligned";
            case ExceptionCode::FaultLoad:
                return "Load access fault";
            case ExceptionCode::MisalignedStore:
                return "Store/AMO address misaligned";
            case ExceptionCode::FaultStore:
                return "Store/AMO access fault";
            case ExceptionCode::UserEcall:
                return "Environment call from U-mode";
            case ExceptionCode::SupervisorEcall:
                return "Environment call from S-mode";
            case ExceptionCode::MachineEcall:
                return "Environment call from M-mode";
            case ExceptionCode::FetchPageFault:
                return "Instruction page fault";
            case ExceptionCode::GuestInstructionPageFault:
                return "Guest instruction page fault";
            case ExceptionCode::LoadPageFault:
                return "Load page fault";
            case ExceptionCode::GuestLoadPageFault:
                return "Guest load page fault";
            case ExceptionCode::StorePageFault:
                return "Store/AMO page fault";
            case ExceptionCode::GuestStorePageFault:
                return "Guest store/AMO page fault";
            case ExceptionCode::SoftwareCheck:
                return "Software check / pointer checking";
            case ExceptionCode::HardwareError:
                return "Hardware error";
            case ExceptionCode::DoubleTrap:
                return "Double trap";
            default:
                return "Unknown exception " + std::to_string(numeric_code);
        }
    }
}

auto TrapController::predict_mret(const ArchState& state) noexcept -> TrapReturnState {
    TrapReturnState ret{};
    simrv::xlen::CsrValue mstatus = state.mstatus;
    const simrv::xlen::PrivilegeLevel target_priv = mstatus_mpp(mstatus);
    const bool has_h = isa::misa_has_extension(state.misa, isa::IsaExtension::H);
    const bool return_to_guest =
        has_h && target_priv < kPrivMachine && (mstatus & MstatusBit::Mpv) != 0;

    restore_trap_interrupt_state(mstatus, MstatusBit::Mie, MstatusBit::Mpie);
    // xRET resets xPP to the least-privileged supported mode.
    const bool has_u = state.user_mode_supported;
    mstatus = mstatus_with_mpp(mstatus, mstatus_mpp_after_xret(has_u));
    mstatus &= ~MstatusBit::Mpv;

    if (target_priv < kPrivMachine) {
        mstatus &= ~MstatusBit::Mprv;
    }

    ret.target_pc = sign_extend_return_pc(
        state, simrv::xlen::VirtAddr{isa::epc_read_value(state.mepc, state.misa)});
    ret.target_priv = target_priv;
    ret.target_virtualization = return_to_guest;
    ret.next_mstatus = mstatus;
    ret.next_vsstatus = state.vsstatus;
    ret.next_hstatus = state.hstatus;
    return ret;
}

auto TrapController::predict_sret(const ArchState& state) noexcept -> TrapReturnState {
    TrapReturnState ret{};
    const bool return_to_guest = !state.virt && (state.hstatus & (simrv::xlen::CsrValue{1} << 7U));
    simrv::xlen::CsrValue status = state.virt ? state.vsstatus : state.mstatus;
    const simrv::xlen::PrivilegeLevel target_priv = mstatus_spp(status);

    restore_trap_interrupt_state(status, MstatusBit::Sie, MstatusBit::Spie);
    status = mstatus_with_spp(status, mstatus_spp_after_sret());
    status &= ~MstatusBit::Mprv;

    ret.next_mstatus = state.virt ? state.mstatus : status;
    ret.next_vsstatus = state.virt ? status : state.vsstatus;
    ret.next_hstatus = state.hstatus;
    if (return_to_guest) {
        ret.next_hstatus &= ~((simrv::xlen::CsrValue{1} << 7U) | (simrv::xlen::CsrValue{1} << 8U));
    }
    ret.target_virtualization = state.virt || return_to_guest;
    ret.target_priv = target_priv;
    const auto return_pc = state.virt ? state.vsepc : state.sepc;
    ret.target_pc = sign_extend_return_pc(
        state, simrv::xlen::VirtAddr{isa::epc_read_value(return_pc, state.misa)});
    return ret;
}

void TrapController::mret(ArchState& state) {
    const auto ret = predict_mret(state);
    state.mstatus = ret.next_mstatus;
    if (state.enabled_extensions.has(isa::MultiLetterExtension::Smdbltrp)) {
        if constexpr (simrv::xlen::kIsXLen64) {
            state.mstatus &= ~MstatusBit::Mdt;
        } else {
            state.mstatush &= ~(simrv::xlen::CsrValue{1} << 10U);
        }
    }
    if (state.enabled_extensions.has(isa::MultiLetterExtension::Zicfilp)) {
        if constexpr (simrv::xlen::kIsXLen64) {
            state.elp = (state.mstatus & MstatusBit::Mpelp) != 0;
            state.mstatus &= ~MstatusBit::Mpelp;
        } else {
            constexpr simrv::xlen::CsrValue kMstatushMpelp = simrv::xlen::CsrValue{1} << 9U;
            state.elp = (state.mstatush & kMstatushMpelp) != 0;
            state.mstatush &= ~kMstatushMpelp;
        }
    }
    state.priv = ret.target_priv;
    state.virt = ret.target_virtualization;
    state.update_xlen();
    state.pc = sign_extend_return_pc(
        state, simrv::xlen::VirtAddr{isa::epc_read_value(state.mepc, state.misa)});
    state.lr_reservation_active = false;
}

void TrapController::sret(ArchState& state) {
    const auto ret = predict_sret(state);
    state.mstatus = ret.next_mstatus;
    state.vsstatus = ret.next_vsstatus;
    state.hstatus = ret.next_hstatus;
    if (state.enabled_extensions.has(isa::MultiLetterExtension::Ssdbltrp)) {
        if (state.virt) {
            state.vsstatus &= ~MstatusBit::Sdt;
        } else {
            state.mstatus &= ~MstatusBit::Sdt;
        }
    }
    if (state.enabled_extensions.has(isa::MultiLetterExtension::Zicfilp)) {
        if (state.virt) {
            state.elp = (state.vsstatus & MstatusBit::Spelp) != 0;
            state.vsstatus &= ~MstatusBit::Spelp;
        } else {
            state.elp = (state.mstatus & MstatusBit::Spelp) != 0;
            state.mstatus &= ~MstatusBit::Spelp;
        }
    }
    state.virt = ret.target_virtualization;
    state.priv = ret.target_priv;
    state.update_xlen();
    state.pc = sign_extend_return_pc(state, ret.target_pc);
    state.lr_reservation_active = false;
}

void TrapController::mnret(ArchState& state) {
    const bool has_h = isa::misa_has_extension(state.misa, isa::IsaExtension::H);
    const bool has_s = state.supervisor_mode_supported;
    const bool has_u = state.user_mode_supported;
    const auto mnpp_raw = static_cast<unsigned>((state.mnstatus >> 11U) & 0x3U);
    auto target_priv = static_cast<simrv::xlen::PrivilegeLevel>(mnpp_raw);
    if (mnpp_raw == 2U || (target_priv == kPrivSupervisor && !has_s) ||
        (target_priv == kPrivUser && !has_u)) {
        target_priv = has_u ? kPrivUser : kPrivMachine;
    }
    const bool return_to_guest =
        has_h && target_priv < kPrivMachine && ((state.mnstatus >> 7U) & 1U) != 0;

    // MNRET sets NMIE=1, resets MNPP to least-privileged supported mode, clears MNPV.
    const auto reset_priv =
        static_cast<simrv::xlen::CsrValue>(std::to_underlying(mstatus_mpp_after_xret(has_u)));
    state.mnstatus = (state.mnstatus & ~(simrv::xlen::CsrValue{0x3U} << 11U) &
                      ~(simrv::xlen::CsrValue{1U} << 7U)) |
                     (simrv::xlen::CsrValue{1U} << 3U) | (reset_priv << 11U);
    if (target_priv < kPrivMachine) {
        state.mstatus &= ~MstatusBit::Mprv;
    }
    state.priv = target_priv;
    state.virt = return_to_guest;
    state.update_xlen();
    state.pc = sign_extend_return_pc(
        state, simrv::xlen::VirtAddr{isa::epc_read_value(state.mnepc, state.misa)});
    state.lr_reservation_active = false;
}

auto TrapController::dispatch_trap(CPU& cpu, const TrapDescriptor& desc) -> TrapDisposition {
    ArchState& state = cpu.state();
    const simrv::xlen::Address trap_pc = desc.origin_pc.raw();
    const simrv::xlen::PrivilegeLevel source_mode = desc.origin_priv;
    const simrv::xlen::CsrValue reported_tval =
        !desc.is_interrupt() && to_exception_code(desc.cause) == isa::ExceptionCode::Breakpoint
            ? trap_pc
            : desc.tval;

    if (cpu.machine_ != nullptr &&
        simrv::compiler::unlikely(cpu.machine_->trace().is_trap_log_enabled() ||
                                  cpu.machine_->trace().is_architecture_trace_enabled())) {
        cpu.machine_->trace().log_trap(
            cpu.clint_mmio.mtime.load(std::memory_order_relaxed), cpu.clint_mmio.mcycle, desc.cause,
            simrv::xlen::VirtAddr{trap_pc}, state.priv, state, desc.tval, cpu);
    }

    if (cpu.sbi.handle_ecall(desc.cause)) {
        state.lr_reservation_active = false;
        cpu.pipeline_context.pending_exception = std::nullopt;
        cpu.pipeline_context.pending_tval = 0;
        return TrapDisposition::HandledByHost;
    }

    ++state.consecutive_traps;

    const bool guest_source = desc.origin_virt;
    const bool hypervisor_memory_access = cpu.active_context().hypervisor_memory_access_fault;
    simrv::xlen::TrapCause effective_cause = desc.cause;
    bool delegated = trap_delegated_to_supervisor(state, effective_cause);
    bool delegated_to_vs =
        delegated && trap_delegated_to_virtual_supervisor(state, effective_cause);

    const bool has_ssdbltrp = state.enabled_extensions.has(isa::MultiLetterExtension::Ssdbltrp);
    const bool has_smdbltrp = state.enabled_extensions.has(isa::MultiLetterExtension::Smdbltrp);
    bool dte_enabled = false;
    if constexpr (simrv::xlen::kIsXLen64) {
        dte_enabled = (state.menvcfg & (uint64_t{1} << 59U)) != 0;
    } else {
        dte_enabled = (state.menvcfgh & (1U << 27U)) != 0;
    }

    if (delegated && !delegated_to_vs && has_ssdbltrp && dte_enabled &&
        (state.mstatus & MstatusBit::Sdt) != 0) {
        // Ssdbltrp: second trap while SDT==1 escalates to M-mode with cause 16 (DoubleTrap).
        delegated = false;
        delegated_to_vs = false;
        effective_cause = std::to_underlying(isa::ExceptionCode::DoubleTrap);
    }

    if (!delegated && has_smdbltrp) {
        bool mdt_set = false;
        if constexpr (simrv::xlen::kIsXLen64) {
            mdt_set = (state.mstatus & MstatusBit::Mdt) != 0;
        } else {
            mdt_set = (state.mstatush & (1U << 10U)) != 0;
        }
        if (mdt_set) {
            if (state.enabled_extensions.has(isa::MultiLetterExtension::Smrnmi)) {
                state.mnepc = trap_pc;
                state.mncause = effective_cause;
                state.mnstatus =
                    (state.mnstatus & ~(simrv::xlen::CsrValue{1U} << 3U) &
                     ~(simrv::xlen::CsrValue{3U} << 11U) & ~(simrv::xlen::CsrValue{1U} << 7U)) |
                    (static_cast<simrv::xlen::CsrValue>(std::to_underlying(source_mode)) << 11U) |
                    (guest_source ? (simrv::xlen::CsrValue{1U} << 7U) : simrv::xlen::CsrValue{0});
                state.priv = kPrivMachine;
                state.virt = false;
                state.update_xlen();
                state.pc = simrv::xlen::VirtAddr{state.mtvec & ~simrv::xlen::CsrValue{3U}};
                state.lr_reservation_active = false;
                cpu.pipeline_context.pending_exception = std::nullopt;
                cpu.pipeline_context.pending_tval = 0;
                cpu.pipeline_context.pending_htval = 0;
                cpu.pipeline_context.pending_htinst = 0;
                return TrapDisposition::Delivered;
            }
            effective_cause = std::to_underlying(isa::ExceptionCode::DoubleTrap);
        }
    }

    const bool delegated_to_hs =
        delegated && ((guest_source && !delegated_to_vs) || hypervisor_memory_access);
    const simrv::xlen::PrivilegeLevel target_mode = delegated ? kPrivSupervisor : kPrivMachine;
    const MstatusBit interrupt_enable =
        delegated && !delegated_to_vs ? MstatusBit::Sie : MstatusBit::Mie;
    const MstatusBit previous_interrupt_enable =
        delegated && !delegated_to_vs ? MstatusBit::Spie : MstatusBit::Mpie;
    const simrv::xlen::CsrValue trap_vector =
        delegated_to_vs ? state.vstvec : (delegated ? state.stvec : state.mtvec);

    if (delegated_to_vs) {
        auto& status = state.vsstatus;
        if ((status & MstatusBit::Sie) != 0) {
            status |= MstatusBit::Spie;
        } else {
            status &= ~static_cast<simrv::xlen::CsrValue>(MstatusBit::Spie);
        }
        status &= ~static_cast<simrv::xlen::CsrValue>(MstatusBit::Sie);
    } else {
        stack_trap_interrupt_state(state, interrupt_enable, previous_interrupt_enable);
    }

    const bool has_zicfilp = state.enabled_extensions.has(isa::MultiLetterExtension::Zicfilp);
    if (delegated_to_vs) {
        const auto cause_code = trap_exception_code(effective_cause);
        const auto vs_cause = trap_is_interrupt(effective_cause) &&
                                      (cause_code == 2U || cause_code == 6U || cause_code == 10U)
                                  ? (cause_code - 1U)
                                  : cause_code;
        state.vscause = (effective_cause & kInterruptCauseBit) | vs_cause;
        state.vsepc = trap_pc;
        state.vstval = reported_tval;
        state.vsstatus = mstatus_with_spp(state.vsstatus, state.priv);
        if (has_zicfilp) {
            if (state.elp) {
                state.vsstatus |= MstatusBit::Spelp;
            } else {
                state.vsstatus &= ~MstatusBit::Spelp;
            }
            state.elp = false;
        }
    } else if (delegated) {
        state.scause = effective_cause;
        state.sepc = trap_pc;
        state.stval = reported_tval;
        state.mstatus = mstatus_with_spp(state.mstatus, state.priv);
        if (has_ssdbltrp && dte_enabled) {
            state.mstatus |= MstatusBit::Sdt;
        }
        if (has_zicfilp) {
            if (state.elp) {
                state.mstatus |= MstatusBit::Spelp;
            } else {
                state.mstatus &= ~MstatusBit::Spelp;
            }
            state.elp = false;
        }
        if (delegated_to_hs) {
            constexpr simrv::xlen::CsrValue kSpv = simrv::xlen::CsrValue{1} << 7U;
            constexpr simrv::xlen::CsrValue kSpvp = simrv::xlen::CsrValue{1} << 8U;
            if (hypervisor_memory_access) {
                // An HLV/HLVX/HSV fault is reported to HS with SPV=0. SPVP describes
                // the guest privilege selected for the explicit access and is preserved.
                state.hstatus &= ~kSpv;
            } else {
                state.hstatus = (state.hstatus & ~(kSpv | kSpvp)) | kSpv |
                                (source_mode == kPrivSupervisor ? kSpvp : 0);
            }
            if (hypervisor_memory_access || trap_value_is_guest_virtual_address(effective_cause)) {
                state.hstatus |= simrv::xlen::CsrValue{1} << 6U;
            } else {
                state.hstatus &= ~(simrv::xlen::CsrValue{1} << 6U);
            }
            state.virt = false;
        } else if (isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            // Traps into HS-mode from HS/U-mode must clear SPV and GVA (Privileged ISA 18.2.1).
            constexpr simrv::xlen::CsrValue kGva = simrv::xlen::CsrValue{1} << 6U;
            constexpr simrv::xlen::CsrValue kSpv = simrv::xlen::CsrValue{1} << 7U;
            state.hstatus &= ~(kGva | kSpv);
        }
        if (isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            const auto exception = trap_exception_code(effective_cause);
            const bool guest_page_fault =
                !trap_is_interrupt(effective_cause) &&
                (exception == std::to_underlying(isa::ExceptionCode::GuestInstructionPageFault) ||
                 exception == std::to_underlying(isa::ExceptionCode::GuestLoadPageFault) ||
                 exception == std::to_underlying(isa::ExceptionCode::GuestStorePageFault));
            state.htval = guest_page_fault ? cpu.active_context().pending_htval : 0;
            state.htinst = guest_page_fault ? cpu.active_context().pending_htinst : 0;
        }
    } else {
        state.mcause = effective_cause;
        state.mepc = trap_pc;
        state.mtval = reported_tval;
        if (has_smdbltrp) {
            if constexpr (simrv::xlen::kIsXLen64) {
                state.mstatus |= MstatusBit::Mdt;
            } else {
                state.mstatush |= (simrv::xlen::CsrValue{1} << 10U);
            }
        }
        if (isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            const auto exception = trap_exception_code(effective_cause);
            const bool guest_page_fault =
                !trap_is_interrupt(effective_cause) &&
                (exception == std::to_underlying(isa::ExceptionCode::GuestInstructionPageFault) ||
                 exception == std::to_underlying(isa::ExceptionCode::GuestLoadPageFault) ||
                 exception == std::to_underlying(isa::ExceptionCode::GuestStorePageFault));
            state.mtval2 = guest_page_fault ? (cpu.active_context().pending_htval >> 2U) : 0;
            state.mtinst = 0;
        }
        state.mstatus = mstatus_with_mpp(state.mstatus, source_mode);
        if (has_zicfilp) {
            if constexpr (simrv::xlen::kIsXLen64) {
                if (state.elp) {
                    state.mstatus |= MstatusBit::Mpelp;
                } else {
                    state.mstatus &= ~MstatusBit::Mpelp;
                }
            } else {
                constexpr simrv::xlen::CsrValue kMstatushMpelp = simrv::xlen::CsrValue{1} << 9U;
                if (state.elp) {
                    state.mstatush |= kMstatushMpelp;
                } else {
                    state.mstatush &= ~kMstatushMpelp;
                }
            }
            state.elp = false;
        }
        state.mstatus &= ~MstatusBit::Mpv;
        if (guest_source && isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            state.mstatus |= MstatusBit::Mpv;
        }
        if ((guest_source || hypervisor_memory_access) &&
            isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (hypervisor_memory_access || trap_value_is_guest_virtual_address(effective_cause))) {
            state.mstatus |= MstatusBit::Gva;
        } else {
            state.mstatus &= ~MstatusBit::Gva;
        }
        state.virt = false;
    }

    state.priv = target_mode;
    state.update_xlen();
    const simrv::xlen::TrapCause target_cause = delegated_to_vs ? state.vscause : effective_cause;
    state.pc = calculate_trap_target(trap_vector, target_cause);
    if (state.regs.xlen == 32) {
        state.canonicalize_pc();
    }

    if (cpu.machine_ != nullptr) {
        cpu.machine_->trace().log_architectural_trap_entry(
            cpu, desc.cause, simrv::xlen::VirtAddr{trap_pc}, source_mode, desc.tval);
    }

    const uint32_t max_consecutive =
        (cpu.machine_ != nullptr) ? cpu.machine_->configuration().execution.max_consecutive_traps
                                  : 3;

    // Detect unrecoverable traps: zero trap vector or infinite recursive trap loop
    if (state.pc == 0 || trap_vector == 0) {
        simrv::log::error(
            "[FATAL] Trap vector (mtvec/stvec) is 0. Cannot handle trap: {} (0x{:x}) at PC 0x{:x}. "
            "Halting simulator.",
            trap_cause_name(desc.cause), static_cast<uint64_t>(desc.cause),
            static_cast<uint64_t>(trap_pc));
        if (cpu.machine_) {
            if (auto sink = cpu.machine_->telemetry_sink()) {
                sink->set_persistent_status_override("\033[1;31m UNHANDLED TRAP \033[0m");
                sink->pause_loop();
            }
            cpu.machine_->stop(Machine::StopReason::UnhandledTrap);
        }
        return TrapDisposition::Unrecoverable;
    }

    if (state.consecutive_traps >= max_consecutive) {
        simrv::log::error(
            "[FATAL] Unrecoverable trap loop detected! Origin PC: 0x{:x}, Trap Cause: {} (0x{:x}), "
            "Vector Target: 0x{:x}. (Consecutive traps without retirement: {}). Halting simulator.",
            static_cast<uint64_t>(trap_pc), trap_cause_name(desc.cause),
            static_cast<uint64_t>(desc.cause), static_cast<uint64_t>(state.pc.raw()),
            state.consecutive_traps);
        if (cpu.machine_) {
            if (auto sink = cpu.machine_->telemetry_sink()) {
                sink->set_persistent_status_override(
                    std::format("\033[1;31m TRAP LOOP ({}) \033[0m", trap_cause_name(desc.cause)));
                sink->pause_loop();
            }
            cpu.machine_->stop(Machine::StopReason::TrapLoop);
        }
        return TrapDisposition::Unrecoverable;
    }

    if (desc.is_fatal()) {
        simrv::log::error(
            "[FATAL] Fatal hardware error trap (cause 19) occurred at PC 0x{:x}. Halting "
            "simulator.",
            static_cast<uint64_t>(trap_pc));
        if (cpu.machine_) {
            if (auto sink = cpu.machine_->telemetry_sink()) {
                sink->set_persistent_status_override("\033[1;31m HARDWARE ERROR TRAP \033[0m");
                sink->pause_loop();
            }
            cpu.machine_->stop(Machine::StopReason::UnhandledTrap);
        }
        return TrapDisposition::Unrecoverable;
    }

    state.lr_reservation_active = false;
    cpu.pipeline_context.pending_exception = std::nullopt;
    cpu.pipeline_context.pending_tval = 0;
    cpu.pipeline_context.pending_htval = 0;
    cpu.pipeline_context.pending_htinst = 0;
    cpu.pipeline_context.hypervisor_memory_access_fault = false;
    cpu.active_context().pending_exception = std::nullopt;
    cpu.active_context().pending_tval = 0;
    cpu.active_context().pending_htval = 0;
    cpu.active_context().pending_htinst = 0;
    cpu.active_context().hypervisor_memory_access_fault = false;
    return TrapDisposition::Delivered;
}

void TrapController::raise_exception(CPU& cpu, simrv::xlen::TrapCause cause,
                                     simrv::xlen::CsrValue tval) {
    const TrapDescriptor desc{
        .cause = cause,
        .origin_pc = cpu.state().pc,
        .tval = tval,
        .htval = cpu.active_context().pending_htval,
        .htinst = cpu.active_context().pending_htinst,
        .origin_priv = cpu.state().priv,
        .origin_virt = cpu.state().virt,
    };
    dispatch_trap(cpu, desc);
}

auto TrapController::check_privileged_instruction(const ArchState& state,
                                                  simrv::isa::OperationId op_id,
                                                  simrv::xlen::Instruction ir) noexcept
    -> std::optional<simrv::isa::ExceptionCode> {
    using simrv::isa::ExceptionCode;
    using simrv::isa::Funct12Priv;
    using simrv::isa::Funct7Priv;
    using simrv::isa::Opcode;

    if (isa::is_hypervisor_memory_op(op_id)) {
        constexpr simrv::xlen::CsrValue kHstatusHu = simrv::xlen::CsrValue{1} << 9U;
        if (!isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            return ExceptionCode::IllegalInstruction;
        }
        if (state.virt) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv == kPrivUser && (state.hstatus & kHstatusHu) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
        if (state.priv != kPrivMachine && state.priv != kPrivSupervisor &&
            state.priv != kPrivUser) {
            return ExceptionCode::IllegalInstruction;
        }
        return std::nullopt;
    }

    if (op_id == isa::OperationId::WRS_NTO && state.lr_reservation_active &&
        state.priv < kPrivMachine) {
        const bool timeout_wait = (state.mstatus & MstatusBit::Tw) != 0;
        const bool virtual_timeout_trap =
            !timeout_wait && state.virt && (state.hstatus & (simrv::xlen::CsrValue{1} << 21U)) != 0;
        if (timeout_wait || virtual_timeout_trap) {
            return virtual_timeout_trap ? ExceptionCode::VirtualInstruction
                                        : ExceptionCode::IllegalInstruction;
        }
        return std::nullopt;
    }

    const auto opcode = isa::opcode_of(ir);
    const auto funct3 = isa::funct3_of(ir);
    if (opcode == Opcode::System && funct3 == isa::Funct3::Priv &&
        op_id != isa::OperationId::ECALL && op_id != isa::OperationId::EBREAK &&
        op_id != isa::OperationId::MOP && op_id != isa::OperationId::WRS_NTO &&
        op_id != isa::OperationId::WRS_STO) {
        const simrv::xlen::Instruction funct12 = isa::funct12_of(ir);
        const simrv::xlen::Word funct7 = isa::funct7_of(ir);
        if (!can_execute_privileged_instruction(state.priv, state.misa, state.mstatus, funct12,
                                                funct7, state.hstatus, state.virt,
                                                state.supervisor_mode_supported)) {
            const bool virtual_instruction =
                state.virt &&
                ((funct12 == Funct12Priv::Sret &&
                  (state.priv == kPrivUser ||
                   (state.hstatus & (simrv::xlen::CsrValue{1} << 22U)) != 0)) ||
                 (funct12 == Funct12Priv::Wfi && (state.mstatus & MstatusBit::Tw) == 0 &&
                  (state.priv == kPrivUser ||
                   (state.hstatus & (simrv::xlen::CsrValue{1} << 21U)) != 0)) ||
                 funct7 == Funct7Priv::HfenceVvma || funct7 == Funct7Priv::HinvalVvma ||
                 funct7 == Funct7Priv::HfenceGvma || funct7 == Funct7Priv::HinvalGvma ||
                 ((funct12 == Funct12Priv::SfenceWInval || funct12 == Funct12Priv::SfenceInvalIr) &&
                  state.priv == kPrivUser) ||
                 ((funct7 == Funct7Priv::SfenceVma || funct7 == Funct7Priv::SinvalVma) &&
                  (state.priv == kPrivUser ||
                   (state.hstatus & (simrv::xlen::CsrValue{1} << 20U)) != 0)));
            return virtual_instruction ? ExceptionCode::VirtualInstruction
                                       : ExceptionCode::IllegalInstruction;
        }
    }

    return std::nullopt;
}

[[nodiscard]] auto check_sstc_csr_access(const ArchState& state, uint16_t address,
                                         unsigned active_xlen) noexcept
    -> std::optional<simrv::isa::ExceptionCode> {
    using simrv::isa::ExceptionCode;
    const bool is_high_half =
        address == csr_addr(Csr::Stimecmph) || address == csr_addr(Csr::Vstimecmph);
    if (is_high_half && active_xlen != 32) {
        return ExceptionCode::IllegalInstruction;
    }
    if (!state.supervisor_mode_supported) {
        return ExceptionCode::IllegalInstruction;
    }
    const bool is_vs_csr =
        address == csr_addr(Csr::Vstimecmp) || address == csr_addr(Csr::Vstimecmph);
    if (is_vs_csr && !isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
        return ExceptionCode::IllegalInstruction;
    }
    if (state.priv == kPrivMachine) {
        return std::nullopt;
    }
    if ((state.mcounteren & (simrv::xlen::CsrValue{1} << 1U)) == 0) {
        return ExceptionCode::IllegalInstruction;
    }
    bool mstce = false;
    if constexpr (simrv::xlen::kIsXLen64) {
        mstce = (state.menvcfg & (1ULL << 63U)) != 0;
    } else {
        mstce = (state.menvcfgh & (1UL << 31U)) != 0;
    }
    if (!mstce) {
        return ExceptionCode::IllegalInstruction;
    }
    if (is_vs_csr) {
        if (state.virt) {
            return ExceptionCode::VirtualInstruction;
        }
        return (state.priv < kPrivSupervisor) ? std::optional{ExceptionCode::IllegalInstruction}
                                              : std::nullopt;
    }
    if (!state.virt) {
        return (state.priv == kPrivSupervisor) ? std::nullopt
                                               : std::optional{ExceptionCode::IllegalInstruction};
    }
    if (state.priv < kPrivSupervisor) {
        return ExceptionCode::VirtualInstruction;
    }
    const bool htm = (state.hcounteren & (simrv::xlen::CsrValue{1} << 1U)) != 0;
    const bool hstce =
        (state.henvcfg & static_cast<simrv::xlen::CsrValue>(uint64_t{1} << 63U)) != 0;
    if (!htm || !hstce) {
        return ExceptionCode::VirtualInstruction;
    }
    return std::nullopt;
}

auto TrapController::check_csr_access(const ArchState& state, simrv::xlen::CsrNumber csr_number,
                                      bool is_write) noexcept
    -> std::optional<simrv::isa::ExceptionCode> {
    using simrv::isa::ExceptionCode;
    const uint16_t address = csr_number.value();
    const unsigned active_xlen = state.current_xlen();

    if (address == csr_addr(Csr::Stimecmp) || address == csr_addr(Csr::Stimecmph) ||
        address == csr_addr(Csr::Vstimecmp) || address == csr_addr(Csr::Vstimecmph)) {
        return check_sstc_csr_access(state, address, active_xlen);
    }

    if (address == csr_addr(Csr::Seed)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Zkr) || !is_write) {
            return ExceptionCode::IllegalInstruction;
        }
        const bool sseed = (static_cast<uint64_t>(state.mseccfg) & (uint64_t{1} << 9U)) != 0;
        const bool useed = (static_cast<uint64_t>(state.mseccfg) & (uint64_t{1} << 8U)) != 0;
        if (state.virt) {
            if (!sseed) return ExceptionCode::IllegalInstruction;
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv == kPrivSupervisor && !sseed) {
            return ExceptionCode::IllegalInstruction;
        }
        if (state.priv == kPrivUser && !useed) {
            return ExceptionCode::IllegalInstruction;
        }
        return std::nullopt;
    }

    if (address == csr_addr(Csr::Jvt)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Zcmt)) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (address == csr_addr(Csr::Miselect) || address == csr_addr(Csr::Mireg)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Smcsrind) &&
            !state.enabled_extensions.has(isa::MultiLetterExtension::Smaia)) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address >= csr_addr(Csr::Mireg2) && address <= csr_addr(Csr::Mireg6)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Smcsrind)) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address == csr_addr(Csr::Siselect) || address == csr_addr(Csr::Sireg)) {
        if ((!state.enabled_extensions.has(isa::MultiLetterExtension::Sscsrind) &&
             !state.enabled_extensions.has(isa::MultiLetterExtension::Ssaia)) ||
            !state.supervisor_mode_supported) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address >= csr_addr(Csr::Sireg2) && address <= csr_addr(Csr::Sireg6)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Sscsrind) ||
            !state.supervisor_mode_supported) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address == csr_addr(Csr::Vsiselect) || address == csr_addr(Csr::Vsireg)) {
        if ((!state.enabled_extensions.has(isa::MultiLetterExtension::Sscsrind) &&
             !state.enabled_extensions.has(isa::MultiLetterExtension::Ssaia)) ||
            !isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address >= csr_addr(Csr::Vsireg2) && address <= csr_addr(Csr::Vsireg6)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Sscsrind) ||
            !isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            return ExceptionCode::IllegalInstruction;
        }
    } else if (address == csr_addr(Csr::Mnscratch) || address == csr_addr(Csr::Mnepc) ||
               address == csr_addr(Csr::Mncause) || address == csr_addr(Csr::Mnstatus)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Smrnmi)) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (!can_access_csr(state.priv, state.misa, csr_number, is_write, state.virt,
                        state.supervisor_mode_supported, state.user_mode_supported)) {
        const bool virtual_supervisor_csr =
            address == csr_addr(Csr::Vsstatus) || address == csr_addr(Csr::Vsie) ||
            address == csr_addr(Csr::Vstvec) || address == csr_addr(Csr::Vsscratch) ||
            address == csr_addr(Csr::Vsepc) || address == csr_addr(Csr::Vscause) ||
            address == csr_addr(Csr::Vstval) || address == csr_addr(Csr::Vsip) ||
            address == csr_addr(Csr::Vsatp) ||
            ((address == csr_addr(Csr::Vstimecmp) ||
              (address == csr_addr(Csr::Vstimecmph) && active_xlen == 32)) &&
             state.priv == kPrivSupervisor);
        const bool virtual_hypervisor_csr =
            address == csr_addr(Csr::Hstatus) || address == csr_addr(Csr::Hedeleg) ||
            address == csr_addr(Csr::Hideleg) || address == csr_addr(Csr::Hie) ||
            address == csr_addr(Csr::Hcounteren) || address == csr_addr(Csr::Htimedelta) ||
            address == csr_addr(Csr::Hgeie) || (address == csr_addr(Csr::Hgeip) && !is_write) ||
            address == csr_addr(Csr::Henvcfg) || address == csr_addr(Csr::Htval) ||
            address == csr_addr(Csr::Hip) || address == csr_addr(Csr::Hvip) ||
            address == csr_addr(Csr::Htinst) || address == csr_addr(Csr::Hgatp) ||
            (address >= 0x60CU && address <= 0x60FU);
        const bool virtualization_fault =
            state.virt &&
            ((state.priv == kPrivUser && state.supervisor_mode_supported &&
              is_implemented_supervisor_csr(address)) ||
             (address == csr_addr(Csr::Satp) &&
              (state.priv == kPrivUser ||
               (state.hstatus & (simrv::xlen::CsrValue{1} << 20U)) != 0)) ||
             (state.priv < kPrivMachine && (virtual_hypervisor_csr || virtual_supervisor_csr)));
        return virtualization_fault ? ExceptionCode::VirtualInstruction
                                    : ExceptionCode::IllegalInstruction;
    }

    if (address == csr_addr(Csr::Satp)) {
        if (state.virt && (state.hstatus & (simrv::xlen::CsrValue{1} << 20U)) != 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (!state.virt && state.priv == kPrivSupervisor &&
            (state.mstatus & MstatusBit::Tvm) != 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (state.priv < kPrivMachine) {
        if ((address >= 0xC00U && address <= 0xC1FU) || (address >= 0xC80U && address <= 0xC9FU)) {
            const simrv::xlen::Word counter_bit = 1U << (address & 0x1FU);
            if ((state.mcounteren & counter_bit) == 0) {
                return ExceptionCode::IllegalInstruction;
            }
            if (state.virt && (state.hcounteren & counter_bit) == 0) {
                return ExceptionCode::VirtualInstruction;
            }
            if (state.priv == kPrivUser && (state.scounteren & counter_bit) == 0) {
                return state.virt ? ExceptionCode::VirtualInstruction
                                  : ExceptionCode::IllegalInstruction;
            }
        }
    }

    if (address == csr_addr(Csr::Fflags) || address == csr_addr(Csr::Frm) ||
        address == csr_addr(Csr::Fcsr)) {
        const bool zfinx_active = state.enabled_extensions.has(isa::MultiLetterExtension::Zfinx) &&
                                  !isa::misa_has_extension(state.misa, isa::IsaExtension::F) &&
                                  !isa::misa_has_extension(state.misa, isa::IsaExtension::D);
        if (!zfinx_active && (!isa::misa_has_extension(state.misa, isa::IsaExtension::F) ||
                              !state.extension_state_enabled(MstatusBit::Fs))) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (address == csr_addr(Csr::Vstart) || address == csr_addr(Csr::Vxsat) ||
        address == csr_addr(Csr::Vxrm) || address == csr_addr(Csr::Vcsr) ||
        address == csr_addr(Csr::Vl) || address == csr_addr(Csr::Vtype) ||
        address == csr_addr(Csr::Vlenb)) {
        if (!isa::misa_has_extension(state.misa, isa::IsaExtension::V) ||
            !state.extension_state_enabled(MstatusBit::Vs)) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    constexpr uint64_t kStateenSuperEnable = uint64_t{1} << 63U;
    constexpr uint64_t kStateenEnvCfgEnable = uint64_t{1} << 62U;
    constexpr uint64_t kStateenCsrindEnable = uint64_t{1} << 60U;
    constexpr uint64_t kStateenContextEnable = uint64_t{1} << 57U;
    constexpr uint64_t kStateenJvtEnable = uint64_t{1} << 2U;

    if (address == csr_addr(Csr::Mcyclecfg) || address == csr_addr(Csr::Minstretcfg) ||
        address == csr_addr(Csr::Mcyclecfgh) || address == csr_addr(Csr::Minstretcfgh)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Smcntrpmf)) {
            return ExceptionCode::IllegalInstruction;
        }
        if ((address == csr_addr(Csr::Mcyclecfgh) || address == csr_addr(Csr::Minstretcfgh)) &&
            active_xlen != 32) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (address == csr_addr(Csr::Mvien) || address == csr_addr(Csr::Mvip) ||
        address == csr_addr(Csr::Mtopi) || address == csr_addr(Csr::Mtopei)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Smaia)) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Hvien) || address == csr_addr(Csr::Vstopi) ||
        address == csr_addr(Csr::Vstopei)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Ssaia) ||
            !isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Stopi) || address == csr_addr(Csr::Stopei)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Ssaia)) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if (address == csr_addr(Csr::Ssp)) {
        if (!state.enabled_extensions.has(isa::MultiLetterExtension::Zicfiss)) {
            return ExceptionCode::IllegalInstruction;
        }
        constexpr uint64_t kEnvcfgSseBit = uint64_t{1} << 3U;
        if (state.priv == kPrivUser) {
            const bool has_s = state.supervisor_mode_supported;
            const uint64_t env =
                has_s ? static_cast<uint64_t>(state.senvcfg) : static_cast<uint64_t>(state.menvcfg);
            if ((env & kEnvcfgSseBit) == 0) {
                return state.virt ? ExceptionCode::VirtualInstruction
                                  : ExceptionCode::IllegalInstruction;
            }
        }
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (static_cast<uint64_t>(state.henvcfg) & kEnvcfgSseBit) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine &&
            (static_cast<uint64_t>(state.menvcfg) & kEnvcfgSseBit) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    if ((address >= 0x31CU && address <= 0x31FU) || (address >= 0x71CU && address <= 0x71FU)) {
        if (active_xlen != 32) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address >= 0x10CU && address <= 0x10FU) {
        const size_t bank = address - 0x10CU;
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (state.hstateen[bank] & kStateenSuperEnable) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine && (state.mstateen[bank] & kStateenSuperEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address >= 0x60CU && address <= 0x60FU) {
        const size_t bank = address - 0x60CU;
        if (state.priv != kPrivMachine && (state.mstateen[bank] & kStateenSuperEnable) == 0 &&
            isa::misa_has_extension(state.misa, isa::IsaExtension::H)) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Senvcfg)) {
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (state.hstateen[0] & kStateenEnvCfgEnable) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenEnvCfgEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Henvcfg)) {
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenEnvCfgEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Jvt)) {
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (state.hstateen[0] & kStateenJvtEnable) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenJvtEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address == csr_addr(Csr::Scontext)) {
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (state.hstateen[0] & kStateenContextEnable) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenContextEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address >= 0x150U && address <= 0x157U) {
        if (state.virt && isa::misa_has_extension(state.misa, isa::IsaExtension::H) &&
            (state.hstateen[0] & kStateenCsrindEnable) == 0) {
            return ExceptionCode::VirtualInstruction;
        }
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenCsrindEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }
    if (address >= 0x250U && address <= 0x257U) {
        if (state.priv != kPrivMachine && (state.mstateen[0] & kStateenCsrindEnable) == 0) {
            return ExceptionCode::IllegalInstruction;
        }
    }

    return std::nullopt;
}

auto TrapController::can_execute_privileged_instruction(
    simrv::xlen::PrivilegeLevel current_priv, simrv::xlen::CsrValue misa,
    simrv::xlen::CsrValue mstatus, simrv::xlen::Instruction funct12, simrv::xlen::Word funct7,
    simrv::xlen::CsrValue hstatus, bool virtualization_mode, bool supervisor_mode_supported)
    -> bool {
    if (funct12 == isa::Funct12Priv::Mret || funct12 == isa::Funct12Priv::Mnret) {
        return current_priv >= kPrivMachine;
    }
    if (funct12 == isa::Funct12Priv::Sret) {
        return supervisor_mode_supported && current_priv >= kPrivSupervisor &&
               !(virtualization_mode && (hstatus & (simrv::xlen::CsrValue{1} << 22U)) != 0) &&
               !(current_priv == kPrivSupervisor && !virtualization_mode &&
                 (mstatus & MstatusBit::Tsr) != 0);
    }
    if (funct12 == isa::Funct12Priv::Uret) {
        return false;
    }
    if (funct12 == isa::Funct12Priv::Wfi) {
        return current_priv >= kPrivSupervisor &&
               !(virtualization_mode && (hstatus & (simrv::xlen::CsrValue{1} << 21U)) != 0) &&
               !(current_priv < kPrivMachine && (mstatus & MstatusBit::Tw) != 0);
    }
    if (funct7 == isa::Funct7Priv::HfenceVvma || funct7 == isa::Funct7Priv::HinvalVvma ||
        funct7 == isa::Funct7Priv::HfenceGvma || funct7 == isa::Funct7Priv::HinvalGvma) {
        return misa_has_extension(misa, isa::IsaExtension::H) &&
               (current_priv == kPrivMachine ||
                (current_priv == kPrivSupervisor && !virtualization_mode));
    }
    if (funct12 == isa::Funct12Priv::SfenceWInval || funct12 == isa::Funct12Priv::SfenceInvalIr) {
        return supervisor_mode_supported && current_priv >= kPrivSupervisor;
    }
    if (funct7 == isa::Funct7Priv::SfenceVma || funct7 == isa::Funct7Priv::SinvalVma) {
        return supervisor_mode_supported && current_priv >= kPrivSupervisor &&
               !(virtualization_mode && (hstatus & (simrv::xlen::CsrValue{1} << 20U)) != 0) &&
               !(current_priv == kPrivSupervisor && !virtualization_mode &&
                 (mstatus & MstatusBit::Tvm) != 0);
    }
    return true;
}

auto TrapController::can_access_csr(simrv::xlen::PrivilegeLevel current_priv,
                                    simrv::xlen::CsrValue misa, simrv::xlen::CsrNumber csr_addr,
                                    bool is_write, bool virtualization_mode,
                                    bool supervisor_mode_supported, bool user_mode_supported)
    -> bool {
    // Debug CSRs require architectural Debug Mode, which the guest execution
    // engine does not implement. M-mode also cannot override CSR nonexistence.
    const auto address = csr_addr.value();
    if ((address == csr_num(Csr::Mtinst).value() || address == csr_num(Csr::Mtval2).value()) &&
        !isa::misa_has_extension(misa, isa::IsaExtension::H)) {
        return false;
    }
    const bool h_csr =
        address == csr_num(Csr::Hstatus).value() || address == csr_num(Csr::Hedeleg).value() ||
        address == csr_num(Csr::Hideleg).value() || address == csr_num(Csr::Hie).value() ||
        address == csr_num(Csr::Hcounteren).value() ||
        address == csr_num(Csr::Htimedelta).value() || address == csr_num(Csr::Hgeie).value() ||
        address == csr_num(Csr::Hgeip).value() || address == csr_num(Csr::Henvcfg).value() ||
        address == csr_num(Csr::Hvien).value() || address == csr_num(Csr::Htval).value() ||
        address == csr_num(Csr::Hip).value() || address == csr_num(Csr::Hvip).value() ||
        address == csr_num(Csr::Htinst).value() || address == csr_num(Csr::Hgatp).value() ||
        (address >= 0x60CU && address <= 0x60FU);
    const bool vs_csr = address >= 0x200U && address <= 0x2FFU;
    if (h_csr || vs_csr) {
        if (!isa::misa_has_extension(misa, isa::IsaExtension::H)) return false;
        if (virtualization_mode && current_priv < kPrivMachine) return false;
        if (current_priv < kPrivSupervisor) return false;
        return !is_write || !csr_addr.is_read_only();
    }
    return csr_access_permitted(current_priv, supervisor_mode_supported, user_mode_supported,
                                csr_addr, is_write);
}

}  // namespace simrv::core

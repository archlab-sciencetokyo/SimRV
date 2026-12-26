/**
 * @file AIA.cpp
 * @brief Implementation of RISC-V AIA (APLIC and IMSIC) interrupt controllers.
 */
#include "simrv/device/AIA.hpp"

#include <bit>

#include "simrv/core/Cpu.hpp"
#include "simrv/core/InterruptController.hpp"
#include "simrv/core/Machine.hpp"

namespace simrv::device {

// =========================================================================
// Imsic Implementation
// =========================================================================

Imsic::Imsic(simrv::core::Machine* machine, Privilege priv, simrv::xlen::PhysAddr base_addr,
             simrv::xlen::Address size)
    : memory::MmioDevice(machine), priv_(priv), base_addr_(base_addr), size_(size) {
    reset();
}

void Imsic::reset() {
    for (auto& file : files_) {
        file.eidelivery = 0;
        file.eithreshold = 0;
        file.eip = 0;
        file.eie = 0;
    }
}

auto Imsic::read32(simrv::memory::MmioOffset /*offset*/) -> uint32_t { return 0; }

void Imsic::write32(simrv::memory::MmioOffset offset, uint32_t val) {
    const auto hart_idx = static_cast<size_t>(offset / 0x4000U);
    if (hart_idx >= kMaxHarts) {
        return;
    }
    const simrv::memory::MmioOffset reg_offset = offset % 0x4000U;
    if (reg_offset == 0x000U) {  // seteipnum_le
        const uint32_t id = val & 0x7ffU;
        if (id > 0 && id < kNumInterrupts) {
            files_[hart_idx].eip |= (1ULL << id);
            update_hart(simrv::xlen::HartId{static_cast<uint32_t>(hart_idx)});
        }
    }
}

auto Imsic::csr_read(simrv::xlen::HartId hart_idx, uint32_t reg_idx) -> simrv::xlen::Word {
    const size_t h = hart_idx.value();
    if (h >= kMaxHarts) {
        return 0;
    }
    const bool is_xlen64 = (machine_ != nullptr && h < machine_->num_harts())
                               ? (machine_->hart(hart_idx).state().regs.xlen == 64)
                               : simrv::xlen::kIsXLen64;
    const auto& file = files_[h];
    switch (reg_idx) {
        case 0x70:  // eidelivery
            return file.eidelivery;
        case 0x72:  // eithreshold
            return file.eithreshold;
        case 0x80:  // eip0
            return is_xlen64 ? static_cast<simrv::xlen::Word>(file.eip)
                             : static_cast<simrv::xlen::Word>(file.eip & 0xffffffffULL);
        case 0x81:  // eip1
            return is_xlen64 ? simrv::xlen::Word{0}
                             : static_cast<simrv::xlen::Word>(file.eip >> 32);
        case 0xC0:  // eie0
            return is_xlen64 ? static_cast<simrv::xlen::Word>(file.eie)
                             : static_cast<simrv::xlen::Word>(file.eie & 0xffffffffULL);
        case 0xC1:  // eie1
            return is_xlen64 ? simrv::xlen::Word{0}
                             : static_cast<simrv::xlen::Word>(file.eie >> 32);
        case 0x44:  // legacy test hook for topei
            return claim_top_ei(hart_idx, false);
        default:
            return 0;
    }
}

void Imsic::csr_write(simrv::xlen::HartId hart_idx, uint32_t reg_idx, simrv::xlen::Word val) {
    const size_t h = hart_idx.value();
    if (h >= kMaxHarts) {
        return;
    }
    const bool is_xlen64 = (machine_ != nullptr && h < machine_->num_harts())
                               ? (machine_->hart(hart_idx).state().regs.xlen == 64)
                               : simrv::xlen::kIsXLen64;
    auto& file = files_[h];
    switch (reg_idx) {
        case 0x70:  // eidelivery
            file.eidelivery = static_cast<uint32_t>(val & 1U);
            update_hart(hart_idx);
            break;
        case 0x72:  // eithreshold
            file.eithreshold = static_cast<uint32_t>(val & 0xffU);
            update_hart(hart_idx);
            break;
        case 0x80:  // eip0
            if (is_xlen64) {
                file.eip = static_cast<uint64_t>(val) & ~uint64_t{1};
            } else {
                file.eip = ((file.eip & 0xffffffff00000000ULL) |
                            (static_cast<uint64_t>(val) & 0xffffffffULL)) &
                           ~uint64_t{1};
            }
            update_hart(hart_idx);
            break;
        case 0x81:  // eip1
            if (!is_xlen64) {
                file.eip = (file.eip & 0xffffffffULL) | (static_cast<uint64_t>(val) << 32);
                update_hart(hart_idx);
            }
            break;
        case 0xC0:  // eie0
            if (is_xlen64) {
                file.eie = static_cast<uint64_t>(val) & ~uint64_t{1};
            } else {
                file.eie = ((file.eie & 0xffffffff00000000ULL) |
                            (static_cast<uint64_t>(val) & 0xffffffffULL)) &
                           ~uint64_t{1};
            }
            update_hart(hart_idx);
            break;
        case 0xC1:  // eie1
            if (!is_xlen64) {
                file.eie = (file.eie & 0xffffffffULL) | (static_cast<uint64_t>(val) << 32);
                update_hart(hart_idx);
            }
            break;
        default:
            break;
    }
}

auto Imsic::claim_top_ei(simrv::xlen::HartId hart_idx, bool clear) -> simrv::xlen::Word {
    const size_t h = hart_idx.value();
    if (h >= kMaxHarts) {
        return 0;
    }
    auto& file = files_[h];
    if (file.eidelivery == 0) {
        return 0;
    }
    const uint64_t active = file.eip & file.eie;
    if (active == 0) {
        return 0;
    }
    const auto id = static_cast<unsigned>(std::countr_zero(active));
    if (id == 0 || id >= kNumInterrupts) {
        return 0;
    }
    if (file.eithreshold != 0 && id >= file.eithreshold) {
        return 0;
    }
    if (clear) {
        file.eip &= ~(uint64_t{1} << id);
        update_hart(hart_idx);
    }
    return (static_cast<simrv::xlen::Word>(id) << 16) | static_cast<simrv::xlen::Word>(id);
}

void Imsic::trigger_msi(simrv::xlen::HartId hart_idx, simrv::xlen::InterruptSourceId interrupt_id) {
    const size_t h = hart_idx.value();
    if (h < kMaxHarts && interrupt_id > 0 && interrupt_id < kNumInterrupts) {
        files_[h].eip |= (1ULL << interrupt_id);
        update_hart(hart_idx);
    }
}

void Imsic::update_hart(simrv::xlen::HartId hart_idx) {
    const size_t h = hart_idx.value();
    core::IInterruptController* target_sink = sink_;
    if (target_sink == nullptr && machine_ != nullptr) {
        target_sink = machine_;
    }
    if (target_sink == nullptr) {
        return;
    }
    if (machine_ != nullptr && (h >= machine_->num_harts() || h >= kMaxHarts)) {
        return;
    }
    const auto& file = files_[h];
    const bool delivery = (file.eidelivery != 0);
    const uint64_t active = file.eip & file.eie;
    bool has_pending = false;

    if (delivery && active != 0) {
        const auto id = static_cast<unsigned>(std::countr_zero(active));
        if (id > 0 && id < kNumInterrupts && (file.eithreshold == 0 || id < file.eithreshold)) {
            has_pending = true;
        }
    }

    const auto priv_level = (priv_ == Privilege::Machine) ? simrv::xlen::PrivilegeLevel::Machine
                                                          : simrv::xlen::PrivilegeLevel::Supervisor;
    target_sink->set_hart_irq(hart_idx, core::InterruptType::External, priv_level, has_pending);
}

// =========================================================================
// Aplic Implementation
// =========================================================================

Aplic::Aplic(simrv::core::Machine* machine, Privilege priv, simrv::xlen::PhysAddr base_addr,
             simrv::xlen::Address size, Imsic* imsic)
    : memory::MmioDevice(machine), priv_(priv), base_addr_(base_addr), size_(size), imsic_(imsic) {
    reset();
}

void Aplic::reset() {
    domaincfg_ = 0x80000100U;  // Bit 31 RO=1, Default IE enabled
    mmsiaddrcfg_ = 0;
    smsiaddrcfg_ = 0;
    sourcecfg_.fill(0);
    target_.fill(0);
    input_wires_.fill(false);
    idcs_.fill(IdcState{});
    pending_ = 0;
    enabled_ = 0;
}

auto Aplic::read32(simrv::memory::MmioOffset offset) -> uint32_t {
    if (offset == 0x0000U) {
        return domaincfg_;
    }
    if (offset >= 0x0004U && offset < 0x0004U + (kMaxSources * 4U)) {
        const size_t src = (offset - 0x0004U) / 4U + 1U;
        return sourcecfg_[src];
    }
    if (offset == 0x1bc0U) {
        return static_cast<uint32_t>(mmsiaddrcfg_ & 0xffffffffU);
    }
    if (offset == 0x1bc4U) {
        return static_cast<uint32_t>(mmsiaddrcfg_ >> 32);
    }
    if (offset == 0x1bc8U) {
        return static_cast<uint32_t>(smsiaddrcfg_ & 0xffffffffU);
    }
    if (offset == 0x1bccU) {
        return static_cast<uint32_t>(smsiaddrcfg_ >> 32);
    }
    if (offset == 0x1c00U) {
        return static_cast<uint32_t>(pending_ & 0xffffffffU);
    }
    if (offset == 0x1c04U) {
        return static_cast<uint32_t>(pending_ >> 32);
    }
    if (offset == 0x1d00U) {
        uint32_t wire_lo = 0;
        for (size_t i = 1; i < 32 && i < kMaxSources; ++i) {
            if (input_wires_[i]) wire_lo |= (1U << i);
        }
        return wire_lo;
    }
    if (offset == 0x1d04U) {
        uint32_t wire_hi = 0;
        for (size_t i = 32; i < 64 && i < kMaxSources; ++i) {
            if (input_wires_[i]) wire_hi |= (1U << (i - 32));
        }
        return wire_hi;
    }
    if (offset == 0x1e00U) {
        return static_cast<uint32_t>(enabled_ & 0xffffffffU);
    }
    if (offset == 0x1e04U) {
        return static_cast<uint32_t>(enabled_ >> 32);
    }
    if (offset >= 0x3004U && offset < 0x3004U + (kMaxSources * 4U)) {
        const size_t src = (offset - 0x3004U) / 4U + 1U;
        return target_[src];
    }
    if (offset == 0x3000U) {  // genmsi (Busy=0)
        return 0;
    }
    if (offset >= 0x4000U && offset < 0x4000U + (Imsic::kMaxHarts * 32U)) {
        const size_t idc = static_cast<size_t>((offset - 0x4000U) / 32U);
        const uint32_t reg = static_cast<uint32_t>((offset.raw() - 0x4000U) % 32U);
        if (idc < Imsic::kMaxHarts) {
            switch (reg) {
                case 0x00U:
                    return idcs_[idc].idelivery;
                case 0x04U:
                    return idcs_[idc].iforce;
                case 0x08U:
                    return idcs_[idc].ithreshold;
                case 0x18U:  // topi
                    return compute_topi(idc, false);
                case 0x1CU:  // claimi
                    return compute_topi(idc, true);
                default:
                    return 0;
            }
        }
    }
    return 0;
}

void Aplic::write32(simrv::memory::MmioOffset offset, uint32_t val) {
    if (act_test_hooks_ && offset == 0x0008U && machine_ != nullptr) {
        constexpr uint32_t kSetPending = uint32_t{1} << 31U;
        const uint32_t guest_interrupt = val & ~kSetPending;
        if (guest_interrupt > 0 && guest_interrupt < 64) {
            const auto pending_bit = simrv::xlen::CsrValue{1} << guest_interrupt;
            auto& hgeip = machine_->primary_hart().state().hgeip;
            if ((val & kSetPending) != 0) {
                hgeip |= pending_bit;
            } else {
                hgeip &= ~pending_bit;
            }
            return;
        }
    }
    if (act_test_hooks_ && offset == 0x0004U && machine_ != nullptr) {
        constexpr uint32_t kSetPending = uint32_t{1} << 31U;
        const bool asserted = (val & kSetPending) != 0;
        const uint32_t pending_bit = val & ~kSetPending;
        if (std::has_single_bit(pending_bit)) {
            const uint32_t cause = std::countr_zero(pending_bit);
            auto trigger = [&](simrv::core::InterruptType type,
                               simrv::xlen::PrivilegeLevel target_privilege) {
                machine_->set_hart_irq(simrv::xlen::HartId{0}, type, target_privilege, asserted);
            };
            switch (cause) {
                case 1:
                    trigger(simrv::core::InterruptType::Software,
                            simrv::xlen::PrivilegeLevel::Supervisor);
                    return;
                case 3:
                    trigger(simrv::core::InterruptType::Software,
                            simrv::xlen::PrivilegeLevel::Machine);
                    return;
                case 5:
                    trigger(simrv::core::InterruptType::Timer,
                            simrv::xlen::PrivilegeLevel::Supervisor);
                    return;
                case 7:
                    trigger(simrv::core::InterruptType::Timer,
                            simrv::xlen::PrivilegeLevel::Machine);
                    return;
                case 9:
                    trigger(simrv::core::InterruptType::External,
                            simrv::xlen::PrivilegeLevel::Supervisor);
                    return;
                case 11:
                    trigger(simrv::core::InterruptType::External,
                            simrv::xlen::PrivilegeLevel::Machine);
                    return;
                default:
                    break;
            }
        }
    }
    if (offset == 0x0000U) {
        domaincfg_ = 0x80000000U | (val & 0x104U);
        update();
    } else if (offset >= 0x0004U && offset < 0x0004U + (kMaxSources * 4U)) {
        const size_t src = (offset - 0x0004U) / 4U + 1U;
        const bool delegate = (val & 0x400U) != 0 && child_ != nullptr;
        sourcecfg_[src] = delegate ? (0x400U | (val & 0x3FFU)) : (val & 0x7U);
        if (delegate || (sourcecfg_[src] & 0x7U) == 0U || (sourcecfg_[src] & 0x7U) == 1U) {
            pending_ &= ~(1ULL << src);
            if (delegate) {
                enabled_ &= ~(1ULL << src);
            }
            update();
        }
    } else if (offset == 0x1bc0U) {
        mmsiaddrcfg_ = (mmsiaddrcfg_ & 0xffffffff00000000ULL) | static_cast<uint64_t>(val);
    } else if (offset == 0x1bc4U) {
        mmsiaddrcfg_ = (mmsiaddrcfg_ & 0xffffffffULL) | (static_cast<uint64_t>(val) << 32);
    } else if (offset == 0x1bc8U) {
        smsiaddrcfg_ = (smsiaddrcfg_ & 0xffffffff00000000ULL) | static_cast<uint64_t>(val);
    } else if (offset == 0x1bccU) {
        smsiaddrcfg_ = (smsiaddrcfg_ & 0xffffffffULL) | (static_cast<uint64_t>(val) << 32);
    } else if (offset == 0x1c00U) {
        pending_ |= static_cast<uint64_t>(val);
        update();
    } else if (offset == 0x1c04U) {
        pending_ |= (static_cast<uint64_t>(val) << 32);
        update();
    } else if (offset == 0x1cdcU || offset == 0x2000U) {  // setipnum / setipnum_le
        if (val > 0 && val < kMaxSources && (sourcecfg_[val] & 0x400U) == 0) {
            pending_ |= (1ULL << val);
            update();
        }
    } else if (offset == 0x1d00U) {  // in_clrip (clear bits)
        pending_ &= ~(static_cast<uint64_t>(val));
        update();
    } else if (offset == 0x1d04U) {
        pending_ &= ~(static_cast<uint64_t>(val) << 32);
        update();
    } else if (offset == 0x1ddcU) {  // clripnum
        if (val > 0 && val < kMaxSources) {
            pending_ &= ~(1ULL << val);
            update();
        }
    } else if (offset == 0x1e00U) {  // setie
        enabled_ |= static_cast<uint64_t>(val);
        update();
    } else if (offset == 0x1e04U) {
        enabled_ |= (static_cast<uint64_t>(val) << 32);
        update();
    } else if (offset == 0x1edcU) {  // setienum
        if (val > 0 && val < kMaxSources) {
            enabled_ |= (1ULL << val);
            update();
        }
    } else if (offset == 0x1f00U) {  // clr_ie
        enabled_ &= ~(static_cast<uint64_t>(val));
        update();
    } else if (offset == 0x1f04U) {
        enabled_ &= ~(static_cast<uint64_t>(val) << 32);
        update();
    } else if (offset == 0x1fdcU) {  // clrienum
        if (val > 0 && val < kMaxSources) {
            enabled_ &= ~(1ULL << val);
            update();
        }
    } else if (offset == 0x3000U) {  // genmsi
        const bool msi_mode = (domaincfg_ & 0x04U) != 0;
        if (msi_mode && imsic_ != nullptr) {
            const size_t hart_idx = (val >> 18) & 0x3fffU;
            const uint32_t eiid = val & 0x7ffU;
            if (eiid > 0) {
                imsic_->trigger_msi(simrv::xlen::HartId{static_cast<uint32_t>(hart_idx)},
                                    simrv::xlen::InterruptSourceId{eiid});
            }
        }
    } else if (offset >= 0x3004U && offset < 0x3004U + (kMaxSources * 4U)) {
        const size_t src = (offset - 0x3004U) / 4U + 1U;
        target_[src] = val;
    } else if (offset >= 0x4000U && offset < 0x4000U + (Imsic::kMaxHarts * 32U)) {
        const size_t idc = static_cast<size_t>((offset - 0x4000U) / 32U);
        const uint32_t reg = static_cast<uint32_t>((offset.raw() - 0x4000U) % 32U);
        if (idc < Imsic::kMaxHarts) {
            idcs_[idc].configured = true;
            switch (reg) {
                case 0x00U:
                    idcs_[idc].idelivery = val & 1U;
                    update();
                    break;
                case 0x04U:
                    idcs_[idc].iforce = val & 1U;
                    update();
                    break;
                case 0x08U:
                    idcs_[idc].ithreshold = val & 0xffU;
                    update();
                    break;
                default:
                    break;
            }
        }
    }
}

void Aplic::set_irq(simrv::xlen::InterruptSourceId irq_source, bool active) {
    if (irq_source == 0 || irq_source >= kMaxSources) {
        return;
    }
    if ((sourcecfg_[irq_source] & 0x400U) != 0 && child_ != nullptr) {
        child_->set_irq(irq_source, active);
        return;
    }
    const uint32_t sm = sourcecfg_[irq_source] & 0x7U;
    if (sm == 1U) {  // Detached
        return;
    }
    const bool prev = input_wires_[irq_source];
    input_wires_[irq_source] = active;
    if (sm == 5U) {  // Edge0 (falling edge)
        if (prev && !active) {
            pending_ |= (1ULL << irq_source);
        }
    } else if (sm == 7U) {  // Level0 (active low)
        if (!active) {
            pending_ |= (1ULL << irq_source);
        } else {
            pending_ &= ~(1ULL << irq_source);
        }
    } else if (sm == 6U) {  // Level1 (active high)
        if (active) {
            pending_ |= (1ULL << irq_source);
        } else {
            pending_ &= ~(1ULL << irq_source);
        }
    } else {
        if (active) {
            pending_ |= (1ULL << irq_source);
        }
    }
    update();
}

auto Aplic::compute_topi(size_t hart_idx, bool claim) -> uint32_t {
    if (hart_idx >= Imsic::kMaxHarts || (domaincfg_ & 0x100U) == 0 || (domaincfg_ & 0x04U) != 0) {
        return 0;
    }
    const auto& idc = idcs_[hart_idx];
    if (idc.configured && idc.idelivery == 0) {
        return 0;
    }
    uint32_t best_src = 0;
    uint32_t best_prio = 0xffU;
    for (size_t src = 1; src < kMaxSources; ++src) {
        if ((pending_ & (1ULL << src)) == 0 || (enabled_ & (1ULL << src)) == 0) {
            continue;
        }
        const uint32_t tgt = target_[src];
        const size_t target_hart = (tgt >> 18) & 0x3fffU;
        if (target_hart != hart_idx) {
            continue;
        }
        uint32_t prio = tgt & 0xffU;
        if (prio == 0) {
            prio = 1U;
        }
        if (idc.configured && idc.ithreshold != 0 && prio >= idc.ithreshold) {
            continue;
        }
        if (best_src == 0 || prio < best_prio) {
            best_src = static_cast<uint32_t>(src);
            best_prio = prio;
        }
    }
    if (best_src == 0) {
        return 0;
    }
    if (claim) {
        pending_ &= ~(1ULL << best_src);
        update();
    }
    return (best_src << 16U) | best_prio;
}

void Aplic::update() {
    core::IInterruptController* target_sink = sink_;
    if (target_sink == nullptr && machine_ != nullptr) {
        target_sink = machine_;
    }
    const size_t num_harts = (machine_ != nullptr) ? machine_->num_harts() : 1;
    const auto priv_level = (priv_ == Privilege::Machine) ? simrv::xlen::PrivilegeLevel::Machine
                                                          : simrv::xlen::PrivilegeLevel::Supervisor;

    if ((domaincfg_ & 0x100U) == 0) {  // Delivery disabled
        if (target_sink != nullptr) {
            for (size_t h = 0; h < num_harts; ++h) {
                target_sink->set_hart_irq(simrv::xlen::HartId{static_cast<uint32_t>(h)},
                                          core::InterruptType::External, priv_level, false);
            }
        }
        return;
    }

    const bool msi_mode = (domaincfg_ & 0x04U) != 0;
    std::array<bool, Imsic::kMaxHarts> hart_asserted{};

    for (size_t src = 1; src < kMaxSources; ++src) {
        if ((pending_ & (1ULL << src)) != 0 && (enabled_ & (1ULL << src)) != 0) {
            if (msi_mode && imsic_ != nullptr) {
                const uint32_t tgt = target_[src];
                const size_t hart_idx = (tgt >> 18) & 0x3fffU;
                const uint32_t eiid = tgt & 0x7ffU;
                imsic_->trigger_msi(
                    simrv::xlen::HartId{static_cast<uint32_t>(hart_idx)},
                    eiid ? simrv::xlen::InterruptSourceId{eiid}
                         : simrv::xlen::InterruptSourceId{static_cast<uint32_t>(src)});
                pending_ &= ~(1ULL << src);  // In MSI mode, message has been dispatched
            } else if (!msi_mode) {
                const uint32_t tgt = target_[src];
                const size_t hart_idx = (tgt >> 18) & 0x3fffU;
                if (hart_idx < Imsic::kMaxHarts) {
                    hart_asserted[hart_idx] = true;
                }
            }
        }
    }

    if (!msi_mode && target_sink != nullptr) {
        for (size_t h = 0; h < num_harts; ++h) {
            bool assert_line = hart_asserted[h];
            if (h < Imsic::kMaxHarts && idcs_[h].configured) {
                assert_line = (idcs_[h].idelivery != 0) &&
                              (idcs_[h].iforce != 0 || compute_topi(h, false) != 0);
            }
            target_sink->set_hart_irq(simrv::xlen::HartId{static_cast<uint32_t>(h)},
                                      core::InterruptType::External, priv_level, assert_line);
        }
    }
}

}  // namespace simrv::device

// Consolidated test sections; each keeps its original checks and exit status.
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>

#include "simrv/core/Cpu.hpp"
#include "simrv/core/Machine.hpp"
#include "simrv/core/Pmp.hpp"
#include "simrv/isa/Priv.hpp"
#include "simrv/memory/MemoryAccess.hpp"
#include "simrv/memory/MemorySubsystem.hpp"
#include "simrv/memory/MemoryUtil.hpp"
#include "simrv/memory/Mmu.hpp"
#include "simrv/xlen/AddressTypes.hpp"
#include "simrv/xlen/RegisterTypes.hpp"

namespace section_0 {

namespace {

template <typename Address>
concept PmpAddress = requires(const simrv::core::ArchState& state, Address address) {
    simrv::core::pmp::check_access(state, address, 4, simrv::core::PmpAccessType::Read);
};
static_assert(PmpAddress<simrv::xlen::PhysAddr>);
static_assert(!PmpAddress<simrv::xlen::VirtAddr>);
static_assert(!PmpAddress<simrv::xlen::Address>);

auto failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void test_pmp_matching_modes() {
    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Supervisor;

    // Default: No PMP entries active -> All S-mode accesses allowed
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80000000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "Default: Empty PMP allows S-mode read");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80000000}, 4,
                                          simrv::core::PmpAccessType::Execute),
           "Default: Empty PMP allows S-mode execute");

    // 1. NA4 mode at 0x80001000 (4-byte range [0x80001000, 0x80001004))
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(0x80001000 >> 2);
    state.pmpcfg[0] =
        simrv::core::pmp::kPmpModeNa4 | simrv::core::pmp::kPmpR | simrv::core::pmp::kPmpX;
    state.refresh_pmp_status();

    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "NA4: Read inside NA4 region allowed");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Execute),
           "NA4: Execute inside NA4 region allowed");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                           simrv::core::PmpAccessType::Write),
           "NA4: Write without W bit denied");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001004}, 4,
                                           simrv::core::PmpAccessType::Read),
           "NA4: Access outside configured regions denied in S-mode");

    // 2. TOR mode: Entry 1 with TOR mode spanning [0x80001000, 0x80002000)
    // Entry 0 pmpaddr was 0x80001000 >> 2. Entry 1 pmpaddr is 0x80002000 >> 2.
    state.pmpaddr[1] = static_cast<simrv::xlen::Address>(0x80002000 >> 2);
    state.pmpcfg[1] =
        simrv::core::pmp::kPmpModeTor | simrv::core::pmp::kPmpR | simrv::core::pmp::kPmpW;
    state.refresh_pmp_status();

    // Lower-numbered entry 0 takes priority for [0x80001000, 0x80001004)
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                           simrv::core::PmpAccessType::Write),
           "Priority: Entry 0 has priority over Entry 1 on overlapping base");
    // Entry 1 covers [0x80001004, 0x80002000)
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001004}, 4,
                                          simrv::core::PmpAccessType::Write),
           "TOR: Write within entry 1 range allowed");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001004}, 4,
                                           simrv::core::PmpAccessType::Execute),
           "TOR: Execute without X bit denied in entry 1 range");

    // 3. NAPOT mode: Entry 2 64KB region at 0x80010000
    // 64KB = 2^16 bytes. NAPOT: t = 13 trailing ones in pmpaddr
    const uint64_t napot_64k = (0x80010000ULL >> 2) | ((1ULL << 13) - 1);
    state.pmpaddr[2] = static_cast<simrv::xlen::Address>(napot_64k);
    state.pmpcfg[2] = simrv::core::pmp::kPmpModeNapot | simrv::core::pmp::kPmpR |
                      simrv::core::pmp::kPmpW | simrv::core::pmp::kPmpX;
    state.refresh_pmp_status();

    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80010000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "NAPOT: Read at start of 64KB range allowed");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x8001FFFC}, 4,
                                          simrv::core::PmpAccessType::Write),
           "NAPOT: Write at end of 64KB range allowed");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80018000}, 4,
                                          simrv::core::PmpAccessType::Execute),
           "NAPOT: Execute in middle of 64KB range allowed");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80020000}, 4,
                                           simrv::core::PmpAccessType::Read),
           "NAPOT: Access past 64KB boundary denied");
}

void test_pmp_partial_overlap() {
    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Supervisor;

    // PMP entry 0: NA4 at 0x80001000 ([0x80001000, 0x80001004)) with RWX
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(0x80001000 >> 2);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeNa4 | simrv::core::pmp::kPmpR |
                      simrv::core::pmp::kPmpW | simrv::core::pmp::kPmpX;
    state.refresh_pmp_status();

    // 8-byte access at 0x80001000 spans [0x80001000, 0x80001008), partially outside [0x80001000,
    // 0x80001004) Per RISC-V Spec: partial overlap must fail immediately!
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 8,
                                           simrv::core::PmpAccessType::Read),
           "Partial overlap: 8-byte read across 4-byte PMP boundary fails");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80000FFE}, 4,
                                           simrv::core::PmpAccessType::Read),
           "Partial overlap: Read crossing into start of PMP region fails");
}

void test_pmp_overflowing_request() {
    simrv::core::pmp::PmpRange range{.base = 0x8000, .limit = 0x10000};
    const auto max_address = std::numeric_limits<uint64_t>::max();
    expect(!range.contains(max_address - 1, 4),
           "PmpRange rejects a request whose end wraps past the address limit");
    expect(!range.overlaps(max_address - 1, 4),
           "PmpRange does not treat an overflowing request as a low-address overlap");

    simrv::core::pmp::PmpRange full_range{.full_range = true};
    expect(!full_range.contains(max_address, 2),
           "Full PmpRange rejects a request that overflows the address limit");

    if constexpr (simrv::xlen::kIsXLen64) {
        simrv::core::ArchState state{};
        state.priv = simrv::xlen::PrivilegeLevel::Supervisor;
        state.pmpaddr[0] = 0x8000 >> 2;
        state.pmpcfg[0] = simrv::core::pmp::kPmpModeNa4 | simrv::core::pmp::kPmpR;
        state.refresh_pmp_status();
        expect(!simrv::core::pmp::check_access(
                   state, simrv::xlen::PhysAddr{static_cast<simrv::xlen::Address>(max_address - 1)},
                   4, simrv::core::PmpAccessType::Read),
               "PMP denies an RV64 access whose address range wraps");
    }
}

void test_pmp_machine_mode_and_locks() {
    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Machine;

    // Entry 0: NA4 at 0x80001000 with NO permissions, unlocked (L = 0)
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(0x80001000 >> 2);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeNa4;  // No R, W, X
    state.refresh_pmp_status();

    // In M-mode with L = 0, access bypasses PMP
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "M-mode bypasses unlocked PMP entry");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Write),
           "M-mode bypasses unlocked PMP entry for write");

    // Lock entry 0 (L = 1)
    state.pmpcfg[0] |= simrv::core::pmp::kPmpL;
    state.refresh_pmp_status();

    // Now in M-mode, locked entry 0 enforces permissions (denies read/write since R=0, W=0)
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                           simrv::core::PmpAccessType::Read),
           "Locked PMP entry enforces permission in M-mode");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                           simrv::core::PmpAccessType::Write),
           "Locked PMP entry denies write in M-mode without W flag");

    // Add Read permission to locked entry
    state.pmpcfg[0] |= simrv::core::pmp::kPmpR;
    state.refresh_pmp_status();
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "Locked PMP entry permits read in M-mode when R flag is set");
}

void test_pmp_csr_locking_and_updates() {
    auto cpu_storage = std::make_unique<simrv::core::CPU>();
    auto& cpu = *cpu_storage;
    cpu.reset();

    // Write pmpcfg0 and pmpaddr0
    const simrv::xlen::Address test_addr = 0x80001000 >> 2;
    auto res_addr =
        cpu.write_csr(simrv::xlen::CsrNumber{0x3B0}, static_cast<simrv::xlen::CsrValue>(test_addr));
    expect(res_addr.has_value(), "Write to pmpaddr0 succeeded");

    // Write pmpcfg0 with L = 1, NA4, R
    const simrv::xlen::CsrValue cfg_val =
        simrv::core::pmp::kPmpL | simrv::core::pmp::kPmpModeNa4 | simrv::core::pmp::kPmpR;
    auto res_cfg = cpu.write_csr(simrv::xlen::CsrNumber{0x3A0}, cfg_val);
    expect(res_cfg.has_value(), "Write to pmpcfg0 succeeded");

    // Verify written values
    auto read_addr = cpu.read_csr(simrv::xlen::CsrNumber{0x3B0});
    expect(read_addr.has_value() && *read_addr == test_addr, "Read pmpaddr0 matches written value");
    auto read_cfg = cpu.read_csr(simrv::xlen::CsrNumber{0x3A0});
    expect(read_cfg.has_value() && (*read_cfg & 0xFF) == cfg_val,
           "Read pmpcfg0 matches written value with L=1");

    // Attempt to write locked pmpaddr0 - should be ignored
    (void)cpu.write_csr(simrv::xlen::CsrNumber{0x3B0},
                        static_cast<simrv::xlen::CsrValue>(0x90000000 >> 2));
    read_addr = cpu.read_csr(simrv::xlen::CsrNumber{0x3B0});
    expect(read_addr.has_value() && *read_addr == test_addr,
           "Locked pmpaddr0 ignored subsequent write");

    // Attempt to write locked pmpcfg0 - should be ignored
    (void)cpu.write_csr(simrv::xlen::CsrNumber{0x3A0}, 0);
    read_cfg = cpu.read_csr(simrv::xlen::CsrNumber{0x3A0});
    expect(read_cfg.has_value() && (*read_cfg & 0xFF) == cfg_val,
           "Locked pmpcfg0 ignored subsequent write");
}

void test_pmp_mmu_page_walk() {
    std::array<simrv::xlen::Byte, 64 * 1024> memory{};
    const simrv::xlen::Address dram_base = 0x80000000;
    const simrv::xlen::Address dram_size = memory.size();
    simrv::Mmu mmu(memory.data(), simrv::xlen::PhysAddr{dram_base}, dram_size);

    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Supervisor;

    const simrv::xlen::Word root_ppn = dram_base >> 12;
    simrv::xlen::Word satp = 0;
    if constexpr (simrv::xlen::kIsXLen64) {
        satp = (8ULL << 60) | root_ppn;  // Sv39
    } else {
        satp = (1ULL << 31) | root_ppn;  // Sv32
    }

    // Configure PMP to DENY read on page table memory at 0x80000000 (TOR [0x80000000, 0x80001000)
    // no R)
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(dram_base >> 2);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeTor;  // [0, dram_base) no perms

    state.pmpaddr[1] = static_cast<simrv::xlen::Address>((dram_base + 0x1000) >> 2);
    state.pmpcfg[1] = simrv::core::pmp::kPmpModeTor;  // [dram_base, dram_base + 0x1000) no R/W/X
    state.refresh_pmp_status();

    // Attempt page walk: Reading PTE at 0x80000000 should fail PMP check and return Access Fault
    // (FaultLoad)
    auto result = mmu.translate(simrv::xlen::VirtAddr{0x10000}, simrv::PteAccess::Read,
                                simrv::xlen::PrivilegeLevel::Supervisor, 0, satp,
                                simrv::xlen::kXLenBits, true, &state);
    expect(!result.has_value(), "Page walk across PMP-prohibited PTE fails");
    if (!result.has_value()) {
        expect(result.error() == ExceptionCode::FaultLoad,
               "PMP failure during page walk raises Load Access Fault (FaultLoad)");
    }
}

void test_smepmp_status_tracking() {
    auto cpu_storage = std::make_unique<simrv::core::CPU>();
    auto& cpu = *cpu_storage;
    cpu.reset();

    expect(!cpu.state().has_locked_pmp, "Initial has_locked_pmp is false");

    // Write mseccfg with MML = 1 (bit 0)
    auto res = cpu.write_csr(simrv::xlen::CsrNumber{0x747}, 1);
    expect(res.has_value(), "Write to mseccfg succeeded");
    expect((cpu.state().mseccfg & 1u) == 1u, "cpu.state().mseccfg updated with MML=1");
    expect(cpu.state().has_locked_pmp, "Writing mseccfg with MML=1 sets has_locked_pmp to true");

    // Smepmp MML/MMWP bits 0..2 are sticky
    auto res_clear = cpu.write_csr(simrv::xlen::CsrNumber{0x747}, 0);
    expect(res_clear.has_value(), "Write to mseccfg succeeded");
    expect((cpu.state().mseccfg & 1u) == 1u, "mseccfg MML bit is sticky and remains set");
    expect(cpu.state().has_locked_pmp, "has_locked_pmp remains true due to sticky MML");
}

}  // namespace

int run() {
    std::cout << "Running PmpTests...\n";
    test_pmp_matching_modes();
    test_pmp_partial_overlap();
    test_pmp_overflowing_request();
    test_pmp_machine_mode_and_locks();
    test_pmp_csr_locking_and_updates();
    test_smepmp_status_tracking();
    test_pmp_mmu_page_walk();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed.\n";
        return EXIT_FAILURE;
    }
    std::cout << "All PmpTests passed successfully!\n";
    return EXIT_SUCCESS;
}

}  // namespace section_0
#undef TEST_CHECK

namespace section_1 {
/**
 * @file PrivilegeMemoryAuditTests.cpp
 * @brief Regression test suite for RISC-V Privileged Architecture and Memory Access audit.
 */

namespace {

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

// 1. PMP 2GB NAPOT mapping in high memory (0x80000000..0xFFFFFFFF) does not wrap to 0 in RV32
void test_pmp_rv32_2gb_napot_wrap() {
    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Supervisor;

    // NAPOT 2GB region at 0x80000000.
    // 2GB = 2^31 bytes -> t = 31 - 3 = 28 trailing ones in pmpaddr
    const uint64_t napot_2gb = (0x80000000ULL >> 2) | ((1ULL << 28) - 1);
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(napot_2gb);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeNapot | simrv::core::pmp::kPmpR |
                      simrv::core::pmp::kPmpW | simrv::core::pmp::kPmpX;
    state.refresh_pmp_status();

    // In RV32, base (0x80000000) + size (0x80000000) would wrap to 0 if evaluated as uint32_t.
    // With 64-bit bounds, it covers [0x80000000, 0x100000000).
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80000000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "PMP NAPOT 2GB: Read at base (0x80000000) matches and succeeds");
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Write),
           "PMP NAPOT 2GB: Write in middle of 2GB range succeeds");
    expect(
        simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0xFFFFFFFC}, 4,
                                       simrv::core::PmpAccessType::Execute),
        "PMP NAPOT 2GB: Execute at end of 32-bit address space (0xFFFFFFFC) succeeds without wrap");
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x7FFFFFFC}, 4,
                                           simrv::core::PmpAccessType::Read),
           "PMP NAPOT 2GB: Access outside 2GB region (0x7FFFFFFC) is denied in S-mode");
}

// 2. MPRV is gated strictly on M-mode execution
void test_pmp_mprv_only_in_m_mode() {
    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::Supervisor;
    // Set MPRV = 1, but MPP = User (0)
    state.mstatus = std::to_underlying(simrv::core::MstatusBit::Mprv);

    // Entry 0: NA4 at 0x80001000 with Read permission for Supervisor, but NO permissions for User
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(0x80001000 >> 2);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeNa4 | simrv::core::pmp::kPmpR;
    state.refresh_pmp_status();

    // Since state.priv is Supervisor (not Machine), MPRV must be ignored.
    // The access should evaluate as Supervisor (permitted) rather than MPP (User, denied).
    expect(simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                          simrv::core::PmpAccessType::Read),
           "MPRV is ignored outside Machine mode; S-mode access uses S-mode privilege");

    // Switch to Machine mode with MPRV=1, MPP=User:
    state.priv = simrv::xlen::PrivilegeLevel::Machine;
    // With MPRV=1 in Machine mode, data access effective privilege becomes MPP (User).
    // User mode access outside permitted regions (or without user permission) must fail:
    expect(!simrv::core::pmp::check_access(state, simrv::xlen::PhysAddr{0x80001000}, 4,
                                           simrv::core::PmpAccessType::Write),
           "MPRV in M-mode enforces MPP (User) and denies ungranted write");
}

// 3. Hardware page-table walk accesses PTEs using Supervisor privilege
void test_mmu_page_walk_uses_supervisor_pmp() {
    std::array<simrv::xlen::Byte, 64 * 1024> memory{};
    const simrv::xlen::Address dram_base = 0x80000000;
    const simrv::xlen::Address dram_size = memory.size();
    simrv::Mmu mmu(memory.data(), simrv::xlen::PhysAddr{dram_base}, dram_size);

    simrv::core::ArchState state{};
    state.priv = simrv::xlen::PrivilegeLevel::User;

    const simrv::xlen::Word root_ppn = dram_base >> 12;
    simrv::xlen::Word satp = 0;
    if constexpr (simrv::xlen::kIsXLen64) {
        satp = (8ULL << 60) | root_ppn;  // Sv39
    } else {
        satp = (1ULL << 31) | root_ppn;  // Sv32
    }

    // Set up a valid identity leaf PTE in page table at dram_base
    // In Sv32: PTE = (PPN << 10) | V | R | W | U
    // In Sv64: PTE = (PPN << 10) | V | R | W | U
    const simrv::xlen::Word leaf_pte = (root_ppn << 10) | simrv::PteFlag::V | simrv::PteFlag::R |
                                       simrv::PteFlag::W | simrv::PteFlag::U;
    if constexpr (simrv::xlen::kIsXLen64) {
        // Sv39 root table level 2 -> setup pointing to leaf
        auto* table = reinterpret_cast<uint64_t*>(memory.data());
        table[0] = leaf_pte;
    } else {
        auto* table = reinterpret_cast<uint32_t*>(memory.data());
        table[0] = static_cast<uint32_t>(leaf_pte);
    }

    // Configure PMP: TOR entry allowing S-mode to read page table memory [dram_base, dram_base +
    // 0x1000), but not granting permissions to U-mode outside.
    state.pmpaddr[0] = static_cast<simrv::xlen::Address>(dram_base >> 2);
    state.pmpcfg[0] = simrv::core::pmp::kPmpModeTor;  // [0, dram_base) no perms

    state.pmpaddr[1] = static_cast<simrv::xlen::Address>((dram_base + 0x1000) >> 2);
    state.pmpcfg[1] = simrv::core::pmp::kPmpModeTor | simrv::core::pmp::kPmpR |
                      simrv::core::pmp::kPmpW;  // S-mode R/W
    state.refresh_pmp_status();

    // The user initiates address translation.
    // The page-table walker MUST evaluate the PTE fetch under Supervisor mode.
    auto walk_res = mmu.begin_page_walk(simrv::xlen::VirtAddr{0}, simrv::PteAccess::Read,
                                        simrv::xlen::PrivilegeLevel::User, 0, satp,
                                        simrv::xlen::kXLenBits, false, &state);
    expect(walk_res.status == simrv::PageWalkStatus::ReadPte,
           "Page-table walker successfully reads PTE using implicit Supervisor PMP privilege");
}

// 4. Reserved PTE encodings in translation Step 4
void test_mmu_reserved_pte_rejection() {
    simrv::PteView reserved_leaf{.raw = std::to_underlying(simrv::PteFlag::V | simrv::PteFlag::W)};
    expect(reserved_leaf.is_reserved_encoding(), "PTE with R=0, W=1 is identified as reserved");
    expect(!reserved_leaf.is_leaf(), "PTE with R=0, W=1 is not a valid leaf");
    expect(!reserved_leaf.is_table_pointer(), "PTE with R=0, W=1 is not a valid table pointer");

    // Non-leaf pointer with U bit or A bit set
    simrv::PteView table_ptr_user{.raw = std::to_underlying(simrv::PteFlag::V | simrv::PteFlag::U)};
    expect(table_ptr_user.is_table_pointer(), "Table pointer has R=0, W=0, X=0");
    expect(table_ptr_user.table_pointer_has_reserved_bits(),
           "Table pointer with U=1 is flagged as having reserved bits");

    simrv::PteView table_ptr_clean{.raw = std::to_underlying(simrv::PteFlag::V)};
    expect(table_ptr_clean.is_table_pointer(), "Clean table pointer has V=1, R=W=X=0");
    expect(!table_ptr_clean.table_pointer_has_reserved_bits(),
           "Clean table pointer has no reserved bits");
}

// 5. Bare-metal AMO natural alignment check
void test_baremetal_amo_alignment() {
    using simrv::isa::Funct3;
    expect(!simrv::isa::amo_address_aligned(simrv::xlen::VirtAddr{0x80000001}, Funct3::Lw),
           "Word AMO address 0x80000001 is misaligned");
    expect(simrv::isa::amo_address_aligned(simrv::xlen::VirtAddr{0x80000004}, Funct3::Lw),
           "Word AMO address 0x80000004 is naturally aligned");
    if constexpr (simrv::xlen::kIsXLen64) {
        expect(!simrv::isa::amo_address_aligned(simrv::xlen::VirtAddr{0x80000004}, Funct3::Ld),
               "Doubleword AMO address 0x80000004 is misaligned for 8-byte access");
        expect(simrv::isa::amo_address_aligned(simrv::xlen::VirtAddr{0x80000008}, Funct3::Ld),
               "Doubleword AMO address 0x80000008 is naturally aligned");
    }
}

// 6. AMO dual Read + Write PMP validation
void test_amo_pmp_dual_permission() {
    using simrv::core::has_access;
    using simrv::core::PmpAccessType;

    const auto read_only = PmpAccessType::Read;
    const auto read_write = PmpAccessType::Read | PmpAccessType::Write;

    expect(has_access(read_write, PmpAccessType::Read), "ReadWrite grants Read");
    expect(has_access(read_write, PmpAccessType::Write), "ReadWrite grants Write");
    expect(has_access(read_write, read_write), "ReadWrite grants ReadWrite");
    expect(!has_access(read_only, read_write), "ReadOnly fails to grant ReadWrite for AMOs");
}

// 7. PMP Range arithmetic with 64-bit boundaries
void test_pmp_range_arithmetic() {
    simrv::core::pmp::PmpRange r{};
    r.base = 0x80000000ULL;
    r.limit = 0x100000000ULL;  // 2GB span starting at 0x80000000

    expect(r.contains(0x80000000ULL, 4), "PmpRange contains start of 2GB range");
    expect(r.contains(0xFFFFFFFCULL, 4), "PmpRange contains end of 2GB range");
    expect(!r.contains(0x7FFFFFFCULL, 4), "PmpRange rejects address below base");
    expect(!r.overlaps(0x7FFFFFFCULL, 4), "PmpRange does not overlap address below base");
    expect(r.partial_overlap(0x7FFFFFFEULL, 4),
           "PmpRange detects partial overlap straddling base boundary");
}

// 8. Global page (G-bit) semantics in Hardware TLB
void test_tlb_global_mappings() {
    simrv::core::Tlb tlb{};
    constexpr simrv::xlen::Address kVaddr = 0x10000;
    constexpr simrv::xlen::Address kPaddr = 0x80000000;
    constexpr Asid kAsid1 = 1;
    constexpr Asid kAsid2 = 2;

    // Insert a global data translation under ASID 1
    tlb.insert_data_r(simrv::xlen::VirtAddr{kVaddr}, simrv::xlen::PhysAddr{kPaddr}, kAsid1,
                      simrv::xlen::PrivilegeLevel::Supervisor,
                      /*global=*/true);

    // 1. Hit under different ASID (ASID 2)
    auto* hit = tlb.lookup_data_r(simrv::xlen::VirtAddr{kVaddr}, kAsid2,
                                  simrv::xlen::PrivilegeLevel::Supervisor);
    expect(hit != nullptr, "TLB global entry hits under different ASID");
    if (hit) {
        expect(hit->global, "TLB entry global flag is set");
        expect(hit->p_addr == kPaddr, "TLB entry physical address matches");
    }

    // 2. SFENCE.VMA with ASID=1 must NOT flush global entries
    tlb.flush_selective(simrv::core::TlbFlushFilter{.vaddr = std::nullopt, .asid = kAsid1});
    expect(tlb.lookup_data_r(simrv::xlen::VirtAddr{kVaddr}, kAsid2,
                             simrv::xlen::PrivilegeLevel::Supervisor) != nullptr,
           "ASID-filtered TLB flush preserves global entry");

    // 3. SFENCE.VMA with vaddr and ASID=1 must NOT flush global entries
    tlb.flush_selective(
        simrv::core::TlbFlushFilter{.vaddr = simrv::xlen::VirtAddr{kVaddr}, .asid = kAsid1});
    expect(tlb.lookup_data_r(simrv::xlen::VirtAddr{kVaddr}, kAsid2,
                             simrv::xlen::PrivilegeLevel::Supervisor) != nullptr,
           "Page-specific ASID-filtered TLB flush preserves global entry");

    // 4. SFENCE.VMA with vaddr and NO ASID flushes global entry
    tlb.flush_selective(
        simrv::core::TlbFlushFilter{.vaddr = simrv::xlen::VirtAddr{kVaddr}, .asid = std::nullopt});
    expect(tlb.lookup_data_r(simrv::xlen::VirtAddr{kVaddr}, kAsid2,
                             simrv::xlen::PrivilegeLevel::Supervisor) == nullptr,
           "Global vaddr flush invalidates global TLB entry");
}

// 9. Global page (G-bit) semantics in Fast-Path Soft TLB
void test_soft_tlb_global_mappings() {
    auto cpu_storage = std::make_unique<simrv::core::CPU>();
    auto& cpu = *cpu_storage;
    constexpr simrv::xlen::Address kVaddr = 0x20000;
    constexpr simrv::xlen::PhysAddr kPaddr{0x80020000};
    constexpr simrv::xlen::Address kVpn = kVaddr >> 12;
    constexpr Asid kAsid1 = 1;
    constexpr Asid kAsid2 = 2;

    const size_t idx = simrv::core::CPU::soft_tlb_index(kVpn);
    cpu.soft_tlb_read[idx].set(kVpn, kAsid1, simrv::xlen::PrivilegeLevel::Supervisor,
                               cpu.soft_tlb_epoch, kPaddr, nullptr, /*is_global=*/true);

    // 1. Matches under different ASID
    expect(cpu.soft_tlb_read[idx].matches(kVpn, kAsid2, simrv::xlen::PrivilegeLevel::Supervisor,
                                          cpu.soft_tlb_epoch),
           "Soft TLB global entry matches under different ASID");

    // 2. ASID flush preserves global entry
    cpu.soft_tlb_flush_selective(
        simrv::core::TlbFlushFilter{.vaddr = std::nullopt, .asid = kAsid1});
    expect(cpu.soft_tlb_read[idx].matches(kVpn, kAsid2, simrv::xlen::PrivilegeLevel::Supervisor,
                                          cpu.soft_tlb_epoch),
           "ASID-filtered soft TLB flush preserves global entry");

    // 3. Page-specific ASID flush preserves global entry
    cpu.soft_tlb_flush_selective(
        simrv::core::TlbFlushFilter{.vaddr = simrv::xlen::VirtAddr{kVaddr}, .asid = kAsid1});
    expect(cpu.soft_tlb_read[idx].matches(kVpn, kAsid2, simrv::xlen::PrivilegeLevel::Supervisor,
                                          cpu.soft_tlb_epoch),
           "Page-specific ASID-filtered soft TLB flush preserves global entry");

    // 4. Page-specific flush without ASID invalidates global entry
    cpu.soft_tlb_flush_selective(
        simrv::core::TlbFlushFilter{.vaddr = simrv::xlen::VirtAddr{kVaddr}, .asid = std::nullopt});
    expect(!cpu.soft_tlb_read[idx].matches(kVpn, kAsid2, simrv::xlen::PrivilegeLevel::Supervisor,
                                           cpu.soft_tlb_epoch),
           "Page-specific flush without ASID invalidates soft TLB global entry");
}

void test_soft_tlb_rejects_vpns_outside_compact_tag() {
    simrv::core::SoftTlbEntry entry;
    std::array<simrv::xlen::Byte, 256> host_page{};
    constexpr simrv::xlen::VpnIndex kVpn = 0x12345;
    constexpr simrv::xlen::VpnIndex kUnrepresentableVpn = (simrv::xlen::VpnIndex{1} << 46U) | kVpn;
    constexpr simrv::xlen::PrivilegeLevel kPrivilege = simrv::xlen::PrivilegeLevel::Supervisor;
    constexpr uint64_t kAsid = 3;
    constexpr uint32_t kEpoch = 7;

    entry.set(kVpn, kAsid, kPrivilege, kEpoch, simrv::xlen::PhysAddr{0x80012000}, host_page.data());
    expect(entry.matches(kVpn, kAsid, kPrivilege, kEpoch),
           "Soft TLB caches a VPN within its compact tag width");
    expect(entry.host_ptr(simrv::xlen::VirtAddr{(kVpn << 12U) | 0x40U}) == host_page.data() + 0x40U,
           "Soft TLB host pointer preserves the page offset");
    expect(!entry.matches(kUnrepresentableVpn, kAsid, kPrivilege, kEpoch),
           "Soft TLB rejects high VPNs instead of aliasing a low VPN");

    entry.set(kUnrepresentableVpn, kAsid, kPrivilege, kEpoch, simrv::xlen::PhysAddr{0x90012000},
              host_page.data());
    expect(entry.matches(kVpn, kAsid, kPrivilege, kEpoch),
           "Unrepresentable VPN insertion leaves the valid low VPN entry intact");
    expect(!entry.matches(kUnrepresentableVpn, kAsid, kPrivilege, kEpoch),
           "Unrepresentable VPN insertion cannot create a compact-tag alias");
}

// 8. Strong typing & operator overloading enhancements
void test_strong_typing_and_operators() {
    using ::ExceptionCode;
    using ::PmpMode;
    using ::PmpPermission;
    using simrv::core::MipBit;
    using simrv::core::MstatusBit;
    using simrv::core::pmp::PmpConfigEntry;
    using simrv::isa::FflagsBit;

    // A. MstatusBit and MipBit bitwise operators
    const auto mstatus_bits = MstatusBit::Mie | MstatusBit::Mpie;
    expect((mstatus_bits & MstatusBit::Mie) != 0, "MstatusBit bitwise OR and AND work");
    expect((mstatus_bits & MstatusBit::Mprv) == 0, "MstatusBit bitwise filtering works");

    simrv::xlen::CsrValue mstatus = 0;
    mstatus |= MstatusBit::Mie;
    mstatus |= MstatusBit::Mprv;
    expect((mstatus & MstatusBit::Mie) != 0, "CsrValue |= MstatusBit works");
    expect((mstatus & MstatusBit::Mprv) != 0, "CsrValue & MstatusBit works");
    mstatus &= ~MstatusBit::Mie;
    expect((mstatus & MstatusBit::Mie) == 0, "CsrValue &= ~MstatusBit works");
    expect((mstatus & MstatusBit::Mprv) != 0, "Mprv is preserved after clearing Mie");

    const auto mip_bits = MipBit::Mtip | MipBit::Msip;
    expect((mip_bits & MipBit::Mtip) != 0, "MipBit bitwise operators work");

    // B. ExceptionCode and TrapCause comparisons and conversions
    const simrv::xlen::TrapCause cause_illegal = to_trap_cause(ExceptionCode::IllegalInstruction);
    expect(cause_illegal == ExceptionCode::IllegalInstruction,
           "TrapCause compares equal to matching ExceptionCode");
    expect(cause_illegal != ExceptionCode::Breakpoint,
           "TrapCause compares not equal to different ExceptionCode");
    expect(ExceptionCode::IllegalInstruction == cause_illegal,
           "Symmetric comparison between ExceptionCode and TrapCause works");
    expect(to_exception_code(cause_illegal) == ExceptionCode::IllegalInstruction,
           "to_exception_code converts TrapCause to ExceptionCode");

    // C. FflagsBit bitwise operators
    auto fflags = FflagsBit::Nv | FflagsBit::Dz;
    expect((fflags & FflagsBit::Nv) != 0, "FflagsBit bitwise OR and AND work");
    expect((fflags & FflagsBit::Of) == 0, "FflagsBit masks unasserted flags");
    fflags |= FflagsBit::Uf;
    expect((fflags & FflagsBit::Uf) != 0, "FflagsBit |= works");
    fflags &= ~FflagsBit::Nv;
    expect((fflags & FflagsBit::Nv) == 0, "FflagsBit &= ~works");

    // D. PMP permission and configuration entry
    const auto perm = PmpPermission::Read | PmpPermission::Write;
    expect((perm & PmpPermission::Read) == PmpPermission::Read,
           "PmpPermission bitwise operators work");

    PmpConfigEntry cfg{.raw = 0x9Fu};  // Lock (0x80) + NAPOT (0x18) + R (1) + W (2) + X (4)
    expect(cfg.is_locked(), "PMP entry detects locked state");
    expect(cfg.mode() == PmpMode::Napot, "PMP entry detects NAPOT mode");
    expect(cfg.readable() && cfg.writable() && cfg.executable(),
           "PMP entry detects all permissions");

    // E. RegisterFile FP and Vector Proxies
    simrv::core::RegisterFile rf{};
    rf[simrv::xlen::FpRegId::Fa0] = 0x1234567890ABCDEFULL;
    expect(rf[simrv::xlen::FpRegId::Fa0] == 0x1234567890ABCDEFULL,
           "FpRegisterProxy operator[] read/write works");

    simrv::core::VectorRegister vreg{};
    vreg.u8[0] = 0x42;
    rf[simrv::xlen::VecRegId::V0] = vreg;
    expect(rf[simrv::xlen::VecRegId::V0]->u8[0] == 0x42,
           "VecRegisterProxy operator[] read/write works");

    // G. Privileged instruction selectors (Funct12Priv, Funct7Priv) operators
    const uint32_t raw_mret = 0x302;
    expect(raw_mret == simrv::isa::Funct12Priv::Mret, "Funct12Priv operator== works");
    expect(simrv::isa::Funct12Priv::Mret == raw_mret, "Funct12Priv operator== symmetric works");
    expect(raw_mret != simrv::isa::Funct12Priv::Sret, "Funct12Priv operator!= works");

    const uint32_t raw_sfence = 0x09;
    expect(raw_sfence == simrv::isa::Funct7Priv::SfenceVma, "Funct7Priv operator== works");
    expect(raw_sfence != simrv::isa::Funct7Priv{0x00}, "Funct7Priv operator!= works");

    // H. MstatusView and helpers
    simrv::core::MstatusView view{};
    view = view.with_mpp(simrv::xlen::PrivilegeLevel::Supervisor).with_mie(true).with_spie(true);
    expect(view.mpp() == simrv::xlen::PrivilegeLevel::Supervisor, "MstatusView::with_mpp works");
    expect(view.mie(), "MstatusView::with_mie works");
    expect(view.spie(), "MstatusView::with_spie works");
    expect(!view.sie(), "MstatusView::sie remains false");

    simrv::xlen::CsrValue mstatus_raw = view;
    expect(simrv::core::mstatus_mpp(mstatus_raw) == simrv::xlen::PrivilegeLevel::Supervisor,
           "mstatus_mpp extracts Supervisor mode");
    mstatus_raw =
        simrv::core::mstatus_with_spp(mstatus_raw, simrv::xlen::PrivilegeLevel::Supervisor);
    expect(simrv::core::mstatus_spp(mstatus_raw) == simrv::xlen::PrivilegeLevel::Supervisor,
           "mstatus_spp extracts Supervisor mode");
    mstatus_raw = simrv::core::mstatus_with_spp(mstatus_raw, simrv::xlen::PrivilegeLevel::User);
    expect(simrv::core::mstatus_spp(mstatus_raw) == simrv::xlen::PrivilegeLevel::User,
           "mstatus_spp extracts User mode");
}

// 11. SRET SPP reset semantics per Privileged Spec 1.13 Section 3.1.6.1
void test_sret_spp_reset_semantics() {
    using simrv::core::ArchState;
    using simrv::core::MstatusBit;
    using simrv::core::TrapController;

    // Case 1: Hart implements U-mode (MISA.U = 1) -> SRET resets SPP to User mode (0)
    {
        ArchState state{};
        state.misa =
            (simrv::xlen::Word{1} << 20) | (simrv::xlen::Word{1} << 18);  // U and S extensions
        state.mstatus = std::to_underlying(MstatusBit::Spp);              // SPP = 1 (Supervisor)
        state.sepc = 0x80001000;
        TrapController::sret(state);
        expect(state.priv == simrv::xlen::PrivilegeLevel::Supervisor,
               "SRET returns to target privilege indicated by previous SPP");
        expect(
            (state.mstatus & MstatusBit::Spp) == 0,
            "SRET resets SPP to least-privileged supported mode (User) when U-mode is implemented");
    }

    // Case 2: SRET also clears SPP when U-mode is not implemented.
    {
        ArchState state{};
        state.misa = (simrv::xlen::Word{1} << 18);            // S extension only, no U extension
        state.mstatus = std::to_underlying(MstatusBit::Spp);  // SPP = 1
        state.sepc = 0x80001000;
        TrapController::sret(state);
        expect(state.priv == simrv::xlen::PrivilegeLevel::Supervisor,
               "SRET returns to Supervisor mode");
        expect((state.mstatus & MstatusBit::Spp) == 0,
               "SRET clears SPP to zero even when U-mode is absent");
    }
}

// 12. Ratified Privileged 1.13, Sstc, and Smepmp CSRs access permissions and width legality
void test_ratified_privilege_csrs() {
    using simrv::core::Csr;
    using simrv::core::csr_num;
    using simrv::core::TrapController;
    using simrv::xlen::PrivilegeLevel;

    auto cpu_storage = std::make_unique<simrv::core::CPU>();
    auto& cpu = *cpu_storage;
    const auto misa = cpu.state().misa;

    // A. Verify architectural privilege checking via TrapController / csr_access_permitted
    expect(
        TrapController::can_access_csr(PrivilegeLevel::Machine, misa, csr_num(Csr::Menvcfg), false),
        "menvcfg read permitted in Machine mode");
    expect(!TrapController::can_access_csr(PrivilegeLevel::Supervisor, misa, csr_num(Csr::Menvcfg),
                                           false),
           "menvcfg read rejected in Supervisor mode");
    expect(
        !TrapController::can_access_csr(PrivilegeLevel::User, misa, csr_num(Csr::Menvcfg), false),
        "menvcfg read rejected in User mode");

    expect(TrapController::can_access_csr(PrivilegeLevel::Machine, misa,
                                          csr_num(Csr::Mcountinhibit), false),
           "mcountinhibit read permitted in Machine mode");
    expect(!TrapController::can_access_csr(PrivilegeLevel::Supervisor, misa,
                                           csr_num(Csr::Mcountinhibit), false),
           "mcountinhibit read rejected in Supervisor mode");

    expect(
        TrapController::can_access_csr(PrivilegeLevel::Machine, misa, csr_num(Csr::Senvcfg), false),
        "senvcfg read permitted in Machine mode");
    expect(TrapController::can_access_csr(PrivilegeLevel::Supervisor, misa, csr_num(Csr::Senvcfg),
                                          false),
           "senvcfg read permitted in Supervisor mode");
    expect(
        !TrapController::can_access_csr(PrivilegeLevel::User, misa, csr_num(Csr::Senvcfg), false),
        "senvcfg read rejected in User mode");

    expect(TrapController::can_access_csr(PrivilegeLevel::Supervisor, misa, csr_num(Csr::Stimecmp),
                                          false),
           "stimecmp read permitted in Supervisor mode");
    expect(
        !TrapController::can_access_csr(PrivilegeLevel::User, misa, csr_num(Csr::Stimecmp), false),
        "stimecmp read rejected in User mode");

    // B. Verify CSR read/write state preservation and architectural masking
    expect(cpu.csr_file.write(csr_num(Csr::Mcountinhibit), 0x7).has_value(),
           "Write to mcountinhibit succeeds");
    auto countinhibit_val = cpu.csr_file.read(csr_num(Csr::Mcountinhibit));
    expect(countinhibit_val.has_value() && *countinhibit_val == 0x5,
           "Read from mcountinhibit returns 0x5 with reserved bit 1 masked to 0");

    expect(cpu.csr_file.write(csr_num(Csr::Mseccfg), 0x7).has_value(), "Write to mseccfg succeeds");
    expect(cpu.csr_file.write(csr_num(Csr::Mseccfg), 0x0).has_value(),
           "Second write to mseccfg succeeds");
    auto mseccfg_val = cpu.csr_file.read(csr_num(Csr::Mseccfg));
    expect(mseccfg_val.has_value() && *mseccfg_val == 0x7,
           "Sticky bits MML/MMWP/RLB in mseccfg remain set after writing 0");

    expect(cpu.csr_file.write(csr_num(Csr::Menvcfg), 0x113).has_value(),
           "Write to menvcfg succeeds");
    auto menvcfg_val = cpu.csr_file.read(csr_num(Csr::Menvcfg));
    expect(menvcfg_val.has_value() && *menvcfg_val == 0x113,
           "Read from menvcfg returns written value");
    expect(cpu.csr_file.write(csr_num(Csr::Menvcfg), 0x123).has_value(),
           "Write with reserved CBIE encoding succeeds");
    menvcfg_val = cpu.csr_file.read(csr_num(Csr::Menvcfg));
    expect(menvcfg_val.has_value() && *menvcfg_val == 0x103,
           "Read from menvcfg masks reserved CBIE encoding");

    expect(cpu.csr_file.write(csr_num(Csr::Senvcfg), 0x456).has_value(),
           "Write to senvcfg succeeds");
    auto senvcfg_val = cpu.csr_file.read(csr_num(Csr::Senvcfg));
    expect(senvcfg_val.has_value() && *senvcfg_val == 0x50,
           "Read from senvcfg masks reserved fields");

    // C. Verify Sstc stimecmp 64-bit value handling and XLEN legality
#if SIMRV_XLEN == 64
    expect(cpu.csr_file.write(csr_num(Csr::Stimecmp), 0x1122334455667788ULL).has_value(),
           "Write to stimecmp in RV64 succeeds");
    auto stimecmp_val = cpu.csr_file.read(csr_num(Csr::Stimecmp));
    expect(stimecmp_val.has_value() && *stimecmp_val == 0x1122334455667788ULL,
           "Read from stimecmp in RV64 returns 64-bit value");
    // High-word CSRs must be rejected in RV64
    expect(!cpu.csr_file.read(csr_num(Csr::Stimecmph)).has_value(), "stimecmph rejected in RV64");
    expect(!cpu.csr_file.read(csr_num(Csr::Menvcfgh)).has_value(), "menvcfgh rejected in RV64");
    expect(!cpu.csr_file.read(csr_num(Csr::Mseccfgh)).has_value(), "mseccfgh rejected in RV64");
#else
    expect(cpu.csr_file.write(csr_num(Csr::Stimecmp), 0x55667788U).has_value(),
           "Write to stimecmp in RV32 succeeds");
    expect(cpu.csr_file.write(csr_num(Csr::Stimecmph), 0x11223344U).has_value(),
           "Write to stimecmph in RV32 succeeds");
    auto lo_val = cpu.csr_file.read(csr_num(Csr::Stimecmp));
    auto hi_val = cpu.csr_file.read(csr_num(Csr::Stimecmph));
    expect(lo_val.has_value() && *lo_val == 0x55667788U,
           "Read from stimecmp in RV32 returns low 32 bits");
    expect(hi_val.has_value() && *hi_val == 0x11223344U,
           "Read from stimecmph in RV32 returns high 32 bits");
    expect(cpu.state().stimecmp == 0x1122334455667788ULL,
           "Underlying 64-bit stimecmp reflects both RV32 halves");
#endif

    // D. Verify Sstc STCE privilege gating and timer interrupt generation
    cpu.state().priv = PrivilegeLevel::Supervisor;
    // Without STCE enabled, Supervisor access to stimecmp must be rejected
    expect(!cpu.csr_file.read(csr_num(Csr::Stimecmp)).has_value(),
           "stimecmp access in Supervisor mode rejected when STCE=0");

    // Enable STCE
    cpu.state().priv = PrivilegeLevel::Machine;
    cpu.state().mcounteren |= simrv::xlen::CsrValue{1} << 1U;
#if SIMRV_XLEN == 64
    cpu.state().menvcfg |= (1ULL << 63U);
#else
    cpu.state().menvcfgh |= (1UL << 31U);
#endif
    cpu.state().priv = PrivilegeLevel::Supervisor;
    expect(cpu.csr_file.read(csr_num(Csr::Stimecmp)).has_value(),
           "stimecmp access in Supervisor mode succeeds when STCE=1");

    // Program stimecmp and verify timer interrupt generation
    cpu.state().priv = PrivilegeLevel::Machine;
    cpu.clint_mmio.mtime.store(1000ULL, std::memory_order_relaxed);
    cpu.state().stimecmp = 500ULL;
    cpu.evaluate_timer_interrupt();
    expect((cpu.state().mip & simrv::core::MipBit::Stip) != 0,
           "Sstc asserts mip.STIP when mtime >= stimecmp with STCE=1");

    cpu.state().stimecmp = 2000ULL;
    cpu.evaluate_timer_interrupt();
    expect((cpu.state().mip & simrv::core::MipBit::Stip) == 0,
           "Sstc deasserts mip.STIP when mtime < stimecmp");

    // E. Verify virtual supervisor time compare and timer pending behavior.
#if SIMRV_XLEN == 64
    constexpr auto kH = simrv::isa::misa_extension_bit(simrv::isa::IsaExtension::H);
    constexpr simrv::xlen::CsrValue kStce = simrv::xlen::CsrValue{1} << 63U;
    constexpr simrv::xlen::CsrValue kTimerEnable = simrv::xlen::CsrValue{1} << 1U;
    cpu.state().misa |= kH;
    cpu.state().priv = PrivilegeLevel::Machine;
    cpu.state().menvcfg |= kStce;
    expect(cpu.csr_file.write(csr_num(Csr::Henvcfg), kStce).has_value(),
           "Machine mode enables Sstc for virtual supervisor mode");
    expect((cpu.csr_file.read(csr_num(Csr::Henvcfg)).value_or(0) & kStce) != 0,
           "henvcfg.STCE reads back when menvcfg.STCE is set");
    expect(cpu.csr_file.write(csr_num(Csr::Vstimecmp), 1005).has_value(),
           "HS mode writes vstimecmp");
    cpu.state().htimedelta = 5;
    cpu.clint_mmio.mtime.store(1000ULL, std::memory_order_relaxed);
    cpu.evaluate_timer_interrupt();
    expect(cpu.state().vstip_sstc, "Virtual time compare asserts hip.VSTIP");
    expect(
        (cpu.csr_file.read(csr_num(Csr::Hip)).value_or(0) & (simrv::xlen::CsrValue{1} << 6U)) != 0,
        "hip exposes the virtual timer pending bit");

    cpu.state().virt = true;
    cpu.state().priv = PrivilegeLevel::Supervisor;
    cpu.state().mcounteren |= kTimerEnable;
    cpu.state().hcounteren |= kTimerEnable;
    expect(cpu.csr_file.write(csr_num(Csr::Stimecmp), 2000).has_value(),
           "VS-mode stimecmp accesses the vstimecmp register");
    expect(cpu.state().vstimecmp == 2000,
           "VS-mode stimecmp write updates the virtual compare value");
    cpu.state().priv = PrivilegeLevel::Machine;
    expect(cpu.csr_file.write(csr_num(Csr::Henvcfg), 0).has_value(),
           "Machine mode disables virtual Sstc");
    cpu.state().priv = PrivilegeLevel::Supervisor;
    const auto disabled_vstimecmp = cpu.csr_file.read(csr_num(Csr::Stimecmp));
    expect(!disabled_vstimecmp.has_value() &&
               disabled_vstimecmp.error() == simrv::isa::ExceptionCode::VirtualInstruction,
           "VS-mode stimecmp traps virtually when henvcfg.STCE is clear");
#endif
}

// 13. Read-only CSR write attempts raise an Illegal Instruction exception (Finding 4)
void test_read_only_csr_write_rejection() {
    using simrv::core::Csr;
    using simrv::isa::ExceptionCode;
    using simrv::xlen::PrivilegeLevel;

    auto cpu_storage = std::make_unique<simrv::core::CPU>();
    auto& cpu = *cpu_storage;
    cpu.state().priv = PrivilegeLevel::Machine;

    const auto check_ro = [&](Csr csr, const char* name) {
        const auto res = cpu.csr_file.write(simrv::xlen::CsrNumber{csr}, 0x12345678);
        expect(!res.has_value() && res.error() == ExceptionCode::IllegalInstruction,
               std::string("Write to read-only CSR ") + name + " must raise IllegalInstruction");
    };

    check_ro(Csr::Mvendorid, "mvendorid");
    check_ro(Csr::Marchid, "marchid");
    check_ro(Csr::Mimpid, "mimpid");
    check_ro(Csr::Mhartid, "mhartid");
    check_ro(Csr::Time, "time");
    check_ro(Csr::Cycle, "cycle");
    check_ro(Csr::Instret, "instret");
#if SIMRV_XLEN == 32
    check_ro(Csr::Timeh, "timeh");
    check_ro(Csr::Cycleh, "cycleh");
    check_ro(Csr::Instreth, "instreth");
#endif

    // Writable WARL CSRs like MISA accept writes without raising an exception
    expect(cpu.csr_file.write(csr_num(Csr::Misa), 0).has_value(),
           "Write to writable WARL CSR misa does not raise exception");
}

// 14. Sv39 Page Directory Cache (PDC) must not cache or bypass two-stage guest translations
void test_pdc_guest_stage_isolation() {
#if SIMRV_XLEN == 64
    using simrv::core::ArchState;
    using simrv::memory::PageTableWalker;
    using simrv::memory::PteAccess;
    using simrv::memory::RamView;
    using simrv::xlen::Byte;
    using simrv::xlen::PrivilegeLevel;
    using simrv::xlen::VirtAddr;
    PageTableWalker walker{};
    std::array<Byte, 4096> dummy_backing{};
    walker.set_ram_view(
        RamView(dummy_backing.data(), simrv::xlen::PhysAddr{0x80000000ULL}, 0x10000000ULL));

    // First walk: guest_stage_enabled = true (VS-stage walk via arch_state.virt = true)
    ArchState guest_arch{};
    guest_arch.virt = true;
    guest_arch.priv = PrivilegeLevel::Supervisor;

    const uint64_t fake_satp = (8ULL << 60U) | (0x80000000ULL >> 12U);
    const VirtAddr vaddr{0x10000000ULL};
    auto state_guest = walker.begin_walk(vaddr, PteAccess::Read, PrivilegeLevel::Supervisor, 0,
                                         fake_satp, 64, true, &guest_arch);
    expect(state_guest.level == 2, "Sv39 begin_walk begins at level 2");
    expect(state_guest.guest_stage_enabled, "VS-mode sets guest_stage_enabled");

    // Feed level 2 table pointer (pointing to GPA)
    const uint64_t table_ptr_pte = ((0x80001000ULL >> 12U) << 10U) | 0x01U;  // V=1, R=W=X=0
    walker.accept_pte(state_guest, table_ptr_pte);
    expect(state_guest.level == 1, "Level 2 advances to level 1");

    // Feed level 1 table pointer (pointing to GPA level 0 table)
    const uint64_t table_ptr_pte0 = ((0x80002000ULL >> 12U) << 10U) | 0x01U;
    walker.accept_pte(state_guest, table_ptr_pte0);
    expect(state_guest.level == 0, "Level 1 advances to level 0");

    // Start a second walk for the same address in VS-mode:
    // It must NOT hit the PDC (must start at level 2, not skip to level 0)
    auto state_guest2 = walker.begin_walk(vaddr, PteAccess::Read, PrivilegeLevel::Supervisor, 0,
                                          fake_satp, 64, true, &guest_arch);
    expect(state_guest2.level == 2, "Second guest walk starts at level 2 without PDC bypass");

    // Now do a host walk with virt = false
    ArchState host_arch{};
    host_arch.virt = false;
    host_arch.priv = PrivilegeLevel::Supervisor;
    auto state_host = walker.begin_walk(vaddr, PteAccess::Read, PrivilegeLevel::Supervisor, 0,
                                        fake_satp, 64, true, &host_arch);
    expect(state_host.level == 2, "Host walk starts at level 2");
    expect(!state_host.guest_stage_enabled, "Host walk has guest_stage_enabled = false");
    walker.accept_pte(state_host, table_ptr_pte);
    walker.accept_pte(state_host, table_ptr_pte0);
    expect(state_host.level == 0, "Host walk reaches level 0 and caches in PDC");

    // Subsequent host walk should hit PDC and start directly at level 0
    auto state_host_cached = walker.begin_walk(vaddr, PteAccess::Read, PrivilegeLevel::Supervisor,
                                               0, fake_satp, 64, true, &host_arch);
    expect(state_host_cached.level == 0, "Subsequent host walk hits PDC directly at level 0");

    // But a guest walk must STILL NOT hit PDC even after host cached it
    auto state_guest3 = walker.begin_walk(vaddr, PteAccess::Read, PrivilegeLevel::Supervisor, 0,
                                          fake_satp, 64, true, &guest_arch);
    expect(state_guest3.level == 2, "Guest walk never hits PDC even when host entry exists");
#endif
}

}  // namespace

int run() {
    std::cout << "Running PrivilegeMemoryAuditTests...\n";
    test_pmp_rv32_2gb_napot_wrap();
    test_pmp_mprv_only_in_m_mode();
    test_mmu_page_walk_uses_supervisor_pmp();
    test_mmu_reserved_pte_rejection();
    test_baremetal_amo_alignment();
    test_amo_pmp_dual_permission();
    test_pmp_range_arithmetic();
    test_tlb_global_mappings();
    test_soft_tlb_global_mappings();
    test_soft_tlb_rejects_vpns_outside_compact_tag();
    test_strong_typing_and_operators();
    test_sret_spp_reset_semantics();
    test_ratified_privilege_csrs();
    test_read_only_csr_write_rejection();
    test_pdc_guest_stage_isolation();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed.\n";
        return EXIT_FAILURE;
    }
    std::cout << "All PrivilegeMemoryAuditTests passed successfully!\n";
    return EXIT_SUCCESS;
}

}  // namespace section_1
#undef TEST_CHECK

int main() {
    if (section_0::run() != 0) return 1;
    if (section_1::run() != 0) return 1;
    return 0;
}

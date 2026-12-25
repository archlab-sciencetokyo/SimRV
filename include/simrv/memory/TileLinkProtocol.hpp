/**
 * @file TileLinkProtocol.hpp
 * @brief Typed TileLink-C 1.8.1 message and permission definitions.
 */
#pragma once
#include <cstdint>
#include <limits>
#include <string_view>

#include "simrv/memory/TileLinkTypes.hpp"
#include "simrv/xlen/AddressTypes.hpp"
#include "simrv/xlen/IdentifierTypes.hpp"

namespace simrv::memory {

using TlData = uint64_t;
using TlMask = uint8_t;
using TlSourceId = uint16_t;
using TlSinkId = uint16_t;
using LineAddress = simrv::xlen::PhysAddr;
using CacheTag = simrv::xlen::PhysAddr;
using CacheSetIndex = uint32_t;
using CacheOffset = uint32_t;
using CoherenceSharersMask = uint64_t;

enum class CacheTagKind : uint8_t { Physical = 0, Virtual = 1 };
enum class CacheIndexingMode : uint8_t { Pipt = 0, Vipt = 1, Vivt = 2 };

/**
 * @brief Tagged cache line key distinguishing physical (PIPT/VIPT) from virtual (VIVT) tags.
 *
 * A virtual tag never compares equal to a physical tag, preventing accidental address-domain
 * aliasing while keeping CacheTag == PhysAddr for physical-only callers (L2/L3).
 */
struct CacheLineTag {
    simrv::xlen::Word raw{0};
    CacheTagKind kind{CacheTagKind::Physical};

    [[nodiscard]] static constexpr auto from_phys(simrv::xlen::PhysAddr addr) noexcept
        -> CacheLineTag {
        return CacheLineTag{.raw = addr.raw(), .kind = CacheTagKind::Physical};
    }
    [[nodiscard]] static constexpr auto from_virt(simrv::xlen::VirtAddr addr) noexcept
        -> CacheLineTag {
        return CacheLineTag{.raw = addr.raw(), .kind = CacheTagKind::Virtual};
    }
    [[nodiscard]] static constexpr auto invalid(CacheTagKind kind = CacheTagKind::Physical) noexcept
        -> CacheLineTag {
        return CacheLineTag{.raw = ~simrv::xlen::Word{0}, .kind = kind};
    }

    [[nodiscard]] constexpr auto is_virtual() const noexcept -> bool {
        return kind == CacheTagKind::Virtual;
    }
    [[nodiscard]] constexpr auto is_physical() const noexcept -> bool {
        return kind == CacheTagKind::Physical;
    }
    [[nodiscard]] constexpr auto is_invalid() const noexcept -> bool {
        return raw == ~simrv::xlen::Word{0};
    }
    [[nodiscard]] constexpr auto as_phys() const noexcept -> simrv::xlen::PhysAddr {
        return simrv::xlen::PhysAddr{raw};
    }
    [[nodiscard]] constexpr auto as_virt() const noexcept -> simrv::xlen::VirtAddr {
        return simrv::xlen::VirtAddr{raw};
    }

    constexpr auto operator==(const CacheLineTag&) const noexcept -> bool = default;
};

inline constexpr uint8_t kTlBeatBytes = 8;
inline constexpr uint8_t kTlBeatSize = 3;
inline constexpr uint8_t kTlBlockBytes = 64;
inline constexpr uint8_t kTlBlockSize = 6;
static_assert((uint8_t{1} << kTlBlockSize) == kTlBlockBytes);

enum class TlPermission : uint8_t { None, Branch, Trunk };
enum class MesiState : uint8_t { Invalid, Shared, Exclusive, Modified };

enum class TlGrow : uint8_t { NtoB = 0, NtoT = 1, BtoT = 2 };
enum class TlCap : uint8_t { ToT = 0, ToB = 1, ToN = 2 };
enum class TlReport : uint8_t {
    TtoT = 0,
    TtoB = 1,
    TtoN = 2,
    BtoB = 3,
    BtoN = 4,
    NtoN = 5,
};
enum class TlArithmetic : uint8_t { Min = 0, Max = 1, MinU = 2, MaxU = 3, Add = 4 };
enum class TlLogical : uint8_t { Xor = 0, Or = 1, And = 2, Swap = 3 };
enum class TlIntent : uint8_t { PrefetchRead = 0, PrefetchWrite = 1 };

enum class TlOpcodeA : uint8_t {
    PutFullData = 0,
    PutPartialData = 1,
    ArithmeticData = 2,
    LogicalData = 3,
    Get = 4,
    Intent = 5,
    AcquireBlock = 6,
    AcquirePerm = 7,
};
enum class TlOpcodeB : uint8_t { ProbeBlock = 6, ProbePerm = 7 };
enum class TlOpcodeC : uint8_t {
    ProbeAck = 4,
    ProbeAckData = 5,
    Release = 6,
    ReleaseData = 7,
};
enum class TlOpcodeD : uint8_t {
    AccessAck = 0,
    AccessAckData = 1,
    HintAck = 2,
    Grant = 4,
    GrantData = 5,
    ReleaseAck = 6,
};
enum class TlOpcodeE : uint8_t { GrantAck = 0 };
enum class TlPort : uint8_t { Data = 0, Instruction = 1 };

[[nodiscard]] constexpr auto to_char(TileLinkChannel ch) noexcept -> char {
    switch (ch) {
        case TileLinkChannel::A:
            return 'A';
        case TileLinkChannel::B:
            return 'B';
        case TileLinkChannel::C:
            return 'C';
        case TileLinkChannel::D:
            return 'D';
        case TileLinkChannel::E:
            return 'E';
    }
    return '?';
}

[[nodiscard]] constexpr auto to_string(TlOpcodeA op) noexcept -> std::string_view {
    switch (op) {
        case TlOpcodeA::PutFullData:
            return "PutFullData";
        case TlOpcodeA::PutPartialData:
            return "PutPartialData";
        case TlOpcodeA::ArithmeticData:
            return "ArithmeticData";
        case TlOpcodeA::LogicalData:
            return "LogicalData";
        case TlOpcodeA::Get:
            return "Get";
        case TlOpcodeA::Intent:
            return "Intent";
        case TlOpcodeA::AcquireBlock:
            return "AcquireBlock";
        case TlOpcodeA::AcquirePerm:
            return "AcquirePerm";
    }
    return "UnknownA";
}

[[nodiscard]] constexpr auto to_string(TlOpcodeB op) noexcept -> std::string_view {
    switch (op) {
        case TlOpcodeB::ProbeBlock:
            return "ProbeBlock";
        case TlOpcodeB::ProbePerm:
            return "ProbePerm";
    }
    return "UnknownB";
}

[[nodiscard]] constexpr auto to_string(TlOpcodeC op) noexcept -> std::string_view {
    switch (op) {
        case TlOpcodeC::ProbeAck:
            return "ProbeAck";
        case TlOpcodeC::ProbeAckData:
            return "ProbeAckData";
        case TlOpcodeC::Release:
            return "Release";
        case TlOpcodeC::ReleaseData:
            return "ReleaseData";
    }
    return "UnknownC";
}

[[nodiscard]] constexpr auto to_string(TlOpcodeD op) noexcept -> std::string_view {
    switch (op) {
        case TlOpcodeD::AccessAck:
            return "AccessAck";
        case TlOpcodeD::AccessAckData:
            return "AccessAckData";
        case TlOpcodeD::HintAck:
            return "HintAck";
        case TlOpcodeD::Grant:
            return "Grant";
        case TlOpcodeD::GrantData:
            return "GrantData";
        case TlOpcodeD::ReleaseAck:
            return "ReleaseAck";
    }
    return "UnknownD";
}

[[nodiscard]] constexpr auto to_string(TlOpcodeE op) noexcept -> std::string_view {
    switch (op) {
        case TlOpcodeE::GrantAck:
            return "GrantAck";
    }
    return "UnknownE";
}

[[nodiscard]] constexpr auto to_string(MesiState state) noexcept -> std::string_view {
    switch (state) {
        case MesiState::Invalid:
            return "Invalid";
        case MesiState::Shared:
            return "Shared";
        case MesiState::Exclusive:
            return "Exclusive";
        case MesiState::Modified:
            return "Modified";
    }
    return "Unknown";
}

[[nodiscard]] constexpr auto to_string(TlGrow grow) noexcept -> std::string_view {
    switch (grow) {
        case TlGrow::NtoB:
            return "NtoB";
        case TlGrow::NtoT:
            return "NtoT";
        case TlGrow::BtoT:
            return "BtoT";
    }
    return "Unknown";
}

[[nodiscard]] constexpr auto to_string(TlCap cap) noexcept -> std::string_view {
    switch (cap) {
        case TlCap::ToT:
            return "ToT";
        case TlCap::ToB:
            return "ToB";
        case TlCap::ToN:
            return "ToN";
    }
    return "Unknown";
}

[[nodiscard]] constexpr auto to_string(TlReport report) noexcept -> std::string_view {
    switch (report) {
        case TlReport::TtoT:
            return "TtoT";
        case TlReport::TtoB:
            return "TtoB";
        case TlReport::TtoN:
            return "TtoN";
        case TlReport::BtoB:
            return "BtoB";
        case TlReport::BtoN:
            return "BtoN";
        case TlReport::NtoN:
            return "NtoN";
    }
    return "Unknown";
}

struct TlManagerCapabilities {
    bool acquire_block = false;
    bool acquire_perm = false;
    bool get = false;
    bool put_full = false;
    bool put_partial = false;
    bool logical_or = false;
    bool logical = false;
    bool arithmetic = false;
};

inline constexpr TlManagerCapabilities kCoherentRamCapabilities{
    .acquire_block = true,
    .acquire_perm = true,
    .get = true,
    .put_full = true,
    .put_partial = true,
    .logical_or = true,
    .logical = true,
    .arithmetic = true,
};
inline constexpr TlManagerCapabilities kMmioCapabilities{
    .get = true,
    .put_full = true,
    .put_partial = true,
};

[[nodiscard]] constexpr auto permission_for(MesiState state) -> TlPermission {
    switch (state) {
        case MesiState::Invalid:
            return TlPermission::None;
        case MesiState::Shared:
            return TlPermission::Branch;
        case MesiState::Exclusive:
        case MesiState::Modified:
            return TlPermission::Trunk;
    }
    return TlPermission::None;
}

[[nodiscard]] constexpr auto mesi_for(TlCap cap, bool dirty = false) -> MesiState {
    switch (cap) {
        case TlCap::ToT:
            return dirty ? MesiState::Modified : MesiState::Exclusive;
        case TlCap::ToB:
            return MesiState::Shared;
        case TlCap::ToN:
            return MesiState::Invalid;
    }
    return MesiState::Invalid;
}

[[nodiscard]] constexpr auto report_for(MesiState from, TlCap cap) -> TlReport {
    const auto permission = permission_for(from);
    if (permission == TlPermission::Trunk) {
        if (cap == TlCap::ToT) return TlReport::TtoT;
        if (cap == TlCap::ToB) return TlReport::TtoB;
        return TlReport::TtoN;
    }
    if (permission == TlPermission::Branch) {
        return cap == TlCap::ToN ? TlReport::BtoN : TlReport::BtoB;
    }
    return TlReport::NtoN;
}

[[nodiscard]] constexpr auto make_tl_source(simrv::xlen::HartId hart, TlPort port) -> TlSourceId {
    return static_cast<TlSourceId>((static_cast<TlSourceId>(hart.raw()) << 1u) |
                                   static_cast<TlSourceId>(port));
}

struct TlChannelA {
    TlOpcodeA opcode{TlOpcodeA::Get};
    TlGrow grow{TlGrow::NtoB};
    TlArithmetic arithmetic{TlArithmetic::Add};
    TlLogical logical{TlLogical::Or};
    TlIntent intent{TlIntent::PrefetchRead};
    uint8_t size{0};
    TlSourceId source{0};
    simrv::xlen::HartId hart{0};
    uint64_t logical_cycle{std::numeric_limits<uint64_t>::max()};
    uint64_t logical_issue_sequence{std::numeric_limits<uint64_t>::max()};
    simrv::xlen::PhysAddr address{0};
    TlMask mask{0};
    TlData data{0};
    bool corrupt{false};

    [[nodiscard]] constexpr auto operator==(const TlChannelA&) const noexcept -> bool = default;

    [[nodiscard]] static constexpr auto compute_mask(uint8_t transfer_size,
                                                     simrv::xlen::PhysAddr address) -> TlMask {
        if (transfer_size > kTlBeatSize) return 0xff;
        const auto bytes = static_cast<unsigned>(1u << transfer_size);
        const auto lane = static_cast<unsigned>(address.raw() & (kTlBeatBytes - 1u));
        if (lane + bytes > kTlBeatBytes) return 0;
        const auto lanes = static_cast<unsigned>((1u << bytes) - 1u);
        return static_cast<TlMask>(lanes << lane);
    }

    [[nodiscard]] constexpr auto is_valid() const noexcept -> bool {
        return size <= kTlBlockSize && (opcode != TlOpcodeA::PutFullData || mask != 0);
    }
};

struct TlChannelB {
    TlOpcodeB opcode{TlOpcodeB::ProbeBlock};
    TlCap cap{TlCap::ToN};
    uint8_t size{kTlBlockSize};
    TlSourceId source{0};
    simrv::xlen::PhysAddr address{0};
    TlMask mask{0xff};
    // Routing sideband for the multiplexed simulator interface.
    simrv::xlen::HartId target{0};

    [[nodiscard]] constexpr auto operator==(const TlChannelB&) const noexcept -> bool = default;
};

struct TlChannelC {
    TlOpcodeC opcode{TlOpcodeC::ProbeAck};
    TlReport report{TlReport::NtoN};
    uint8_t size{kTlBlockSize};
    TlSourceId source{0};
    simrv::xlen::HartId hart{0};
    simrv::xlen::PhysAddr address{0};
    TlMask mask{0xff};
    TlData data{0};
    bool corrupt{false};

    [[nodiscard]] constexpr auto operator==(const TlChannelC&) const noexcept -> bool = default;

    [[nodiscard]] constexpr auto is_valid() const noexcept -> bool { return size <= kTlBlockSize; }
};

struct TlChannelD {
    TlOpcodeD opcode{TlOpcodeD::AccessAckData};
    TlCap cap{TlCap::ToN};
    uint8_t size{0};
    TlSourceId source{0};
    TlSinkId sink{0};
    TlData data{0};
    bool denied{false};
    bool corrupt{false};

    [[nodiscard]] constexpr auto operator==(const TlChannelD&) const noexcept -> bool = default;

    [[nodiscard]] constexpr auto failed() const noexcept -> bool { return denied || corrupt; }
};

struct TlChannelE {
    TlOpcodeE opcode{TlOpcodeE::GrantAck};
    TlSinkId sink{0};

    [[nodiscard]] constexpr auto operator==(const TlChannelE&) const noexcept -> bool = default;
};

/// Channel signals sampled by a TileLink manager at a clock edge.
struct TlCycleInput {
    bool a_valid{false};
    TlChannelA a{};
    bool c_valid{false};
    TlChannelC c{};
    bool b_ready{false};
    bool d_ready{false};
    bool e_valid{false};
    TlChannelE e{};
};

struct TlCycleOutput {
    bool a_ready{false};
    bool c_ready{false};
    bool b_valid{false};
    TlChannelB b{};
    bool d_valid{false};
    TlChannelD d{};
    bool e_ready{false};
};

}  // namespace simrv::memory

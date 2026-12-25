#include "simrv/device/SimpleFramebufferMmio.hpp"

#include <algorithm>
#include <cstring>

namespace simrv::device {

SimpleFramebufferMmio::SimpleFramebufferMmio(std::string name, simrv::xlen::PhysAddr base,
                                             simrv::xlen::Address size,
                                             simrv::core::FramebufferConfig geometry)
    : name_(std::move(name)),
      base_(base),
      size_(size),
      geometry_(geometry),
      pixels_(std::max<std::size_t>(static_cast<std::size_t>(size), geometry.size_bytes()), 0) {
    geometry_.base = base;
}

template <typename T>
auto SimpleFramebufferMmio::read_typed(simrv::memory::MmioOffset offset) const -> T {
    const auto aperture = std::min<std::size_t>(static_cast<std::size_t>(size_), pixels_.size());
    const auto raw_offset = static_cast<std::size_t>(offset.raw());
    if (raw_offset > aperture || sizeof(T) > aperture - raw_offset) {
        return T{0};
    }
    T val{};
    std::memcpy(&val, pixels_.data() + raw_offset, sizeof(T));
    return val;
}

template <typename T>
void SimpleFramebufferMmio::write_typed(simrv::memory::MmioOffset offset, T val) {
    const auto aperture = std::min<std::size_t>(static_cast<std::size_t>(size_), pixels_.size());
    const auto raw_offset = static_cast<std::size_t>(offset.raw());
    if (raw_offset > aperture || sizeof(T) > aperture - raw_offset) {
        return;
    }
    std::memcpy(pixels_.data() + raw_offset, &val, sizeof(T));
    ++frame_id_;
}

auto SimpleFramebufferMmio::read8(simrv::memory::MmioOffset offset) -> simrv::memory::MmioData8 {
    return read_typed<simrv::memory::MmioData8>(offset);
}

auto SimpleFramebufferMmio::read16(simrv::memory::MmioOffset offset) -> simrv::memory::MmioData16 {
    return read_typed<simrv::memory::MmioData16>(offset);
}

auto SimpleFramebufferMmio::read32(simrv::memory::MmioOffset offset) -> simrv::memory::MmioData32 {
    return read_typed<simrv::memory::MmioData32>(offset);
}

auto SimpleFramebufferMmio::read64(simrv::memory::MmioOffset offset) -> simrv::memory::MmioData64 {
    return read_typed<simrv::memory::MmioData64>(offset);
}

void SimpleFramebufferMmio::write8(simrv::memory::MmioOffset offset, simrv::memory::MmioData8 val) {
    write_typed<simrv::memory::MmioData8>(offset, val);
}

void SimpleFramebufferMmio::write16(simrv::memory::MmioOffset offset,
                                    simrv::memory::MmioData16 val) {
    write_typed<simrv::memory::MmioData16>(offset, val);
}

void SimpleFramebufferMmio::write32(simrv::memory::MmioOffset offset,
                                    simrv::memory::MmioData32 val) {
    write_typed<simrv::memory::MmioData32>(offset, val);
}

void SimpleFramebufferMmio::write64(simrv::memory::MmioOffset offset,
                                    simrv::memory::MmioData64 val) {
    write_typed<simrv::memory::MmioData64>(offset, val);
}

}  // namespace simrv::device

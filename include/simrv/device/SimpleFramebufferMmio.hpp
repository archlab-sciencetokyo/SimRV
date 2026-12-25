#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "simrv/core/MachineConfig.hpp"
#include "simrv/device/FramebufferDevice.hpp"
#include "simrv/memory/MmioDevice.hpp"
#include "simrv/xlen/AddressTypes.hpp"

namespace simrv::device {

/** Built-in MMIO-backed simple-framebuffer device for non-DRAM display apertures. */
class SimpleFramebufferMmio final : public memory::MmioDevice, public FramebufferDevice {
   public:
    SimpleFramebufferMmio(std::string name, simrv::xlen::PhysAddr base, simrv::xlen::Address size,
                          simrv::core::FramebufferConfig geometry);

    [[nodiscard]] auto name() const -> const char* override { return name_.c_str(); }
    [[nodiscard]] auto base_address() const -> simrv::xlen::PhysAddr override { return base_; }
    [[nodiscard]] auto size() const -> simrv::xlen::Address override { return size_; }

    [[nodiscard]] auto read8(simrv::memory::MmioOffset offset) -> simrv::memory::MmioData8 override;
    [[nodiscard]] auto read16(simrv::memory::MmioOffset offset)
        -> simrv::memory::MmioData16 override;
    [[nodiscard]] auto read32(simrv::memory::MmioOffset offset)
        -> simrv::memory::MmioData32 override;
    [[nodiscard]] auto read64(simrv::memory::MmioOffset offset)
        -> simrv::memory::MmioData64 override;

    void write8(simrv::memory::MmioOffset offset, simrv::memory::MmioData8 val) override;
    void write16(simrv::memory::MmioOffset offset, simrv::memory::MmioData16 val) override;
    void write32(simrv::memory::MmioOffset offset, simrv::memory::MmioData32 val) override;
    void write64(simrv::memory::MmioOffset offset, simrv::memory::MmioData64 val) override;

    [[nodiscard]] auto framebuffer_geometry() const noexcept
        -> simrv::core::FramebufferConfig override {
        return geometry_;
    }
    [[nodiscard]] auto framebuffer_data() const noexcept -> std::span<const uint8_t> override {
        return pixels_;
    }
    [[nodiscard]] auto frame_id() const noexcept -> uint64_t override { return frame_id_; }

   private:
    template <typename T>
    auto read_typed(simrv::memory::MmioOffset offset) const -> T;

    template <typename T>
    void write_typed(simrv::memory::MmioOffset offset, T val);

    std::string name_;
    simrv::xlen::PhysAddr base_;
    simrv::xlen::Address size_;
    simrv::core::FramebufferConfig geometry_;
    std::vector<uint8_t> pixels_;
    uint64_t frame_id_{0};
};

}  // namespace simrv::device

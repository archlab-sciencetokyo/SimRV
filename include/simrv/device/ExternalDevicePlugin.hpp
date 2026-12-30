/**
 * @file ExternalDevicePlugin.hpp
 * @brief Dynamic loader and adapter for external MMIO device plugins.
 */
#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "simrv/device/ExternalDevice.h"
#include "simrv/device/PlatformDeviceRegistry.hpp"
#include "simrv/memory/MmioDevice.hpp"

namespace simrv::device {

/**
 * @class ExternalMmioDevice
 * @brief Adapts a C-ABI SimRvExternalDevice descriptor into a SimRV TileLink MmioDevice.
 */
class ExternalMmioDevice : public memory::MmioDevice {
   public:
    ExternalMmioDevice(const SimRvExternalDevice* desc, void* ctx, std::string name,
                       simrv::xlen::PhysAddr base, simrv::xlen::Address size,
                       simrv::core::Machine& machine, bool defer_reset = false,
                       std::shared_ptr<void> plugin_handle = nullptr);
    ~ExternalMmioDevice() override;

    ExternalMmioDevice(const ExternalMmioDevice&) = delete;
    auto operator=(const ExternalMmioDevice&) -> ExternalMmioDevice& = delete;
    ExternalMmioDevice(ExternalMmioDevice&&) = delete;
    auto operator=(ExternalMmioDevice&&) -> ExternalMmioDevice& = delete;

    void reset() override;

    [[nodiscard]] auto name() const -> const char* override { return name_.c_str(); }
    [[nodiscard]] auto base_address() const -> simrv::xlen::PhysAddr override { return base_; }
    [[nodiscard]] auto size() const -> simrv::xlen::Address override { return size_; }
    auto handle_request(const memory::TlChannelA& req, memory::TlChannelD& resp) -> bool override;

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

    void advance_cycles(uint64_t cycles) override;
    [[nodiscard]] auto has_cycle_ticking() const noexcept -> bool override;

   private:
    void initialize_host_services(simrv::core::Machine& machine) noexcept;
    [[nodiscard]] auto read_region(simrv::memory::MmioOffset offset, uint32_t width) -> uint64_t;
    void write_region(simrv::memory::MmioOffset offset, uint32_t width, uint64_t val);

    // Declared first so dlclose runs last after desc_->destroy(ctx_) finishes.
    std::shared_ptr<void> plugin_handle_{};
    SimRvHostServices host_services_{};
    const SimRvExternalDevice* desc_{nullptr};
    void* ctx_{nullptr};
    std::string name_;
    simrv::xlen::PhysAddr base_{};
    simrv::xlen::Address size_{0};
};

/**
 * @brief Load an external device shared library (.so) and register it with the device registry.
 * @param path_and_args Path or logical name of plugin, optionally followed by '=' and arguments.
 * @param registry PlatformDeviceRegistry to register the compatible string and factory into.
 * @return True on successful load and registration.
 */
auto load_external_device_plugin(std::string_view path_and_args, PlatformDeviceRegistry& registry,
                                 const std::filesystem::path& config_dir = {}) -> bool;

/**
 * @brief Resolves a logical extension/plugin name or path into an absolute file path.
 * Delegates to simrv::util::resolve_extension_path().
 * @param name_or_path Logical name (e.g. "mmc", "mydevice") or filename/path.
 * @param config_dir Optional directory of the originating .cfg file for relative lookup.
 * @return Resolved absolute filesystem path if found, or std::nullopt.
 */
auto resolve_device_plugin_path(std::string_view name_or_path,
                                const std::filesystem::path& config_dir = {})
    -> std::optional<std::string>;

/**
 * @brief Auto-discovers and loads an external device plugin matching a DeviceTree compatible
 * string.
 * @param compatible DeviceTree compatible property (e.g. "example,mmc").
 * @param default_args Default argument string to pass to the plugin if initialized.
 * @param registry PlatformDeviceRegistry to register the loaded device with.
 * @return True if a matching plugin was found and loaded.
 */
auto autodiscover_external_device_plugin(std::string_view compatible, std::string_view default_args,
                                         PlatformDeviceRegistry& registry) -> bool;

}  // namespace simrv::device

/**
 * @file Scaffolding.cpp
 * @brief Utilities for scaffolding starter CPU models and extension plugins.
 */
#include "simrv/util/Scaffolding.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <print>
#include <sstream>
#include <string>
#include <vector>

#include "simrv/core/CpuConfigParser.hpp"
#include "simrv/core/Logger.hpp"
#include "simrv/pipeline/CpuModel.hpp"
#include "simrv/util/FdtPatcher.hpp"

namespace simrv::util {

namespace {

namespace fs = std::filesystem;

struct DeviceSeed {
    std::string compatible = "custom,device";
    uint64_t base = 0x10050000ULL;
    uint64_t size = 0x1000ULL;
    uint32_t irq = 0;
};

auto escape_c_string(std::string_view value) -> std::string {
    std::string escaped;
    for (const char ch : value) {
        if (ch == '\\' || ch == '"') escaped.push_back('\\');
        if (ch == '\n')
            escaped += "\\n";
        else if (ch == '\r')
            escaped += "\\r";
        else if (ch == '\t')
            escaped += "\\t";
        else
            escaped.push_back(ch);
    }
    return escaped;
}

auto sanitize_c_identifier(std::string_view name) -> std::string {
    std::string result(name);
    for (auto& ch : result) {
        const bool is_alnum =
            (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
        if (!is_alnum && ch != '_') ch = '_';
    }
    if (result.empty() || (result.front() >= '0' && result.front() <= '9')) {
        result.insert(result.begin(), '_');
    }
    return result;
}

void write_extension_cmake(const fs::path& cmake_path, std::string_view target_name,
                           std::string_view source_file, std::string_view header_path) {
    std::ofstream cmake_file(cmake_path);
    cmake_file << "cmake_minimum_required(VERSION 3.20)\n"
               << "project(" << target_name << " LANGUAGES C)\n\n"
               << "# Find SimRV development package (provided by simrv-devel) if installed\n"
               << "find_package(SimRV 3.0 CONFIG QUIET COMPONENTS Development)\n\n"
               << "add_library(" << target_name << " SHARED " << source_file << ")\n\n"
               << "if(TARGET SimRV::simrv-devel)\n"
               << "    target_link_libraries(" << target_name << " PRIVATE SimRV::simrv-devel)\n"
               << "elseif(TARGET SimRV::devel)\n"
               << "    target_link_libraries(" << target_name << " PRIVATE SimRV::devel)\n"
               << "else()\n"
               << "    find_path(SIMRV_INCLUDE_DIR \"" << header_path << "\"\n"
               << "        HINTS ${SIMRV_DIR}/include $ENV{SIMRV_DIR}/include\n"
               << "              ${CMAKE_CURRENT_SOURCE_DIR}/../../../include\n"
               << "        PATH_SUFFIXES include\n"
               << "    )\n"
               << "    if(SIMRV_INCLUDE_DIR)\n"
               << "        target_include_directories(" << target_name
               << " PRIVATE ${SIMRV_INCLUDE_DIR})\n"
               << "    else()\n"
               << "        message(FATAL_ERROR\n"
               << "            \"SimRV headers not found. Install simrv-devel or pass "
                  "-DSIMRV_DIR=<path>.\")\n"
               << "    endif()\n"
               << "endif()\n\n"
               << "set_target_properties(" << target_name << " PROPERTIES\n"
               << "    PREFIX \"lib\"\n"
               << "    SUFFIX \".so\"\n"
               << "    OUTPUT_NAME \"" << target_name << "\"\n"
               << ")\n";
}

void print_next_steps(std::string_view out_path, std::string_view target_name,
                      std::string_view run_hint) {
    std::println(
        "\nNext steps:\n"
        "  1. Build:  cmake -S {0} -B {0}/build && cmake --build {0}/build\n"
        "  2. Verify: SIMRV_EXTENSION_PATH={0}/build simrv-tools extensions list\n"
        "  3. Run:    {1}\n"
        "  (Built library: {0}/build/lib{2}.so)",
        out_path, run_hint, target_name);
}

auto ensure_output_dir(std::string_view out_path) -> bool {
    std::error_code ec;
    fs::create_directories(out_path, ec);
    if (ec) {
        simrv::log::error("Failed to create directory {}: {}", out_path, ec.message());
        return false;
    }
    return true;
}

auto write_single_c_file(std::string_view out_path, const std::string& content,
                         std::string_view label) -> bool {
    std::ofstream ofs{std::string(out_path)};
    if (!ofs.is_open()) {
        simrv::log::error("Failed to open output file: {}", out_path);
        return false;
    }
    ofs << content;
    std::println("Generated {} C source at {}", label, out_path);
    return true;
}

auto scaffold_device_plugin_seeded(std::string_view name, std::string_view output,
                                   const DeviceSeed& seed) -> bool {
    if (name.empty()) {
        simrv::log::error("No device plugin name specified for scaffolding.");
        return false;
    }

    const std::string name_str = sanitize_c_identifier(name);
    const std::string target_name = "simrv-" + name_str + "-plugin";
    const std::string source_file = name_str + "_plugin.c";
    const std::string base_hex = std::format("0x{:x}", seed.base);
    const std::string size_hex = std::format("0x{:x}", seed.size);
    const std::string c_compatible = escape_c_string(seed.compatible);

    auto generate_c_source = [&]() -> std::string {
        std::ostringstream ss;
        ss << "/**\n"
           << " * @file " << source_file << "\n"
           << " * @brief External device plugin for " << name_str << ".\n"
           << " */\n"
           << "#include <stdint.h>\n"
           << "#include <stdlib.h>\n"
           << "#include \"simrv/device/ExternalDevice.h\"\n\n"
           << "typedef struct {\n"
           << "    const SimRvHostServices* services;\n"
           << "    uint32_t reg_control;\n"
           << "    uint32_t reg_status;\n"
           << "} DeviceState;\n\n"
           << "static int " << name_str << "_init(void** out_ctx, const char* args) {\n"
           << "    (void)args;\n"
           << "    if (!out_ctx) return -1;\n"
           << "    *out_ctx = NULL;\n"
           << "    DeviceState* st = (DeviceState*)calloc(1, sizeof(DeviceState));\n"
           << "    if (!st) return -1;\n"
           << "    *out_ctx = st;\n"
           << "    return 0;\n"
           << "}\n\n"
           << "static void " << name_str << "_reset(void* ctx) {\n"
           << "    DeviceState* st = (DeviceState*)ctx;\n"
           << "    if (!st) return;\n"
           << "    st->reg_control = 0;\n"
           << "    st->reg_status = 0;\n"
           << "}\n\n"
           << "static int " << name_str
           << "_read(void* ctx, uint64_t offset, uint32_t size, uint64_t* out_val) {\n"
           << "    DeviceState* st = (DeviceState*)ctx;\n"
           << "    if (!st || !out_val || size != 4) return 0;\n"
           << "    switch (offset) {\n"
           << "        case 0x00: *out_val = st->reg_control; break;\n"
           << "        case 0x04: *out_val = st->reg_status; break;\n"
           << "        default:   *out_val = 0; break;\n"
           << "    }\n"
           << "    return 0;\n"
           << "}\n\n"
           << "static int " << name_str
           << "_write(void* ctx, uint64_t offset, uint32_t size, uint64_t val) {\n"
           << "    DeviceState* st = (DeviceState*)ctx;\n"
           << "    if (!st || size != 4) return 0;\n"
           << "    switch (offset) {\n"
           << "        case 0x00: st->reg_control = (uint32_t)val; break;\n"
           << "        case 0x04: st->reg_status = (uint32_t)val; break;\n"
           << "        default: break;\n"
           << "    }\n"
           << "    return 0;\n"
           << "}\n\n"
           << "static void " << name_str << "_advance_cycles(void* ctx, uint64_t cycles) {\n"
           << "    (void)ctx; (void)cycles;\n"
           << "}\n\n"
           << "static void " << name_str << "_destroy(void* ctx) {\n"
           << "    free(ctx);\n"
           << "}\n\n"
           << "static void " << name_str
           << "_set_services(void* ctx, const SimRvHostServices* services) {\n"
           << "    DeviceState* st = (DeviceState*)ctx;\n"
           << "    if (st) st->services = services;\n"
           << "}\n\n"
           << "static const SimRvExternalDevice kDevice = {\n"
           << "    .api_version = SIMRV_EXTERNAL_DEVICE_API_VERSION,\n"
           << "    .name = \"" << name_str << "\",\n"
           << "    .compatible = \"" << c_compatible << "\",\n"
           << "    .default_base = " << base_hex << "ULL,\n"
           << "    .default_size = " << size_hex << "ULL,\n"
           << "    .init = " << name_str << "_init,\n"
           << "    .reset = " << name_str << "_reset,\n"
           << "    .read = " << name_str << "_read,\n"
           << "    .write = " << name_str << "_write,\n"
           << "    .destroy = " << name_str << "_destroy,\n"
           << "    .set_host_services = " << name_str << "_set_services,\n"
           << "    .advance_cycles = " << name_str << "_advance_cycles,\n"
           << "};\n\n"
           << "const SimRvExternalDevice* simrv_device_plugin_init(void) {\n"
           << "    return &kDevice;\n"
           << "}\n";
        return ss.str();
    };

    if (output == "-") {
        std::cout << generate_c_source();
        return true;
    }

    const std::string out_path = output.empty() ? (name_str + "_plugin") : std::string(output);
    if (out_path.ends_with(".c")) {
        return write_single_c_file(out_path, generate_c_source(), "device plugin");
    }
    if (!ensure_output_dir(out_path)) return false;

    const fs::path out_dir(out_path);
    std::ofstream(out_dir / source_file) << generate_c_source();

    std::ofstream(out_dir / (name_str + ".cfg"))
        << "# Platform configuration for " << name_str << " device plugin\n\n"
        << "[soc]\n"
        << "name = \"" << name_str << "_soc\"\n"
        << "device_policy = \"allow-unlisted\"\n\n"
        << "[memory]\n"
        << "dram_base = 0x80000000\n"
        << "dram_size = 0x10000000\n\n"
        << "[plugins]\n"
        << "device = \"./build/lib" << target_name << ".so\"\n\n"
        << "[device.custom-mmio." << name_str << "]\n"
        << "name = \"" << name_str << "\"\n"
        << "compatible = " << std::quoted(seed.compatible) << "\n"
        << "base = " << base_hex << "\n"
        << "size = " << size_hex << "\n"
        << "irq = " << seed.irq << "\n";

    write_extension_cmake(out_dir / "CMakeLists.txt", target_name, source_file,
                          "simrv/device/ExternalDevice.h");

    std::ofstream(out_dir / "README.md")
        << "# " << name_str << " Device Plugin for SimRV\n\n"
        << "Dynamically loadable MMIO device extension for SimRV (C ABI v2).\n\n"
        << "## Build Requirements\n"
        << "Headers are required at build time only:\n"
        << "- If `simrv-devel` is installed, CMake links `SimRV::simrv-devel` automatically.\n"
        << "- Otherwise pass `-DSIMRV_DIR=<path-to-simrv>`.\n\n"
        << "## Runtime Requirements\n"
        << "**None.** Compiled extensions have no runtime dependency on `simrv-devel`.\n\n"
        << "## Build\n"
        << "```bash\n"
        << "cmake -S . -B build\n"
        << "cmake --build build\n"
        << "```\n\n"
        << "## Verify Discovery\n"
        << "```bash\n"
        << "SIMRV_EXTENSION_PATH=./build simrv-tools extensions list\n"
        << "```\n\n"
        << "## Run with SimRV\n\n"
        << "Option 1: Using the generated platform config (paths resolve relative to the `.cfg`):\n"
        << "```bash\n"
        << "simrv --cli --config " << name_str << ".cfg -m guest.elf\n"
        << "```\n\n"
        << "Option 2: Direct CLI flag:\n"
        << "```bash\n"
        << "simrv --cli --plugin ./build/lib" << target_name << ".so -m guest.elf\n"
        << "```\n";

    std::println("Generated device plugin project template in {}", out_path);
    print_next_steps(
        out_path, target_name,
        std::format("simrv --cli --config {}/{}.cfg -m guest.elf", out_path, name_str));
    return true;
}

}  // namespace

auto scaffold_device_plugin(std::string_view name, std::string_view output) -> bool {
    return scaffold_device_plugin_seeded(name, output, DeviceSeed{});
}

auto scaffold_device_plugin_from_dtb(std::string_view dtb_path, std::string_view output) -> bool {
    std::ifstream input(std::string(dtb_path), std::ios::binary);
    if (!input) {
        simrv::log::error("Could not open DTB: {}", dtb_path);
        return false;
    }
    std::vector<uint8_t> blob{std::istreambuf_iterator<char>(input), {}};
    auto platform = read_fdt_platform(blob);
    if (!platform) {
        simrv::log::error("Could not read DTB: {}", platform.error());
        return false;
    }
    if (platform->devices.empty()) {
        simrv::log::error("DTB contains no importable MMIO device nodes.");
        return false;
    }
    std::println("MMIO devices found in {}:", dtb_path);
    for (size_t i = 0; i < platform->devices.size(); ++i) {
        const auto& device = platform->devices[i];
        std::println("  {}. {} ({}) base=0x{:x} size=0x{:x} irq={}", i + 1, device.name,
                     device.compatible, device.base.raw(), device.size, device.irq);
    }
    size_t choice = 0;
    if (platform->devices.size() == 1) {
        choice = 1;
    } else {
        std::print("Select a device to scaffold [1-{}]: ", platform->devices.size());
        if (!(std::cin >> choice)) choice = 0;
    }
    if (choice == 0 || choice > platform->devices.size()) {
        simrv::log::error("Invalid device selection.");
        return false;
    }
    const auto& selected = platform->devices[choice - 1];
    DeviceSeed seed{selected.compatible, selected.base.raw(), selected.size, 0};
    std::println(
        "\nNote: DTBs describe device identity and address ranges, not register layouts.\n"
        "The generated read/write handlers are editable starter examples.\n"
        "Custom MMIO configurations use irq=0; the DTB interrupt is not copied.");
    return scaffold_device_plugin_seeded(selected.name, output, seed);
}

auto scaffold_cfu_plugin(std::string_view name, std::string_view output) -> bool {
    if (name.empty()) {
        simrv::log::error("No CFU plugin name specified for scaffolding.");
        return false;
    }

    const std::string name_str = sanitize_c_identifier(name);
    const std::string target_name = "simrv-" + name_str + "-cfu";
    const std::string source_file = name_str + "_plugin.c";

    auto generate_c_source = [&]() -> std::string {
        std::ostringstream ss;
        ss << "/**\n"
           << " * @file " << source_file << "\n"
           << " * @brief Dynamic Custom Function Unit (CFU) plugin for " << name_str << ".\n"
           << " */\n"
           << "#include <stdint.h>\n"
           << "#include <stdlib.h>\n"
           << "#include \"simrv/execute/ExternalCfu.h\"\n\n"
           << "static uint32_t " << name_str
           << "_execute(uint32_t funct7, uint32_t funct3, uint32_t src1, uint32_t src2,\n"
           << "                             uint32_t* latency_cycles) {\n"
           << "    if (latency_cycles != NULL) {\n"
           << "        *latency_cycles = (funct3 == 1) ? 2 : 1;\n"
           << "    }\n"
           << "    switch (funct3) {\n"
           << "        case 0: return src1 + src2 + funct7;\n"
           << "        case 1: return src1 ^ src2;\n"
           << "        default: return src1 | src2;\n"
           << "    }\n"
           << "}\n\n"
           << "static uint64_t " << name_str
           << "_execute64(uint32_t funct7, uint32_t funct3, uint64_t src1, uint64_t src2,\n"
           << "                               uint32_t* latency_cycles) {\n"
           << "    if (latency_cycles != NULL) {\n"
           << "        *latency_cycles = (funct3 == 1) ? 2 : 1;\n"
           << "    }\n"
           << "    switch (funct3) {\n"
           << "        case 0: return src1 + src2 + (uint64_t)funct7;\n"
           << "        case 1: return src1 ^ src2;\n"
           << "        default: return src1 | src2;\n"
           << "    }\n"
           << "}\n\n"
           << "static void " << name_str << "_reset(void) {}\n\n"
           << "static uint32_t " << name_str
           << "_query_latency(uint32_t funct7, uint32_t funct3) {\n"
           << "    (void)funct7;\n"
           << "    return (funct3 == 1) ? 2 : 1;\n"
           << "}\n\n"
           << "static const struct SimRvCfuPlugin kPlugin = {\n"
           << "    .api_version = SIMRV_CFU_PLUGIN_API_VERSION,\n"
           << "    .execute = " << name_str << "_execute,\n"
           << "    .reset = " << name_str << "_reset,\n"
           << "    .execute64 = " << name_str << "_execute64,\n"
           << "    .query_latency = " << name_str << "_query_latency,\n"
           << "    .name = \"" << name_str << "\",\n"
           << "};\n\n"
           << "const struct SimRvCfuPlugin* simrv_cfu_init(void) {\n"
           << "    return &kPlugin;\n"
           << "}\n";
        return ss.str();
    };

    if (output == "-") {
        std::cout << generate_c_source();
        return true;
    }

    const std::string out_path = output.empty() ? (name_str + "_cfu") : std::string(output);
    if (out_path.ends_with(".c")) {
        return write_single_c_file(out_path, generate_c_source(), "CFU plugin");
    }
    if (!ensure_output_dir(out_path)) return false;

    const fs::path out_dir(out_path);
    std::ofstream(out_dir / source_file) << generate_c_source();

    std::ofstream(out_dir / (name_str + ".cfg"))
        << "# CPU and platform configuration for " << name_str << " CFU plugin\n\n"
        << "[cpu]\n"
        << "preset = \"balanced\"\n\n"
        << "[cfu]\n"
        << "enabled = true\n"
        << "opcode = \"custom-0\"\n"
        << "plugin = \"./build/lib" << target_name << ".so\"\n"
        << "default_latency = 1\n";

    write_extension_cmake(out_dir / "CMakeLists.txt", target_name, source_file,
                          "simrv/execute/ExternalCfu.h");

    std::ofstream(out_dir / "README.md")
        << "# " << name_str << " Custom Function Unit (CFU) Plugin for SimRV\n\n"
        << "Dynamically loadable CFU accelerator extension for SimRV (versioned C ABI).\n\n"
        << "## Build Requirements\n"
        << "Headers are required at build time only:\n"
        << "- If `simrv-devel` is installed, CMake links `SimRV::simrv-devel` automatically.\n"
        << "- Otherwise pass `-DSIMRV_DIR=<path-to-simrv>`.\n\n"
        << "## Runtime Requirements\n"
        << "**None.** Compiled extensions have no runtime dependency on `simrv-devel`.\n\n"
        << "## Build\n"
        << "```bash\n"
        << "cmake -S . -B build\n"
        << "cmake --build build\n"
        << "```\n\n"
        << "## Verify Discovery\n"
        << "```bash\n"
        << "SIMRV_EXTENSION_PATH=./build simrv-tools extensions list\n"
        << "```\n\n"
        << "## Run with SimRV\n\n"
        << "Option 1: Using the generated platform config (paths resolve relative to the `.cfg`):\n"
        << "```bash\n"
        << "simrv --cli --config " << name_str << ".cfg -m guest.elf\n"
        << "```\n\n"
        << "Option 2: Direct CLI flag:\n"
        << "```bash\n"
        << "simrv --cli --cfu-plugin ./build/lib" << target_name << ".so -m guest.elf\n"
        << "```\n";

    std::println("Generated CFU plugin project template in {}", out_path);
    print_next_steps(out_path, target_name,
                     std::format("simrv --cli --cfu-plugin {}/build/lib{}.so -m guest.elf",
                                 out_path, target_name));
    return true;
}

auto scaffold_parity_plugin(std::string_view name, std::string_view output) -> bool {
    if (name.empty()) {
        simrv::log::error("No RTL parity plugin name specified for scaffolding.");
        return false;
    }

    const std::string name_str = sanitize_c_identifier(name);
    const std::string target_name = "simrv-" + name_str + "-parity";
    const std::string source_file = name_str + "_parity_plugin.c";

    auto generate_c_source = [&]() -> std::string {
        std::ostringstream ss;
        ss << "/**\n"
           << " * @file " << source_file << "\n"
           << " * @brief RTL parity reference target plugin for " << name_str << ".\n"
           << " */\n"
           << "#include <stdio.h>\n"
           << "#include \"simrv/rtl/ParityPlugin.h\"\n\n"
           << "static int " << name_str << "_prepare(const SimRvRtlContext* ctx) {\n"
           << "    if (ctx == NULL) return 1;\n"
           << "    /* Build or prepare reference simulator artifacts here. */\n"
           << "    return 0;\n"
           << "}\n\n"
           << "static int " << name_str
           << "_run_benchmark(const SimRvRtlContext* ctx, const char* bench_name,\n"
           << "                                    const char* elf_path, SimRvParityResult* out) "
              "{\n"
           << "    if (ctx == NULL || bench_name == NULL || elf_path == NULL || out == NULL) {\n"
           << "        return 1;\n"
           << "    }\n"
           << "    out->benchmark_name = bench_name;\n"
           << "    out->rtl_cycles = 0;\n"
           << "    out->rtl_instructions = 0;\n"
           << "    out->simrv_cycles = 0;\n"
           << "    out->simrv_instructions = 0;\n"
           << "    out->matched = 0;\n"
           << "    out->divergence_cycle = 0;\n"
           << "    snprintf(out->error_message, sizeof(out->error_message),\n"
           << "             \"not implemented: run reference target for %s\", elf_path);\n"
           << "    return 1;\n"
           << "}\n\n"
           << "static void " << name_str << "_cleanup(const SimRvRtlContext* ctx) {\n"
           << "    (void)ctx;\n"
           << "}\n\n"
           << "static const SimRvRtlTarget kTarget = {\n"
           << "    .abi_version = SIMRV_RTL_PLUGIN_ABI_VERSION,\n"
           << "    .struct_size = sizeof(SimRvRtlTarget),\n"
           << "    .name = \"" << name_str << "\",\n"
           << "    .description = \"RTL parity reference target for " << name_str << "\",\n"
           << "    .prepare = " << name_str << "_prepare,\n"
           << "    .run_benchmark = " << name_str << "_run_benchmark,\n"
           << "    .cleanup = " << name_str << "_cleanup,\n"
           << "};\n\n"
           << "const SimRvRtlTarget* simrv_rtl_plugin_init(void) {\n"
           << "    return &kTarget;\n"
           << "}\n";
        return ss.str();
    };

    if (output == "-") {
        std::cout << generate_c_source();
        return true;
    }

    const std::string out_path = output.empty() ? (name_str + "_parity") : std::string(output);
    if (out_path.ends_with(".c")) {
        return write_single_c_file(out_path, generate_c_source(), "RTL parity plugin");
    }
    if (!ensure_output_dir(out_path)) return false;

    const fs::path out_dir(out_path);
    std::ofstream(out_dir / source_file) << generate_c_source();

    write_extension_cmake(out_dir / "CMakeLists.txt", target_name, source_file,
                          "simrv/rtl/ParityPlugin.h");

    std::ofstream(out_dir / "README.md")
        << "# " << name_str << " RTL Parity Target Plugin for SimRV\n\n"
        << "Dynamically loadable RTL parity adapter plugin implementing `SimRvRtlTarget` "
           "(ABI v1).\n\n"
        << "## Build\n"
        << "```bash\n"
        << "cmake -S . -B build\n"
        << "cmake --build build\n"
        << "```\n\n"
        << "## Verify Discovery\n"
        << "```bash\n"
        << "SIMRV_EXTENSION_PATH=./build simrv-tools extensions list\n"
        << "```\n\n"
        << "## Run with SimRV\n"
        << "```bash\n"
        << "simrv-parity --plugin ./build/lib" << target_name << ".so --list-targets\n"
        << "simrv-parity --plugin ./build/lib" << target_name << ".so " << name_str
        << " --config ./my-platform.cfg --work-dir ./parity-work\n"
        << "```\n";

    std::println("Generated RTL parity plugin project template in {}", out_path);
    print_next_steps(out_path, target_name,
                     std::format("simrv-parity --plugin {}/build/lib{}.so --list-targets", out_path,
                                 target_name));
    return true;
}

auto scaffold_cpu_model(std::string_view preset_name, std::string_view output) -> bool {
    const std::string target = preset_name.empty() ? "balanced" : std::string(preset_name);
    simrv::pipeline::CpuModelConfig cfg{};

    if (auto resolved = simrv::core::resolve_cpu_model_path(target)) {
        if (!simrv::core::load_cpu_config(*resolved, cfg)) {
            simrv::log::error("Failed to load CPU model '{}'", *resolved);
            return false;
        }
    } else if (auto p = simrv::pipeline::parse_cpu_model_preset(target)) {
        cfg = simrv::pipeline::make_cpu_model_preset(*p);
    } else {
        simrv::log::error(
            "Unknown CPU model preset '{}'. Valid presets: tiny, balanced, performance, custom "
            "(or pass a path to an existing .cfg file).",
            target);
        return false;
    }

    if (!output.empty() && output != "-") {
        const std::string out_path(output);
        if (!simrv::core::save_cpu_config(out_path, cfg, target)) {
            simrv::log::error("Failed to write CPU model to {}", out_path);
            return false;
        }
        std::println("Wrote CPU model configuration to {}", out_path);
        std::println("Next step: simrv --cli --ca --config {} -m guest.elf", out_path);
    } else {
        simrv::core::serialize_cpu_config(cfg, std::cout, target);
    }
    return true;
}

}  // namespace simrv::util
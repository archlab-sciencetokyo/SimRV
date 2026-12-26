# SimRV Changelog

All notable changes to SimRV are documented here.
Versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [v3.1.0-beta.1] — 2026-12-26

- Add PIPT, VIPT, and VIVT L1 cache indexing/tagging configuration (`indexing = "pipt"|"vipt"|"vivt"`) with strongly typed `CacheLineTag` / `CacheTagKind` and `PhysAddr physical_line` metadata, zero-allocation VIPT synonym candidate iteration, dirty-line preservation on VIPT synonym relocation, VIPT/VIVT coherence probe and `zero_line` handling, and `(V)`/`(P)` tag domain display in the cache inspector.
- Fix cycle-accurate (CA) pipeline consistency:
  - Avoid bypassing `ICache` on non-coherent CA fetches (`FetchStage.cpp`).
  - Flush younger in-flight pipeline stages on commit-time interrupts using an exact `trap_epoch_` counter instead of a next-PC heuristic, preserve `*pipe.retired` across commit-time interrupt resets, and guard fast-retire against pending H/VS interrupts.
  - Flush `ICache` on TLB flushes when VIVT tagging is active and use privilege context bits rather than virtual-address sign bits in `DecodeCache::flush_user()` (fixes Sv32 user/supervisor aliasing).
- Fix CFU and MMIO device consistency:
  - Stop `CfuUnit::query_latency()` from invoking `execute()`/`execute64()` on plugins without a `query_latency` callback (preventing state mutation during issue), and add missing `<format>` include.
  - Honor `TlChannelA::mask` on `PutPartialData` in `ExternalMmioDevice::handle_request()` and unify external capability adapters via `ExternalCapabilityDevice<HasFb, HasInput>`.
  - Add `SimpleFramebufferMmio` for non-DRAM `simple-framebuffer` apertures and bound MMIO accesses to `size_`.
- Complete AXI4, AIA, H-extension interrupt, config, CLI, and TUI consistency fixes:
  - Implement full AXI4 burst CPU requests (`process_axi4_request`), preserve 16-byte beat widths via `data_bytes`/`data_bytes_valid`, eliminate duplicate AXI4 request/response tracing, and wire `[axi] trace_axi` via `Bus::set_axi_trace_enabled()`.
  - Wire AIA `miselect`/`mireg`, `siselect`/`sireg`, `vsiselect`/`vsireg`, `mtopei`, `stopei`, `vstopei`, APLIC delegation/`genmsi`/IDC handling, runtime XLEN handling in `Imsic::csr_read`/`csr_write` (fixing hosted-RV32), level-sensitive deassertion and `sourcecfg` pending clears in `Aplic`, and AIA FDT generation.
  - Fix H-extension interrupt compliance: stop gating `hip.VSEIP` (`hgeip[VGEIN]`) by `hgeie`, clear `hstatus.GVA`/`SPV` on traps into HS-mode from HS/U-mode, and index vectored `vstvec` delivery by `vscause` rather than the unmapped hypervisor cause.
  - Reject unknown cache `indexing` values in `CpuConfigParser`, replace magic setting indices in `SystemConfigModal` with `SettingIndex`, expand L2 backing up to 128 KiB (16-byte lines), and add the `simrv profile` host-profiler subcommand.
  - Update the ACT4 RVA23 qualification suite configuration to Sail `0.17.1` and current upstream UDB schemas, and drop the Intel macOS CI runner and release target.

## [v3.0.1] — 2026-12-26

- Backport verified cycle-accurate, core, MMIO, CFU, AXI4, and AIA correctness fixes onto `v3.0.0`:
  - Flush younger in-flight pipeline stages on commit-time interrupts using an exact `trap_epoch_` counter, preserve `*pipe.retired` across commit-time interrupt resets, guard fast-retire against pending H/VS interrupts, and include CA interconnect-wait guards.
  - Stop bypassing `ICache` on non-coherent cycle-accurate instruction fetches.
  - Fix `DecodeCache::flush_user()` to classify user vs. supervisor entries by privilege context bits (`way.ctx & 0x3u`) instead of VA sign bits (Sv32 isolation).
  - Stop `CfuUnit::query_latency()` from calling `execute()`/`execute64()` on plugins without a `query_latency` callback (preventing state mutation during issue) and add missing `#include <format>`.
  - Honor `TlChannelA::mask` on `PutPartialData` in `ExternalMmioDevice::handle_request()` and unify external capability adapters while preserving exact `dynamic_cast` semantics.
  - Align AXI4 RV32 wide-beat lane/data-byte handling across all channel paths and eliminate duplicate coarse trace calls for `BusProtocol::Axi4`.
  - Use runtime hart XLEN in `Imsic::csr_read`/`csr_write` (hosted-RV32), clear level-sensitive `Aplic::set_irq()` sources on deassertion, wire APLIC delegation/`genmsi`/IDC and `mtopei`/`stopei`/`vstopei`, and allow `Smaia`/`Ssaia` access to `miselect`/`mireg`/`siselect`/`sireg`/`vsiselect`/`vsireg`.
  - Fix H-extension interrupt compliance: stop gating `hip.VSEIP` (`hgeip[VGEIN]`) by `hgeie`, clear `hstatus.GVA`/`SPV` on traps into HS-mode from HS/U-mode, and index vectored `vstvec` delivery by `vscause` rather than the unmapped hypervisor cause.
  - Update the ACT4 RVA23 qualification suite configuration to Sail `0.17.1` and current upstream UDB schemas.

## [v3.0.0] — 2026-11-18

- Promote SimRV 3.0.0 General Availability (GA): dual-width (RV32 / RV64) C++23 RISC-V simulator with interactive TUI workbench, classroom missions, GDB RSP, Spike lockstep, dynamic `.cfg` CPU/SoC/bus/pipeline models, external CFU/MMIO device/parity plugins, and native C++ tooling/packaging.
- Complete ISA and core correctness audit fixes ahead of GA:
  - Fix `Zfinx`/`Zdinx`/`Zhinx` `DecodeCache` fast-path fallback, `fcsr`/`fflags`/`frm` presence and `mstatus.FS` preservation, `Zfa` `FLI.*`/`FROUND*` decoding, and `RV32E` < 16 operand enforcement.
  - Forward scalar crypto `funct7` (`bs`) across cycle-accurate pipeline stages, prevent `Zcmp`/`Zcmt` CA register clobbering, enforce `RV32E` `CM.MVA01S`/`CM.MVSA01` limits, and sign-extend 32-bit `Zcmp`/`Zcmt` targets.
  - Harden `Ssdbltrp`/`Smdbltrp`/`Zicfilp` `mstatus` masks, `Smrnmi` pending-trap state clearing, hosted-RV32 `menvcfg*`/`mcyclecfg*`/`minstretcfg*` high/low updates, `Ssaia`/`Hvien` CSR trapping, `Zvfbfmin`/`Zvfbfwma`/`Zvbb` widening vector writeback and `Zvfh` NaN-boxing, `MachineInit`/CLI config overrides, CMO 32-bit address truncation & dynamic cache-line sizes, L3->L2 slice extraction, and runtime FDT extension/XLEN/MMU advertising.
  - Fix `InstructionExplainer` `Zcmp`/`Zcmt` compressed decoding and Wave 1–3 spec catalog coverage, vector `register_write` JSON trace quoting, JSON schemas (`soc-manifest`, `inspection-report`, `release-manifest`), CI workflows, documentation/manpages, and native `simrv-release-check` / `simrv-evidence` / `simrv-linux-builder` tooling.

## [v3.0.0-rc.20] — 2026-11-15

- Replace hardcoded ISA and pipeline presets with dynamic `IsaSpec` parsing, model discovery (`configs/models/*.cfg` with `extends` inheritance), and `kPipelineCatalog` / `PipelineTopology` NTTP specialization.
- Introduce protocol-neutral `Bus` interface with `TemplatedBus<BusProtocolSpec>` explicit instantiations for `tilelink-c`, `tilelink-uh`, `tilelink-ul`, `axi4`, and `axi4-lite`, plus `--bus <PROTOCOL>` CLI and `[bus]` SoC config support.
- Specialize fast-path memory accesses (`MemoryTopologySpec`, `RamView::read_fast<T>`/`write_fast<T>`), MMU/PTW walks (`SvModeSpec` for Sv32/Sv39/Sv48/Sv57), and shared FP/vector helpers (`FloatTraits`, `dispatch_sew`, `for_each_active_element`).
- Add `rvb23u64` / `rvb23s64` (`rvb23`) architecture profiles and `profile_default_isa_string` mapping across RVA20/RVA22/RVB23/RVA23.
- Improve CoreMark throughput on `rv64-native-release` to 637.70 MIPS median (+6.7% faster than Spike).

## [v3.0.0-rc.19] — 2026-11-12

- Modernize CLI execution summary with adaptive duration units, visual progress bars, peak/average MIPS tracking, and conditional RVC share display.
- Add rootless DHCP and DNS NAT networking through libslirp for supported Ethernet devices.
- Improve bare-metal fast-path throughput.
- Report host cache topology in `simrv doctor`.
- Reduce ELF loading and initialization overhead.
- Fix misaligned branch and jump exceptions in bare-metal fast execution when compressed instructions are disabled.
- Fix missing UART line interrupts when the receive FIFO overruns.
- Fix vector memory instructions being rejected when scalar floating-point state is disabled.
- Flush UART buffers immediately in CLI mode so interactive guest prompts appear without latency.
- Remove redundant termination logs prior to the execution summary box.
- Fix RV32 guest compatibility on RV64 for selective TLB invalidation, SBI RFENCE, and SSTC `stimecmp` timer CSRs.
- Filter 64-bit-only pointer-masking extensions in FDT generation for RV32 guests.
- Fix MMIO routing for overlapping device windows with holes and reject accesses that cross device boundaries.
- Fix reservation invalidation for cache-block zeroing, DMA writes, and oversized writes in native RV32.
- Reject VirtIO DMA addresses that exceed the native guest physical-address width instead of aliasing low RAM.
- Reject out-of-range DMA addresses supplied by external device plugins.
- Reject invalid VirtIO queue sizes, overflowing ring ranges, and out-of-range descriptor indices.
- Discard stale deferred VirtIO block and network completions after queue reset or reconfiguration.
- Fix unsupported wide direct data-cache accesses in native RV32.
- Allow serial plugins to replace the configured UART and compatible MMIO plugins to replace standalone power and RTC devices. Plugin MMIO errors now reach the guest.
- Allow custom MMIO plugins to provide a framebuffer for the TUI.
- Allow MMIO plugins to receive host keyboard events and add an optional RV98 PS/2 keyboard plugin.
- Fix missed TUI display updates for small framebuffers and rows with trailing bytes.
- Fix garbled Sixel framebuffer colors in the TUI.
- Fix DHCP and DNS timeouts on rootless Ethernet networking.
- Fix a multi-hart cycle-mode hang when pausing execution.
- Fix secondary harts stopping after switching execution modes in multi-threaded simulations.
- Fix RAM view lookups that could wrap across the physical address limit.
- Fix cache prewarming for ELF segments loaded at RAM-relative addresses or near the physical address limit.
- Fix spurious NUL characters in the RVComp UART by using its serial device plugin.
- Improve RVComp MMC support, device-tree boot arguments, and startup diagnostics in the TUI.
- Fix Linux packages so optional plugin libraries are installed with the tools package.
- Publish a statically linked Linux AArch64 archive with a generic ARMv8-A baseline for 64-bit ARM systems.

## [v3.0.0-rc.18] — 2026-11-04

- Implemented dynamic External Device Plugin C ABI (`SimRvExternalDevice`, `SimRvHostServices`), decoupling model-specific MMIO peripherals (`rvcomp-mmc`, `rvcomp-reset`, `rvcomp-ethernet`) from SimRV core into modular plugins.
- Decoupled custom hardware models (`cfu-provingground`, `rvproc`, `rvcomp`), replacing core hardcodes with modular plugins (`plugins/cfu-provingground`, `plugins/rvcomp-*`) and declarative configuration flags (`mmio_console_redirect`, `bram_prewarm`).
- Added CMake options `SIMRV_BUILD_PLUGINS`, `SIMRV_BUILD_RVCOMP_PLUGINS`, and `SIMRV_BUILD_CFU_PLUGINS` to allow standalone generic builds without any bundled hardware plugins.
- Added automatic Devicetree compatible plugin auto-discovery and multi-directory search resolution (`--plugin <name>[=args]` and `.cfg` `[plugins]` support).
- Corrected 32-bit architectural personality CSR MISA read on RV64 implementations to reflect MXL bit 30, preventing illegal instruction traps during 32-bit firmware and kernel boot.
- Unified dual extension model across pipeline custom function units (`--cfu-plugin`, `custom-0`) and interconnect memory-mapped peripheral plugins (`--plugin`).
- Formalized PLIC physical input level tracking across all interrupt sources, eliminating hardcoded IRQ assumptions on completion.
- Added dynamic PLIC priority and threshold arbitration re-evaluation upon register MMIO writes.
- Formalized APLIC direct-mode interrupt de-assertion and delivery lifecycle.
- Added ACLINT 32-bit MMIO timer word writes (0x7ff8/0x7ffc) and multi-hart timer interrupt re-evaluation.
- Paced UART cycle advance in fast OS kernel batch execution to eliminate tight polling stalls.
- Unified multi-hart CLINT/ACLINT `mtime` single-timebase synchronization across fast execution paths.
- Enforced illegal instruction exceptions on write attempts to architecturally read-only CSRs.
- Enforced physical memory protection (PMP) on Hypervisor G-stage intermediate PTE fetches.

## [v3.0.0-rc.17] — 2026-11-02

- Added architectural signature dumping (`--signature <file>`) for ACT conformance evaluation.

## [v3.0.0-rc.16] — 2026-10-26

- Implemented standard RVA23 profile as default architecture configuration, incorporating Zicond (czero.eqz, czero.nez), Cache Management Operations (CMO: cbo.clean, cbo.flush, cbo.inval, cbo.zero), and Fine-Grained Address-Translation Invalidation (Svinval: sinval.vma, sfence.w.inval, sfence.inval.ir).
- Formalized RISC-V Privileged specification compliance, standard trap/exception priority ordering, SBI v3.0 interface handling, and STCE / stimecmp supervisor timer interrupt scheduling.
- Implemented Page Directory Cache (PDC) optimization for 2-level Sv39 page walks and corrected physical page number (PPN) upper-bit masking.
- Implemented parallel NOR Flash (PFlash) emulation for UEFI firmware code and non-volatile variable persistence with CFI query interfaces.
- Added standard Flattened Device Tree (FDT) platform generator and standalone zero-dependency UEFI GPT disk image creation utility (scripts/create_uefi_disk.py).
- Formalized RISC-V Zihpm hardware performance counters and interconnect telemetry profiling.
- Centralized TUI action, inspector page, CLI option, and SoC platform-map metadata to reduce behavior drift.
- Added visible TileLink bus contention reporting and a classroom mission workflow for guided ISA examples.
- Added restart confirmation for machine and CPU model changes; unchanged CPU models no longer restart the simulator.
- Clarified live forwarding status, slow-mode detail capture, package contents, and source-only sample build requirements.

## [v3.0.0-rc.15] — unreleased

- Interactive terminal text selection polish with double-click word selection, triple-click line selection, and automatic OSC 52 clipboard export.
- Interactive Hex and ASCII byte click navigation and editing in MemoryModal.
- Real-time case-insensitive search and prefix filtering across file pickers and tool pickers.
- Classroom and mission mode text reflow for compact screens and objective completion status indication.
- Resolved keybinding conflict between Hex Memory Inspector (`[d]`) and pane scrolling, harmonizing all keyboard and scroll mechanics.

## [v3.0.0-rc.14] — 2026-10-20

- Interactive full-screen hex dump and memory inspector modal with cursor navigation, address seeking, and multi-format word interpretation.
- In-place memory byte and word editing during simulation pause.
- Hardware cache data prefetcher and TileLink-C Coherence Hub telemetry integration in InspectorPaneCache.
- Multi-hart SMP visual switcher modal and universal pane redirection.
- Pipeline hazard operand forwarding network and branch predictor confidence meter visualization.

## [v3.0.0-rc.13] — 2026-10-20

- Standard RISC-V Sdtrig extension hardware watchpoints (`check_triggers_mem`) for load and store data access matching.
- TUI hardware trigger management and status integration in BreakpointModal.
- RVV 1.0 single-page strided vector memory fast-paths (`vlse` / `vsse`).
- Host-vectorized SIMD reduction trees for vector integer operations (`vredsum`, `vredmax`, `vredmin`).
- Microarchitecture L1/L2 hardware data stream/stride prefetcher for detailed and cycle-accurate pipeline modes.
- TUI `vtype`-aware dynamic vector register file grid inspector with active versus tail element differentiation.

## [v3.0.0-rc.12] — 2026-10-19

- Intra-chunk direct branch pre-linking in DecodeCache.
- Contiguous DRAM memory chaining in fast execution kernels.
- Multi-page unit-stride vector memory transfer chunking.
- Contiguous unmasked vector integer SIMD batching.
- Standard RISC-V Sdtrig extension (`tselect`, `tdata1`, `tdata2`, `tdata3`, `tinfo`) hardware triggers.
- TUI pipeline flight flow inspector view.

## [v3.0.0-rc.11] — 2026-10-19

- Direct Soft TLB host-page fast-path translation and redundant PMP bypass.
- PCIe MSI and MSI-X message-signaled interrupt capability and routing to AIA.
- Basic-block straight-line instruction chaining in instruction-fast mode.
- Cycle-accurate pipeline kernels and register scoreboard hazard detection optimization.
- Multi-threaded SMP zero-syscall steady-state barrier synchronization with cacheline-isolated atomics.
- Unified SMP concurrency architecture (`SingleThreaded` / `MultiThreaded`) and removal of obsolete CLI flags.
- Deterministic platform timing clock divider calculation.

## [v3.0.0-rc.10] — 2026-10-15

- Removed the local socket TUI attachment workflow and its installed `simrv/net` interfaces.
- Removed the ambiguous `--trace-pc` alias; use `--trace-pc-range` for architectural trace filters.
- Removed legacy `--trace-pc-period` and `-I, --dump-init` bringup options.
- Optimized simulation hot paths: elided mutex acquisition and heap operations in pending input servicing, added network device polling guard, switched to direct RamView address containment, streamlined tohost checking, and optimized fast kernel retired instruction accounting.

- **Device Tree Architecture Modernization**:
  - Replaced the in-tree synthetic device tree generator (`FdtGenerator`) with a lightweight, robust device tree patcher (`FdtPatcher`).
  - Standardized full-system Linux boots on user-supplied or environment-configured base DTBs (`-f/--dtb`, `--buildroot-output`, or `SIMRV_LINUX_DTB`), automatically patching guest memory range and SMP core availability while preserving original hardware nodes, interrupt maps, and kernel boot arguments.
  - Retired the legacy synthetic `--dtb dynamic` option in favor of authoritative DTBs.
- **Ratified RISC-V Specification Alignment**:
  - Aligned with Privileged Architecture 1.13: added standard exception causes `SoftwareCheck` (cause 18) and `HardwareError` (cause 19).
  - Implemented standard ratified CSRs with full M/S/U privilege enforcement and RV32/RV64 legality checks:
    - Sstc Extension: `stimecmp` (0x14D) and `stimecmph` (0x15D, RV32).
    - Privileged 1.13 Environment Config: `menvcfg` (0x30A), `menvcfgh` (0x31A, RV32), and `senvcfg` (0x10A).
    - Counter Inhibit: `mcountinhibit` (0x320).
    - Smepmp Enhanced PMP Security Config: `mseccfg` (0x747) and `mseccfgh` (0x757, RV32) with automatic PMP fast-status refresh and TLB invalidation on writes.
  - Hardened Smepmp security tracking: `has_locked_pmp` now enforces M-mode lockdown when `mseccfg.MML` or `mseccfg.MMWP` is active.
  - Aligned with SBI v2.0 / v3.0: added standard ratified error codes (`InvalidState`, `BadRange`, `Timeout`, `Io`) and `FWFT` (Firmware Features) extension ID.
- **Ratified ISA Naming & Deprecation**:
  - Replaced legacy draft single-letter `b` presets with standard ratified multi-letter presets (`gczb`, `gczbv`, `gcv`, `rv32gczb`, `rv64gczb`, `rv32gczbv`, `rv64gczbv`, `rv32gcv`, `rv64gcv`).
  - Explicitly reject legacy draft shorthands (`gcbv`, `rv32gcbv`, `rv64gcbv`, `gcb`, `rv32gcb`, `rv64gcb`) with helpful actionable error diagnostics directing users to ratified equivalents.
- **Unified Platform Configuration & Memory Map Hardening**:
  - Consolidated CPU microarchitecture and SoC platform configurations into a single canonical `--config <PRESET | FILE>` CLI option, retiring `--cpu-config`, `--cpu-model-file`, `--model-file`, and `--soc` with clean error diagnostics.
  - Added canonical `--validate-config <FILE | PRESET>` to validate CPU model or SoC platform configurations and presets, retiring undocumented check aliases (`--check-cpu-model`, `--verify-cpu-model`, `--export-soc-manifest`, `--export-cpu-model`).
  - Fixed `--dump-soc-manifest` to resolve and dump custom `.cfg` files in addition to built-in presets.
  - Hardened memory mapping: `MachineConfig::validate()` and `SoCConfig::validate()` strictly check DRAM address overflow and prevent DRAM from overlapping any active MMIO device or auxiliary memory region.
  - Enhanced system bus router to detect and reject overlapping MMIO node registrations during machine initialization.
  - Corrected guest Linux DTB pointer setup in register `a1` to dynamically compute `config.memory.dram_base + dtb_offset` for non-standard DRAM base addresses.
  - Enhanced `FdtPatcher` with NOP token skipping before root nodes, `boot_cpuid_phys` preservation, dynamic memory unit address synchronization (`memory@<dram_base>`), guaranteed `device_type = "memory\0"`, and 8-byte DTB blob alignment.
  - Fixed `CpuConfigParser` to recognize `[device.*]` and `[smp*]` sections as platform metadata without spurious unknown section warnings on combined configs.
  - Enforced rejection of legacy draft `gcbv` shorthands in CPU model configurations and automated Zb extension expansion for `gczb` and `gczbv`.
- **CLI & Output Cleanliness**:
  - Restricted headless startup banner emission exclusively to `CliAction::Run`, ensuring utility and diagnostic actions (`--dump-cpu-model`, `--scaffold-cpu-model`, `--validate-config`, `--explain-inst`, etc.) write pure, unpolluted output suitable for piping and scripting.
  - Documented `--step-delay <US>` in CLI help, completions, and user documentation.
  - Added canonical `--log-stderr` CLI option to route all simulator diagnostic and lifecycle logs to `stderr` instead of `stdout`, keeping `stdout` reserved for guest program output during piping.
- **Unix Behavior & Piping Hardening**:
  - Replaced unconditionally ignored `SIGINT` with proper CLI signal handlers for `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGQUIT`, and `SIGPIPE`, allowing clean Ctrl+C interruption and standard Unix exit statuses (`128 + SIG`).
  - Added global terminal state restoration tracking to `TerminalModeGuard` to guarantee that interactive CLI runs cleanly restore the user's terminal mode on all paths (normal exit, exceptions, and terminating signals).
  - Protected `Uart::start_input_thread()` against kernel `SIGTTIN` suspension when running as a background job on a terminal without owning the foreground process group.
  - Ensured fatal simulator halts (`UnhandledTrap`, `LockstepDivergence`, `GuestCrash`) map to non-zero exit codes (`HostExitCode::ExecutionError`, code 5).
  - Supported standard input streaming (`-`) for `--config -` and `--validate-config -`.
- **TUI & Inspection Improvements**:
  - Fixed branch predictor selection cycle in `SystemConfigModal` so `BranchPredictorType::Disabled` can be selected.
- Removed legacy C++ aliases `CSRValue`, `CSRAddress`, `CsrAddress`, and `GCBV`.
- **TUI Sixel Integer Scaling & 800x600 Framebuffer Architecture**:
  - Enforced strict integer scaling ($1\times, 2\times, 3\times$ integer replication and $1/2\times, 1/3\times$ integer divisor downsampling) in Sixel image generation, preventing fractional pixel distortion, blurring, and aliasing artifacts.
  - Upgraded standard framebuffer resolution from 640x480 to 800x600 across `MachineConfig`, DTB templates (`virt-rv64.dts`, `virt-rv32.dts`), and Linux boot scripts, paired with dynamic guest DTB geometry auto-adaptation in `FdtPatcher` and `MachineInit`.
  - Added pixel-accurate cell and SGR-pixel mouse coordinate scaling mapped to arbitrary display resolutions.
- Improved execution, MMIO routing, and terminal rendering performance.
- **PCIe & MMIO Subsystem Modernization**:
  - Implemented full 64-bit BAR probe sizing and 64-bit MMIO data transfers (`PciMmioData`).
  - Implemented PCIe INTx level deassertion on VirtIO ISR register reads (`0x200..0x2FF`) and device reset.
  - Centralized physical DRAM DMA read/write transfers with bounds checking and CoherenceHub line invalidation in `MemorySubsystem::dma_read` and `dma_write`.

## [v3.0.0-rc.9] — 2026-10-08

- Added VirtIO filesystem support on MMIO and PCI, backed by a host-shared directory, and
  improved block-device flush handling so guest filesystem changes can be persisted safely.
- Added runtime copy-on-write overlays for Linux disk images, keeping the published base image
  unchanged across guest runs; simplified image paths and removed the obsolete disk-clone helper.
- Improved the Linux boot and desktop workflow, including Linux 7.2.9 images, hostname/network
  startup diagnostics, PTY availability, and clearer simulator log messages in the TUI.
- Expanded TUI file loading and UART interaction, including Buildroot output directories,
  navigation/search, and terminal transcript improvements.
- Extended custom SoC configuration and documentation for reusable MMIO devices, presets, and
  Buildroot-based images.

## [v3.0.0-rc.8] — 2026-10-07

- Removed the deprecated `--platform` alias; use `--soc` to select a SoC preset.
- Restricted `--trace-pc` to inclusive PC ranges and retained `--trace-pc-period` for sampling.
  Removed deprecated `[platform]` and `[uart]` CPU/SoC config sections in favor of `[soc]` and
  `[device.uart]`, with parser diagnostics that name the replacement.
- Removed the unused pipeline-only CPU config loader and vector-copy trace-history compatibility
  adapter, along with stale TUI action aliases.
- Reused a cached RAM view across each instruction-fast execution batch, avoiding repeated view
  construction in cached loads and stores. Performance evidence remains non-blocking and is
  recorded separately.

## [v3.0.0-rc.7] — 2026-10-06

- Added opt-in `registers.jsonl` FP/vector destination-write tracing with exact before/after bits,
  architectural context, and schema documentation; existing retirement records are unchanged.
- Clarified that architectural checkpoints restore guest register/PC state but do not persist GDB
  sessions, breakpoints, or RSP negotiation state.
- Avoided terminal raw-mode setup for CLI runs without foreground-terminal ownership, removing a
  spurious warning in redirected and non-interactive execution.
- Polished terminal presentation: honor `NO_COLOR`, `FORCE_COLOR`, and `TERM=dumb`, choose the TUI
  only for a foreground interactive terminal, remove the misleading TUI quit hint from CLI startup,
  add OSC 8 links to CPU-model paths where supported, align and wrap CLI help, and standardize
  invalid-option diagnostics.
- Added optional OSC 22 pointer-shape feedback over clickable TUI controls, gated on terminal
  capability detection and restored on exit; unsupported terminals and terminal themes are left
  unchanged.
- Added Bash, Zsh, and Fish shell completions for common options, enum values, and path arguments;
  completions ship with the runtime install component and do not alter CLI parsing.

## [v3.0.0-rc.6] — 2026-10-06

- Source builds now default to the isolated `/usr/local/simrv` install prefix (executable at
  `/usr/local/simrv/bin/simrv`); CPack distro packages retain their standard `/usr` layout.
- `--isa` now accepts the standard `rv32g`/`rv64g` shorthand separately from `GC`, and canonical
  multi-letter `Zicsr`, `Zifencei`, and `Zicntr` extensions,
  including supported ratified 2.0 version suffixes. The concise `rv64gc_zicntr2p0` spelling
  reflects that `G` already implies `Zicsr` and `Zifencei`; the expanded spelling remains accepted
  for compatibility.
- Preserved the architectural MISA.X indication for SimRV's documented non-standard trace
  extension in the TUI ISA editor, avoiding an unnecessary simulator reconfiguration when changing
  execution precision.
- Standardized MMIO event payloads with an explicit `latency_cycles` field (`null` when the
  simulator does not model per-access device latency) and added a CLI regression for lifecycle
  timestamps/order, lifecycle/retirement stream separation, and schema-1 retirement compatibility.
- Added schema-2 lifecycle, call, and device event envelopes using architectural `U`/`S`/`M`
  privilege names; lifecycle output now records initialization, running, and completion transitions.
  Trace metadata includes the build commit, lowercase runtime MISA ISA string, trace level,
  guest image path and SHA-256, configuration SHA-256, command-line argument vector, and host
  platform identity, plus the effective registered MMIO devices and fixed VirtIO RNG seed.
- Added a level-1 `interrupts.jsonl` stream for architectural interrupt entry and xRET return,
  plus pending-state assertion/deassertion edges. Records include delegated CSR-bank names, cause
  values, saved PCs, handler PCs, source components, and nesting depth.
- Added level-4 TileLink-C transaction events in `bus.jsonl`, preserving protocol source/sink IDs
  and labeling them as bus identifiers rather than hart IDs. Request/response records now include
  sequence, hart/master, target, transfer width and byte enables, data, request/completion cycles,
  modeled latency, and denial/corruption status when applicable.
- Added level-4 `pipeline.jsonl` stall events directly from the cycle-accurate pipeline, independent
  of TUI execution-detail capture, with per-stage PCs, remaining latency, and stall reason.
- Added level-1 DMA scheduler start/completion events to `devices.jsonl`, correlating generic DMA and
  VirtIO transfers by run-local transfer ID, source component, byte count, and modeled timing.
- Added a deterministic guest execution fixture covering an ACLINT MSWI MMIO write, device-raised
  interrupt assertion, handler entry/return, correlated TileLink request/response, and `tohost`
  completion.
- Added pre-serialization event-name, hart, and inclusive cycle-range filters for architectural
  event streams; lifecycle records remain unfiltered and selected filters are recorded in metadata.
- Added an inclusive architectural PC-range filter, retaining the legacy numeric `--trace-pc`
  sampling behavior and accepting ranges through `--trace-pc` or `--trace-pc-range`.
- Added exact ELF-symbol and component-name filters through `--trace-function` and
  `--trace-device`; filters are applied before serialization and included in run metadata.
- Added level-4 `memory.jsonl` events for successfully retired scalar loads, stores, and AMOs,
  distinguishing RAM, MMIO, unmapped, and unresolved physical translations while keeping detailed
  device accesses in `devices.jsonl`.
- Added level-4 `memory_fault` events for precise synchronous scalar load/store/AMO faults, carrying
  the effective address, attempted store value when relevant, architectural cause, and `tval`.
- Added cycle-scheduled architectural checkpoints with non-overwriting names and JSON sidecars
  describing cycle, hart PCs/privilege, RAM and checkpoint hashes, and replay limitations.
- Added sparse retirement indexes with byte offsets every 256 records, enabling downstream tools
  to seek approximately by cycle, hart, PC, or event type without loading the full JSONL trace.
- Added opt-in gzip compression for retirement traces via a `.gz` `--arch-trace` path. The
  decompressed schema-1 records remain unchanged; compressed traces omit the plain-byte-offset
  index, and runtime zlib is required. Other trace streams remain JSONL.
- Schema-2 MMIO, trap, and SBI events and their cycle filters now use architectural `mcycle`; legacy
  text logs retain their existing `mtime` notation.
- Architectural device tracing now records MMIO successes, mapped access faults, and unmapped
  accesses without requiring the legacy detailed-log option, attributed to the requesting hart and
  instruction PC.
- Added guest annotations through SimRV's custom U-level CSR `0x800`, with C and assembly helpers
  and per-hart `marker_begin`, `marker_end`, and `marker` events in `markers.jsonl`. The `misa.X`
  bit advertises the non-standard extension; Spike's standard ISA string intentionally omits it.
- Kept return destinations in the standard `target_pc` field without duplicating them as
  `return_pc`; call events retain `return_pc` because it identifies the call's link address.
- Fixed cycle-accurate architectural retirement traces to record the retiring pipeline slot's
  PC, instruction, operation, and next PC without depending on TUI execution-detail capture.
- Added optional schema-versioned `call` and `return` JSONL events to `--arch-trace`, including
  hart, cycle, source/target/return PCs, and dynamic call depth. Existing `retire` events remain
  compatible.
- Added optional ELF function attribution to schema-2 events that carry a source or fault PC; the
  field is omitted when the loaded symbol table cannot resolve the address.
- Added `--log-format text|json|json-pretty` for human-readable or machine-readable diagnostic
  output. Architectural JSONL trace artifacts retain their own stable schemas and are unaffected.

## [v3.0.0-rc.5] — 2026-10-04

This release candidate adds the standard Linux and FPGA-ready boot profiles and completes the
interactive Alpine login/privilege profiling path.

- Add opt-in Alpine debug and Buildroot FPGA profiles with separable OpenSBI, Linux, DTB, and
  journaled ext4 artifacts plus reproducibility manifests.
- Use conventional BusyBox `/sbin/init`, serial getty, ext4 UUID/label mounting, and explicit
  debug-only early-userspace tracing.
- Qualify authenticated serial login, post-login JWM startup, root-to-nobody privilege checks,
  and clean poweroff/reboot on disposable filesystem clones.
- Improve the Linux PTY harness for direct UART input and Alpine shell prompt detection.

## [v3.0.0-rc.4] — 2026-10-04

This release candidate hardens the Linux GUI smoke path and makes repeated profiling safer.

- Bundle the Alpine X11/JWM desktop stack when host-side RISC-V emulation is available, refresh
  guest font caches, and remove the optional `xclock` dependency so JWM starts reliably.
- Build the Linux root filesystem as standard journaled ext4, validate it with `e2fsck`, and add
  a safe per-run clone helper for profiling and emulator smoke tests.
- Use the absolute `/sbin/switch_root` path in the initramfs handoff.

## [v3.0.0-rc.3] — 2026-10-03

This release candidate clarifies SimRV terminology by reserving “profile” for standards-defined
RISC-V profiles and naming SimRV-selectable configurations as presets.

### Terminology

- Renamed the C++ `CpuModelProfile` API to `CpuModelPreset` and made `--cpu-preset` the
  only supported CLI spelling.
- Renamed the C++ ISA preset API to `IsaPreset`, including parser, serializer, and runtime
  configuration names.
- Renamed CPU-model configuration keys to `preset`/`cpu_preset` and ISA configuration to
  `isa_preset`.
- Made the Alpine/JWM Games submenu idempotent so repeated boots do not duplicate it on the
  persistent root filesystem.

## [v3.0.0-rc.2] — 2026-10-03

This release candidate hardens the 3.0 GA workflow around portable operation, capability
discovery, and reproducible release qualification.

### Release workflow and diagnostics

- Added `simrv --isa-info` to expose the qualified ISA, vector, privilege, and debugger contract,
  including explicit RVV and RMM qualification boundaries.
- Added `simrv --doctor` for terminal, Sixel, mouse, attach-transport, and package-runtime
  diagnostics.

### SoC and Linux usability

- Versioned exported SoC manifests with a 3.0 compatibility contract and generator identity.
- Documented the Alpine/JWM graphical Linux path, VirtIO framebuffer/input behavior, and the
  attachable TUI/GDB acceptance workflow.
- Kept Sixel presentation optional.

## [v3.0.0-rc.1] — 2026-09-30

This release candidate completes the local attachable TUI path for the 3.0 architecture-debugging
workflow.

### Attach and inspect

- Hardened `--listen-tui`/`--attach` Unix-socket sessions with protocol validation, bounded queues,
  stale-endpoint recovery, local-only permissions, reconnect lifecycle notifications, and clean
  detach behavior.
- Added plain-output attach behavior for pipes and scripts; interactive attachments retain the full
  split-screen TUI.
- Made the inspector log pane scrollable with visible position hints and disabled stale value
  hitboxes while execution is running.

### Distribution

- Added a supported Linux distribution matrix for native packages and a fully static musl portable
  archive build.

## [v3.0.0-beta.3] — 2026-09-29

This beta packages the RV64-capable `simrv` runtime as the single public simulator build and
improves installation and versioned documentation for lab and artifact users.

### Distribution & Documentation

- Consolidated CPack TGZ, RPM, and DEB outputs around the public `simrv` command.
- Published stable and development documentation trees together on GitHub Pages, with installation
  guidance for portable archives and native packages.

## [v3.0.0-beta.2] — 2026-09-28

This beta consolidates the architecture-debugging, reproducibility, platform-timing, and native
packaging work intended for evaluation of SimRV 3.0.

### Distribution & Reproducibility

- Added component RPM and DEB packages for RV32 and RV64 release builds: a small simulator runtime,
  optional architecture tools, and separate benchmark tooling.
- Published RPM and DEB packages with repository metadata and dependency manifests.

### Platform & User Interface

- Replaced the legacy CLI `--misa` spelling with canonical `--isa` profiles.
- Centralized CPU clock and architectural timebase constants across execution, generated device
  trees, real-time pacing, and TUI statistics.
- Updated Linux image tooling and user documentation for reproducible scratch-based builds and
  current RISC-V toolchains.

## [v3.0.0-beta.1] — 2026-09-24

- Improve fast-mode scalar and vector memory performance.
- Improve TUI rendering and two-dimensional scrolling during execution.
- Show vector control and status registers in the register inspector.

## [v3.0.0-alpha.4] — 2026-09-19

- Generate device trees for multi-hart configurations and improve Linux secondary-hart startup.
- Improve pipeline dependency tracking and branch-predictor performance.
- Install documentation, public headers, sample missions, and the man page.
- Improve TUI inspector scrolling and keybindings.
- Require a C++23 host compiler.

## [v3.0.0-alpha.3] — 2026-09-19

This alpha release introduces the modular RTL parity framework, exact cycle parity validation against physical RTL designs, human-editable CPU model profiles, and automated pipeline tuning utilities.

### RTL Parity & Validation Framework

- Implemented a reusable, modular RTL parity framework under `scripts/rtl_parity/` with dynamic target registry support.
- Achieved exact cycle-level execution parity against CFU-Proving-Ground RVProc.
- Added automated RTL parity evaluation harness (`scripts/evaluate_rtl_parity.py`) with customizable trace format parsing and cycle-by-cycle comparison.
- Added comprehensive documentation for RTL parity methodology, trace extraction, and target registration in `docs/RTL_PARITY.md`.

### CPU Model Configuration & Calibration

- Introduced human-editable JSON configuration profiles under `models/` validated against `schemas/cpu-model.schema.json`.
- Implemented `scripts/cpu_model_wizard.py` for interactive CLI CPU model creation and validation.
- Added `scripts/tune_cpu_model.py` for automated parameter search and calibration of pipeline stage latencies and penalties.
- Enabled export and inspection of active CPU model profiles directly from the TUI workbench.
- Supported 32-bit CPU model configurations on RV64 platforms with dynamic MISA synchronization.

### Execution Engine & Concurrency Hardening

- Fix a race in multi-hart TUI telemetry and snapshots.

## [v3.0.0-alpha.2] — 2026-09-01

- Strengthen C++ interfaces for translation, debugging, symbols, device registers, and interrupt identifiers.

## [v3.0.0-alpha.1] — 2026-08-31

This alpha rebaselines the former 2.1 development line as 3.0 because the execution architecture,
host APIs, CLI compatibility surface, and pipeline choices are breaking changes. The historical
2.1 alpha entries below are retained for provenance; that prerelease line is superseded by 3.0.

### Execution architecture

- Replaced post-retirement timing penalties with one deterministic per-cycle transition kernel for
  three-stage and five-stage in-order pipelines. Fast CLI and observable TUI policies share the
  same transitions and differ only in bounded diagnostic history.
- Kept `--ia` and `--ca` as the public execution choices. CLI selects the fast policy and TUI
  selects the observable policy for the chosen engine.
- Added timed instruction/data cache traffic, resumable Sv32/Sv39 page walks, atomic accessed/dirty
  PTE updates, deterministic hart-order arbitration, and cycle-boundary coherence effects.
- Removed the coroutine pipeline, dual-issue model, aggregate cache/TLB penalty fields, and the TUI
  high-performance toggle. `--pipeline` now accepts only `3stage` or `5stage`; there are no
  compatibility aliases for removed pipeline presets or tuning flags.

### Diagnostics

- Added `--log-file FILE` to mirror timestamped configuration, diagnostics, typed termination
  reason, performance counters, cache statistics, and bus statistics without requiring the TUI.
- Added machine-readable repeated benchmark reports and optional Linux `perf stat` host counters.
  Host counters supplement wall-clock throughput and must only be compared under a controlled host
  configuration.
- Limited full ELF symbol loading to observable TUI execution; CLI loads only runtime-essential
  symbols needed for guest control.

### Correctness

- Added register-bank-aware RAW interlocks for FP loads, FP arithmetic, integer/FP conversions,
  FP stores, and fused operations including `rs3`, while preserving integer forwarding.
- Made cache refills count exactly one miss without a synthetic hit and made the instruction
  explainer inspect a stable snapshot without changing cache, PC, pipeline, TLB, or counters.
- Treat performance studies as non-blocking evidence. Numerical results in the historical 2.1
  entries are local measurements, not 3.0 release guarantees, unless reproduced with recorded
  host, compiler, workload, revision, and configuration provenance.

## [v2.1.0-alpha.2] — 2026-08-31

- Improve floating-point and instruction-execution performance.
- Add multi-level cache simulation and configurable multi-hart scheduling.
- Show cache and SMP statistics in the TUI.

## [v2.1.0-alpha.1] — 2026-08-20

Alpha prerelease introducing full **Multi-Hart Symmetric Multiprocessing (SMP)** support, **TileLink-C 5-Channel Directory Cache Coherence (MESI)**, and fast inline directory lookups.

### Key Capabilities & Enhancements

- **Multi-Hart SMP Architecture**: Full OpenSBI SBI 3.0 HSM (Hart State Management) and IPI (Inter-Processor Interrupt) dispatch across dual/multi-core RISC-V systems.
- **TileLink-C Directory Cache Coherence**: Complete 5-channel messaging implementation (Channels A, B, C, D, E) with `AcquireBlock`, `AcquirePerm`, `ProbeBlock`, `ProbeAckData`, and `GrantData` transactions.
- **MESI Coherence Protocol**: Standard 4-state line management (`[M]` Modified, `[E]` Exclusive Clean, `[S]` Shared Clean, `[I]` Invalid) with sole-sharer Exclusive Clean grants to eliminate upgrade bus traffic on local stores.
- **TUI Visual Inspection**: Real-time MESI cache line state tags (`[M]`, `[E]`, `[S]`, `[I]`) in the Cache Inspector and TileLink-C channel metric counters in the Bus/IO panel.
- **Dynamic Device Tree Multi-Hart Generation**: Automatic phandle-isolated CPU node and interrupt controller generation supporting multi-core Linux boot.

## [v2.0.2] — 2026-08-28

Maintenance release ensuring side-effect-free instruction explanation in the TUI left pane to prevent spurious ICache hits during tool tab navigation.

### Bug Fixes & TUI Stability

- Prevent instruction explanation from changing the simulated cache, PC, pipeline, or TLB state.

## [v2.0.1] — 2026-08-28

Maintenance release addressing cache hit/miss accounting accuracy and TUI cache visual inspector state synchronization.

### Bug Fixes & Microarchitecture

- **Cache Accounting**: Fixed an issue where refill reads immediately following miss insertions generated spurious hit events and corrupted hit rate statistics.
- **TUI Cache Inspector**: Corrected hit vs. eviction highlight priority in the Left Pane Cache view to prevent stale replacement markers from masking current hit indications.
- **Base Cache State**: Ensured `BaseCache::insert` marks the current access as a compulsory/conflict miss state rather than inheriting stale hit indicators.

## [v2.0.0] — 2026-08-19

General Availability release of SimRV 2.0: A dual-width explainable RISC-V full-system simulator written in modern ISO C++23, providing high-throughput functional simulation, in-terminal visual inspection, and multi-OS/RTOS execution.

### Architectural Highlights & Major Capabilities

- **Dual-Width Parametric Engine**: Compile-time parameterization (`SIMRV_XLEN`) for RV32GCBV and RV64GCBV with zero runtime virtualization overhead.
- **High-Throughput Execution**: Optimized fast-path functional engine delivering 195+ MIPS on CoreMark with an overall 1.66x geometric mean speedup over Spike across 20-run statistical benchmark evaluation.
- **Microarchitectural Explainability**: 5-stage structural pipeline modeling with dynamic inter-stage RAW/WAR/WAW hazard attribution, forwarding analysis, and natural-language causal event synthesis.
- **In-Terminal Visual Inspection**: Split-screen TUI with an ANSI/VT100 virtual terminal and Sixel graphics, streaming guest graphical framebuffers over headless SSH text sessions with zero host GUI dependencies.
- **Full-Stack OS & RTOS Platform**: Direct execution of upstream RISC-V Linux kernels (v6.x/v7.x), μT-Kernel 3.0, and embedded RTOS payloads over standard MMIO peripherals (VirtIO Block, NS16550 UART, CLINT, PLIC, RTC, and TileLink crossbar).
- Add real-time differential lockstep verification against Spike.

## [v2.0.0-rc.10] — 2026-08-19

Release candidate 10 improves portable releases and removes experimental host SDL bridges while retaining simulated MMIO devices.

### Release engineering and reproducibility

- Added versioned release, evidence, and experiment schemas with strict required-suite coverage.
- Added portable dependency inputs, machine-readable evidence, deterministic aggregation/plotting,
  and reproducibility archive tooling.
- Added citation metadata, a support matrix, research-companion documentation, and academic support
  and security boundaries.
- Hardened Linux PTY shutdown validation against the expected terminal-close race.
- Removed experimental SDL3 host audio/display bridges and third-party soundfont headers (`tsf.h`, `tml.h`) while preserving simulated MMIO device models (`Audio`, `Framebuffer`, `InputDevice`).

## [v2.0.0-rc.9] — 2026-08-14

Release candidate 9 focuses on architectural compliance, trap and interrupt correctness,
OS lifecycle control, MMIO safety, and TUI/UART stability ahead of v2.0.0.

### TUI framework hardening

- Corrected Unicode display-cell accounting for wide and combining characters, centralized frame
  and modal resize geometry, and kept constrained modal borders closed with a clipping notice.
- Generated footer labels and online action help from the canonical keybinding registry, with
  exact-width two-column help rows and resize-stable mouse hit-testing.
- Extracted full-frame composition into a pure tested renderer and removed the stale `k` alias for
  setting breakpoints; `[:]` sets a breakpoint and `[k]` toggles one at the current PC.
- Kept `Ctrl-R` reboot and `Ctrl-Q` quit globally available after shutdown and over modals; quit
  now uses the machine exit request without transiently resuming stopped execution.
- Made the interactive Student Guide opt-in with `[g]`; it remains hidden while running and in
  terminals too short to show it without displacing architectural state.
- Split byte-routing policy from terminal I/O so focused guest input, modal input, and paused
  navigation have deterministic behavior.
- Invalid TUI keybinding actions now report an error instead of silently resolving to Step.

### Machine, interrupt, and memory correctness

- Reset now clears PLIC, CLINT, pipeline, timer-target, and interrupt-controller state instead of
  carrying device state across a reboot.
- CLINT timer writes generate machine timer interrupts; directly emulated SBI timers generate
  supervisor timer interrupts without asserting both causes simultaneously.
- PLIC claims now honor context thresholds.
- MMIO registration rejects empty, wrapping, overlapping, and containing ranges; transactions that
  cross a device boundary or use unsupported opcodes return bus errors.
- Unaligned guest RAM accesses no longer rely on undefined host pointer casts, and framebuffer
  accesses are checked across their complete width.
- Bare-metal fast batches honor instruction limits exactly and stop promptly after a halt request.
- Linux guests use standard OpenSBI reset services and operating-system lifecycle commands for
  clean poweroff and reboot; no SimRV-specific `/dev/mem` helper is installed in the root filesystem.

## [v2.0.0-rc.8] — 2026-08-08

Release candidate 8 improves build configuration, floating-point behavior, and Linux image tooling.

### Build System & Developer Presets

- **Preset Modularization**:
  - Reverted `CMakePresets.json` to general, portable presets without hardcoded compiler binaries.
  - Added local-only `CMakeUserPresets.json` (gitignored) for developer-specific Clang/GCC configuration (`CMAKE_C_COMPILER` and `CMAKE_CXX_COMPILER`).
- **Floating-Point Rounding & Exception Semantics**:
  - Added `-frounding-math` compiler flag check to preserve floating-point rounding mode semantics (`std::fesetround`) and exception raising under Clang `-O3` / ThinLTO optimization passes.

### Linux image tooling

- Updated Linux image build tooling for newer RISC-V toolchains.
- Added `--libc` and `--cross-compile` options with toolchain auto-detection.

## [v2.0.0-rc.6] — 2026-08-05

Release candidate 6 for v2.0.0. Focuses on atomic state synchronization, $O(1)$ TLB generation epoch flushes, selective hardware/soft TLB invalidation, deterministic CLINT timer integration, devicetree syscon-poweroff standard bindings, and post-shutdown execution retention.

### Performance & Cache / TLB Optimizations

- **$O(1)$ Soft TLB Generation Epoch Flushing**:
  - Replaced $O(N)$ 4096-entry memory loops during `soft_tlb_flush()` with a single-instruction `++soft_tlb_epoch` generation increment.
- **Selective Hardware & Soft TLB Invalidation**:
  - Implemented page-level selective invalidation in `Tlb::flush_selective` and `soft_tlb_flush_selective`, ensuring `SFENCE.VMA vaddr` invalidates only target page entries rather than wiping the entire 2048-entry TLB.
### Execution stability

- Fix races affecting execution state and cross-thread simulation data.

### Devices & Devicetree Standard Compliance

- **Deterministic CLINT MMIO Time Advancement**:
  - Derived simulated clock time strictly from `clint_mmio.mtime`, guaranteeing deterministic cycle progress and freezing time advancement during simulation pause.
- **Standard Devicetree Syscon Poweroff & Reboot Bindings**:
  - Added `regmap = <&test>;` links to `poweroff` and `reboot` nodes in `virt-rv64.dts` and `virt-rv32.dts`.
  - Recompiled `linux-images/rv64/devicetree.dtb` and `linux-images/rv32/devicetree.dtb` for native OpenSBI `sifive_test` / `syscon-poweroff` reset driver parsing.

### TUI & System Lifecycle UX

- **Post-Shutdown Execution Safety & Window Retention**:
  - Halting or shutting down the guest system (`poweroff` / `halt`) pauses execution and renders `[SHUTDOWN]` badge while keeping the TUI window open for full inspection of registers, memory, stats, and logs.
  - Prohibits stepping or unpausing from a shut-down state, presenting a clear guidance modal (`"SYSTEM SHUTDOWN - Please reboot [Ctrl-R], load [o], or quit [q]"`).
- **Simulator Reload on Guest Reboot**:
  - Rebooting reloads the simulator with its settings preserved.

---

## [v2.0.0-rc.3] — 2026-07-31

Release candidate 3 for v2.0.0. Focuses on TUI keybinding centralization, Notice Modals UX enhancement, automatic reboot on post-shutdown resume, and licensing compliance.

### TUI & Visualizers

- **Centralized TUI Keybindings Registry (`TuiKeybindings`)**:
  - Re-assigned intuitive, semantic hotkeys: `[n]` for Next step, `[b]` for Backstep, `[m]` for Manage Break/Watchpoints, `[i]` for Inspect Memory, `[w]` for Set Watchpoint, and `[:]`/`[k]` for PC Breakpoint.
  - Isolated comma (`[,]`) strictly to opening the Simulator Settings modal.
- **Notice Modals & Modal Collision Safety**:
  - Moved status notices, warnings, and settings confirmations to centered Notice Modals.
  - Formatted multi-line text across Breakpoint and Watchpoint creation modals to prevent text clipping.
  - Re-mapped Manage Breakpoints modal to `[a]`, leaving `[b]` dedicated strictly to reverse step execution (`perform_backstep`).
- **Post-Shutdown Automatic System Reload**:
  - Resuming or single-stepping after guest shutdown reloads the guest instead of hanging.
  - Allow execution to resume after stepping backward out of shutdown.

### License & Documentation

- **MIT License & Third-Party Notices**:
  - Added repository `LICENSE` file under the MIT License (Copyright (c) 2024-2026 ArchLab @ ScienceTokyo).
  - Included third-party software notices for TinySoundFont (`tsf.h`, MIT License) and TinyMidiLoader (`tml.h`, zlib License).
  - Updated `README.md` with a dedicated License section documenting core and third-party licenses.

---

## [v2.0.0-rc.2] — 2026-07-31

Release candidate 2 for v2.0.0. Focuses on TUI UX refinements, pipeline execution timeline correctness, hardware Sixel capability detection, and compiler prerequisite updates.

### TUI & Visualizers

- **Pipeline Execution Timeline Overhaul**:
  - Fixed a stage merging bug where instructions in a loop (sharing the same static PC) merged across iterations, producing repeating stage artifacts like `WB ID EX MEM WB ID EX MEM WB`.
  - Dynamic instruction instances now render as distinct rows in chronological order, producing clean textbook pipeline execution diagrams (`IF → ID → EX → MEM → WB`).
- **Arrows-Only Cache Inspector Navigation**:
  - Simplified Cache Inspector navigation: Up/Down arrow keys (`[↑/↓]`) cycle Cache Ways (`0-3`), and Left/Right arrow keys (`[←/→]`) cycle Cache Sets (`0-15`).
  - Removed redundant keybindings (`w`/`W`, `j`/`k`, number keys `0-3`) from the Cache page, leaving `[w]` dedicated strictly to the Set Watchpoint dialog.
  - Arrow keys automatically pass through to the guest virtual terminal / UART when the simulator is running.
- **High-Legibility Bold Key Badges & Styling**:
  - Key shortcut brackets `[key]` across status bars, help modals, and inspector hints are now formatted in distinct ANSI bold (`\033[1m`) paired with vibrant theme accent colors (`kThemeSky` cyan).
- **Automatic Sixel Terminal Query & ANSI Fallback**:
  - Added Primary Device Attributes (DA1 - `\033[c`) query and environment checks (`TERM`, `TERM_PROGRAM`) to detect Sixel graphics support.
  - Automatically falls back to clean standard ANSI text and diff cell rendering on unsupported terminals without producing escape artifacts.
- **Cache Statistics Persistence**:
  - Preserved cumulative cache hit, miss, and replacement statistics across `FENCE.I` cache line flushes (`BaseCache::flush()`).
  - Performance counters now accumulate accurately throughout guest execution and only reset on explicit machine reset/reboot.

### Build & Documentation

- **Compiler Prerequisites**: Updated minimum compiler requirements in `README.md` to Clang 20+ and GCC 14+ for complete C++23 standard library compatibility.
- **Release Assets Note**: Added guidance in `README.md` noting that GitHub release packed binaries contain standalone executables without supplementary test scripts or images.

---

## [v2.0.0-rc.1] — 2026-07-30

Release candidate for v2.0.0. All major features are complete; this cycle focuses
on inspector polish, correctness fixes, and CLI normalization.

### TUI Inspectors

- **Cache inspector**: per-way hit/miss markers (`◄ HIT` / `◄ MISS ▸ REPLACED`)
  now correctly annotate only the exact hit way using `last_hit_way` tracking;
  `[Cache:IC]` / `[Cache:DC]` tab clicks now correctly toggle IC ↔ DC
- **MISA + VLEN modal**: added VLEN setting (32–1024 bits, power of 2, default 256)
  to the MISA configuration modal; displayed on row 8; applied to `s_vlen` at reboot
- **MMIO/Bus inspector**: live VirtIO status flags, IRQ state, Virtqueue 0 ring
  physical addresses (Desc / Avail / Used), UART NS16550A settings
- **Hazard inspector**: aligned stage labels (`IF`, `ID`, `EX`, `WB`) for
  uniform column layout
- **TLB, BP, Bus pages**: clamped to 36–46 visible characters per row; removed
  overflow that was clipping text on narrow terminals

### CLI

- `--vlen <N>` / `--vector-len <N>`: VLEN can now be set from the command line;
  the non-standard `-VLEN` alias has been replaced with `--vector-len`
- Debug mode (`-d`) no longer implicitly enables branch prediction trace output;
  use `--trace-bpred` explicitly

### Bug Fixes

- Stack inspector clicks no longer pollute the Explainer target PC

---

## [v2.0.0-beta.36] — 2026-07-30

### TUI

- Cache section headers and `[Cache:IC]` / `[Cache:DC]` tab entries toggle between
  ICache and DCache inspector views
- Regs tab click cycles GPR → FPR → VEC → GPR

---

## [v2.0.0-beta.34] — 2026-07-29

### TUI

- Machine settings (cycle-accurate mode, debug mode, MISA profile, theme) persist
  across simulator reloads and binary hot-swaps

---

## [v2.0.0-beta.33] — 2026-07-29

### TUI — Cache Inspector

- Individual Way cursor navigation inside cache sets
- Full 32-byte hex + ASCII cache line data inspection for the selected way

---

## [v2.0.0-beta.32] — 2026-07-28

### TUI — Cache Inspector

- Interactive cache Set inspector with set selection (`j`/`k`), way selection
  (`0`–`3`, `w`), and a live set occupancy map
- Replacement tracking: last-evicted tag, last-replaced set/way displayed
- Collision-free keybindings for cache navigation

---

## [v2.0.0-beta.31] — 2026-07-27

### Performance & TUI

- Optimized rendering throughput in high-speed simulation
- Cache inspector tab hidden in high-performance (IA) mode
- Debug keybindings hidden from status bar footer in normal mode

---

## [v2.0.0-beta.30] — 2026-07-26

### TUI

- **MISA CSR modal** (`Alt-M`): configure ISA extensions (A/B/C/D/F/M/V/S/U) and
  XLEN mode interactively with draft preview and quick presets (Base / IMAC / GC)
- Settings modal options are mode-aware (CA vs IA)

---

## [v2.0.0-beta.27] — 2026-07-25

### ISA — RVV

- Fixed several RVV vector memory and permute bugs

### TUI

- Interactive binary loading modal: browse and reload `.bin` images at runtime
- Disambiguated conflicting key bindings

---

## [v2.0.0-beta.26] — 2026-07-24

### TUI — Pipeline Inspector

- Reworked pipeline page layout for improved student readability
- Cleaner stage-slot display with stall/bubble indicators

---

## [v2.0.0-beta.25] — 2026-07-23

### TUI — Education Tools

- Overhauled pipeline visualizer with colour-coded in-flight instruction slots

---

## [v2.0.0-beta.24] — 2026-07-22

### TUI

- Simulation speed configurable by target frequency (Hz) via `[f]` key

---

## [v2.0.0-beta.22] — 2026-07-21

### TUI

- Grouped register tabs (GPR / FPR / VEC) under a single `Regs` tab entry
- `[l]` / `Alt-L` cycles through tool inspector tabs
- Cache page column alignment fixed across all themes

---

## [v2.0.0-beta.19] — 2026-07-20

### TUI — Log & Trace

- Execution log and instruction trace views integrated into the LeftPane tab system
- Support pluggable inspector panels

---

## [v2.0.0-beta.17] — 2026-07-18

### TUI — Educational Visualizers

- Guest stack inspector with symbol-resolved frame layout
- Cache heatmap with set occupancy heat levels
- Data forwarding path diagram with active forwarding highlight

---

## [v2.0.0-beta.15] — 2026-07-17

### TUI — Instruction Explainer

- Complete FP (F/D) explanations: rounding modes, NaN semantics, exception flags
- Complete RVV (V) explanations: LMUL, SEW, VLEN, element group layout
- Fixed vector register multi-word display formatting for VLEN > 64

---

## [v2.0.0-beta.10] — 2026-07-10

### Cycle-Accurate Core

- Pipeline data hazard analysis (RAW / WAW / WAR) in the instruction explainer
- Control hazard detection with branch misprediction penalty annotation

---

## [v2.0.0-beta.7] — 2026-07-07

### Architecture

- High-performance (IA) vs cycle-accurate (CA) simulation modes selectable at runtime

---

## [v2.0.0-beta.1] — 2026-07-01

### Foundation

- RV32 and RV64 execution, registers, and CSR handling
- Interactive TUI split-screen monitor with mouse and keyboard support
- OpenSBI boot support for supervisor-mode Linux images
- VirtIO console and disk block device models
- MMU with TLB and page table walker (Sv39 / Sv32)

---

## [v2.0.0-alpha.4] — 2026-06-15

- Performance benchmarks and initial release asset packaging

## [v2.0.0-alpha.3] — 2026-06-14

- Initial public alpha: CMake presets and a base RISC-V pipeline

[v3.0.0-rc.11]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.11
[v3.0.0-rc.10]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.10
[v3.0.0-rc.9]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.9
[v3.0.0-rc.8]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.8
[v3.0.0-rc.7]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.7
[v3.0.0-rc.6]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.6
[v3.0.0-rc.5]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.5
[v3.0.0-rc.4]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.4
[v3.0.0-rc.3]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.3
[v3.0.0-rc.2]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.2
[v3.0.0-rc.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-rc.1
[v3.0.0-alpha.2]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-alpha.2
[v3.0.0-alpha.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v3.0.0-alpha.1
[v2.1.0-alpha.2]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.1.0-alpha.2
[v2.1.0-alpha.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.1.0-alpha.1
[v2.0.2]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.2
[v2.0.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.1
[v2.0.0]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0
[v2.0.0-rc.10]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.10
[v2.0.0-rc.9]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.9
[v2.0.0-rc.8]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.8
[v2.0.0-rc.6]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.6
[v2.0.0-rc.3]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.3
[v2.0.0-rc.2]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.2
[v2.0.0-rc.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-rc.1
[v2.0.0-beta.36]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.36
[v2.0.0-beta.34]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.34
[v2.0.0-beta.33]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.33
[v2.0.0-beta.32]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.32
[v2.0.0-beta.31]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.31
[v2.0.0-beta.30]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.30
[v2.0.0-beta.27]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.27
[v2.0.0-beta.26]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.26
[v2.0.0-beta.25]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.25
[v2.0.0-beta.24]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.24
[v2.0.0-beta.22]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.22
[v2.0.0-beta.19]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.19
[v2.0.0-beta.17]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.17
[v2.0.0-beta.15]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.15
[v2.0.0-beta.10]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.10
[v2.0.0-beta.7]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.7
[v2.0.0-beta.1]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-beta.1
[v2.0.0-alpha.4]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-alpha.4
[v2.0.0-alpha.3]: https://github.com/archlab-sciencetokyo/SimRV/releases/tag/v2.0.0-alpha.3

<section class="simrv-hero" markdown>

<p class="simrv-eyebrow">RISC-V simulation, from instruction to system</p>

# SimRV

<p class="simrv-hero-copy">Explore RV32 and RV64 systems with fast architectural simulation, cycle-accurate pipelines, custom SoCs, and full-system Linux.</p>

<div class="simrv-hero-actions">
  <a class="md-button md-button--primary" href="user/install/">Get started</a>
  <a class="md-button" href="architecture/overview/">Explore the architecture</a>
</div>

</section>

<div class="simrv-badges" aria-label="Project status">
  <a href="https://github.com/archlab-sciencetokyo/SimRV/actions/workflows/build-and-test.yml"><img src="https://github.com/archlab-sciencetokyo/SimRV/actions/workflows/build-and-test.yml/badge.svg?branch=dev" alt="Build and Test"/></a>
  <a href="https://github.com/archlab-sciencetokyo/SimRV/actions/workflows/docs.yml"><img src="https://github.com/archlab-sciencetokyo/SimRV/actions/workflows/docs.yml/badge.svg?branch=dev" alt="Docs CI"/></a>
  <a href="https://github.com/archlab-sciencetokyo/SimRV/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-MIT-green.svg" alt="License"/></a>
  <a href="architecture/compliance/"><img src="https://img.shields.io/badge/profile-RVA23%20Target-blue.svg" alt="Profile RVA23 Target"/></a>
  <img src="https://img.shields.io/badge/ACT%20Suite-Passing-success.svg" alt="ACT Suite"/>
</div>

---

## Key Highlights

=== "Full-System Linux SMP"
    SimRV boots unmodified RISC-V Linux kernels and OpenSBI using a supplied Flattened Device Tree (FDT), patched for the configured RAM size and hart count. It features VirtIO block storage, 16550A UART, CLINT/ACLINT timers, PLIC/AIA interrupt controllers, and an Alpine/JWM graphical path with an idempotent Games menu.

=== "Cycle-Accurate Modeling"
    Features inlined per-cycle transition kernels for **3-stage** and **5-stage** pipelines with an authoritative hardware register scoreboard (tracking INT, FP, and Vector dependencies), configurable branch predictors (Bimodal, GShare, Tournament), and multi-level L1/L2/L3 MESI directory cache coherence.

=== "Hardware RTL Parity"
    Supports optional parity target plugins through a versioned C ABI, with editable platform models and trace comparison.

=== "Interactive TUI & Education"
    Interactive split-screen terminal monitor displaying live register files, pipeline stages, cache tags, hazard graphs, disassembly explainers, and an interactive Linux PTY console. Includes student guidance and instruction-level explanation.

---

## Quickstart

Download the portable archive or native package bundle from
[GitHub Releases](https://github.com/archlab-sciencetokyo/SimRV/releases), then follow the
[installation guide](user/install.md). Build from source when developing SimRV itself.

### Host platforms

Release artifacts support Linux (`x86_64`, `aarch64`) and macOS (`arm64`). Linux has RPM and
DEB bundles and static musl archives; macOS archives include the simulator and companion tools.
Windows users can run the Linux build in WSL2. See the [installation guide](user/install.md) for
package contents, dependencies, and per-user installation.

### Run your first workload

Follow [First run](user/install.md#first-run) to install a RISC-V cross toolchain and build the
included hello example. Then launch it with the TUI or run it headlessly:

```bash
simrv --baremetal -m /tmp/simrv-hello-rv64/hello.elf
simrv --cli --baremetal -m /tmp/simrv-hello-rv64/hello.elf
```

For a Linux guest, follow the [Linux image guide](user/linux.md) to obtain or build a matching
firmware image, root filesystem, and device tree.

---

## Documentation Navigation

<div class="grid cards" markdown>

- :material-download:{ .lg .middle } **[Install SimRV](user/install.md)**

    ---

    Pick a package, install SimRV, and run your first program.

- :material-linux:{ .lg .middle } **[Boot a Linux guest](user/linux.md)**

    ---

    Buildroot and Alpine images, firmware handoff, root filesystems, and SMP boot.

- :material-memory:{ .lg .middle } **[Extend a CPU or SoC](hardware/extending-platforms.md)**

    ---

    Configure CPU presets, scaffold device/CFU/parity extensions, or map custom hardware ranges.

- :material-chart-timeline-variant:{ .lg .middle } **[Validate a model](hardware/rtl_parity.md)**

    ---

    Compare architectural or cycle behavior, then tune latency and predictor settings.

</div>

---

## Citation

If you use SimRV in academic work, use GitHub’s **Cite this repository** option to generate a
citation from [`CITATION.cff`](https://github.com/archlab-sciencetokyo/SimRV/blob/main/CITATION.cff).
Cite the exact release tag used for your work so readers can identify the version.

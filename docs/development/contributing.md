# Developer & Contributing Guide

This guide outlines the architecture, coding standards, branch lifecycle, and testing procedures for developers and contributors working on **SimRV**.

---

## 1. Project Organization & Subsystems

SimRV follows a strict separation between public header declarations (`include/simrv/`) and implementation source units (`src/`):

```text
include/simrv/ | src/
├── core/         # Machine, CPU, ArchState, CSR registers, MMU, traps, state control
├── execute/      # ALU, Multiplier/Divider, FPU, Vector execution units
├── pipeline/     # In-order 6-stage pipeline (Fetch, Decode, Execute, Memory, Commit), Decoder
├── memory/       # Physical memory, MMU page table walker, MMIO router, TileLink bus
├── cache/        # L1 instruction & data cache hierarchy (ICache, DCache)
├── device/       # CLINT, PLIC, 16550A UART, VirtIO block, Console, Framebuffer, Power
├── tui/          # TUI framework, panels, modals, frame renderer, themes
├── debug/        # GDB RSP server, Spike lockstep co-simulation, SymbolTable, Breakpoints
└── util/         # CLI argument parser, instruction hazard explainer
```

---

## 2. Build Environment & CMake Presets

SimRV requires a modern C++23 compiler (**Clang 20+** or **GCC 14+**), **CMake 3.20+**, and **Ninja**.

### Preset Workflows

Always configure and build using CMake presets:

```bash
# RV64 targets
cmake --preset rv64-release
cmake --build --preset rv64-release -j$(nproc)

# RV32 targets
cmake --preset rv32-release
cmake --build --preset rv32-release -j$(nproc)

# Debug targets with AddressSanitizer (ASan) & UB-Sanitizer
cmake --preset rv64-debug
cmake --build --preset rv64-debug -j$(nproc)
```

### Formatting Verification

Code formatting strictly follows Google C++ style with a 100-column margin. Run dry-run checks before committing:

```bash
clang-format --dry-run --Werror $(find include src tests -name "*.cpp" -o -name "*.hpp")
```

---

## 3. C++23 Architectural & Coding Idioms

1. **Compile-Time Fixed XLEN**:
   - Architecture bitwidth is compile-time fixed via `SIMRV_XLEN` (32 or 64). There is no runtime XLEN switching.
2. **Domain-Specific Type Aliases**:
   - Avoid generic primitive types (`uint64_t`, `uint32_t`, `int`) when domain aliases exist:
     - `Word`, `Address`, `PhysAddr`, `VirtAddr`, `RegId`, `CSRValue`, `TrapCause`.
   - Proactively declare strongly typed aliases for new architectural concepts.
3. **Logging & Tracing Standards**:
   - Use `simrv::log::info`, `simrv::log::warn`, and `simrv::log::error` from `simrv/core/Logger.hpp` for console and TUI messages.
   - **Never** write raw `std::cout`, `std::cerr`, or `printf` calls inside core simulation logic.
   - Use `simrv::core::Tracer` for architectural simulation artifacts in `trace/` (`trace.txt`, `traplog.txt`, `bpred.txt`, `instmix.txt`).
4. **Privileged CSR & Memory Emulation**:
   - Privilege levels span Machine (M), Supervisor (S), and User (U) modes with Sv32 / Sv39 page table translation.
   - Unimplemented PMP CSRs are safely hardwired to zero per privileged specification to maintain compatibility with guest firmware (e.g. OpenSBI) probes.

---

## 4. Branching & Commit Guidelines

SimRV development follows strict branch hygiene defined in `.agents/rules/branching.md`:

### Feature & Topic Branches

- **Naming**: Use lowercase kebab-case naming:
  - `feature/<name>` for new features or subsystems (e.g. `feature/dynamic-vlen`)
  - `fix/<name>` for bug fixes and regression remediation
  - `perf/<name>` for targeted microarchitectural optimizations
  - `refactor/<name>` for structural refactoring without behavioral divergence
- **Base Branch**: Always base feature development on the latest `dev` branch.
- **Pull Requests**: Target PRs at `dev`. Rebase onto `dev` to keep linear commit history.

### Release Qualification Branches

- **Naming**: Strictly follow `release/<semver>` (e.g., `release/2.0.2`).
- **Release Metadata Bumps**: `SIMRV_VERSION` in `CMakeLists.txt` is the authoritative software version. After changing it, update the checked-in `CITATION.cff`, `.zenodo.json`, and `release/release-manifest.json`, including the release date and workflow artifact names. Review their `.in` templates as well; they are reference files, and the build does not regenerate metadata from them. Confirm attribution before changing citation authors. Update the historical entries in `CHANGELOG.md` and `TODO.md` on the release branch, then commit with message:
  `chore(release): bump version to <version> and update release metadata`
- **Delivery Vehicle**: Use the PR targeting `dev` as the delivery tracking vehicle. **Do not create Git tags or publish GitHub releases** until all CI matrix jobs are green and merged.

### Commit Message Format

Follow the conventional commit format: `<type>(<scope>): <summary>`

- **Types**: `feat`, `fix`, `perf`, `refactor`, `test`, `docs`, `chore`
- **Scopes**: `pipeline`, `core`, `memory`, `tui`, `device`, `smp`, `release`, `bpred`
- Keep summary lines under 72 characters, written in the imperative mood (e.g., `feat(pipeline): implement scoreboard`).

---

## 5. Adding Regression Tests

Any architectural, pipeline, or device behavioral changes **must be validated against both 64-bit and 32-bit targets**.

### Adding a Test Suite in `CMakeLists.txt`

Use the `simrv_add_runtime_test` helper macro rather than manually defining test targets:

```cmake
simrv_add_runtime_test(
  simrv-myfeature-tests
  tests/MyFeatureTests.cpp
  my-feature-test
  "gate;regress;pipeline"
)
```

### Running Validation Gates

Before submitting a pull request, run the dual-architecture validation gates:

```bash
# RV64 gate
ctest --test-dir build/rv64-release --output-on-failure -L gate

# RV32 gate
ctest --test-dir build/rv32-release --output-on-failure -L gate

# Release metadata conformance
cmake --build build/rv64-release --target simrv-release-check
build/rv64-release/simrv-release-check --binary build/rv64-release/simrv
```

Pull-request CI validates release builds across Linux and macOS host architectures. Linux package
jobs also check installation and removal. Publishing a GitHub release is reserved for version-tag
builds.

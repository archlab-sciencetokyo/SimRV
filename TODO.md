# SimRV 3.1.0 plan

Goal: keep the established RV32/RV64 correctness and packaging gates while improving cycle-accurate qualification and companion tooling. Native tuning is experimental; do not trade architectural correctness or portable release behavior for a CoreMark-only gain.

The beta work branch is `feature/3.1.0-beta.1`, based on `v3.0.0-rc.20-5` (`d0c6d78`).

## Phase 1: Beta.1 baseline

- [x] Move large native-test CPU fixtures off the process stack. Five CPU fixtures in MemoryProtectionTests now use heap storage.
- [x] Document reproducible provisioning of the pinned RISC-V ISA and vector corpora and link the ACT4 generation/provenance workflow. The RISC-V ISA ELFs and generated ACT ELFs stay outside tracked source.
- [x] Create the beta work branch from the current worktree at `v3.0.0-rc.20-5`.

## Phase 2: Performance and host coverage

- [x] Fix cache tagging types (`CacheLineTag` / `CacheTagKind` / `PhysAddr physical_line`), zero-allocation VIPT synonym handling with dirty-line preservation, and VIVT/VIPT `handle_probe` + `zero_line` consistency.
- [x] Fix CA commit-time interrupt flush (`trap_epoch_`), retired-slot preservation, H/VS fast-retire interrupt guard, and non-coherent CA `ICache` refill path.
- [x] Fix `CfuUnit::query_latency` mutation bug, `ExternalMmioDevice` `PutPartialData` masking, `SimpleFramebufferMmio` aperture bounds, AXI4 wide-beat/double-tracing/tracer wiring, and AIA hosted-RV32/level-IRQ handling.
- [ ] Qualify Zacas and Zabha across instruction and cycle modes. AMOCAS now serializes in the CA pipeline so its implicit `rd` compare input is resolved at writeback; a cycle-mode AMOCAS.W plus dependent-load regression passes on RV32 and RV64. Audit cross-hart compare-and-swap atomicity, wide-access fault precision, and interconnect retries before claiming full Zacas support.
- [ ] Run the complete RVA23 ACT4 suite in cycle-accurate mode and investigate failures. The available RV64 ISA corpus passed 612/612 tests across the three- and five-stage pipelines. Recent focused CA buckets pass for vector arithmetic (874/874), floating vector operations (173/173), Zv operations (99/99), and vector memory families Vls (1,240/1,240), Vss (288/288), Vso (128/128), and Vsm (16/16). A refreshed 60-second-limit run passed 3,132/3,202 (55 failures, 15 timeouts); 70 of the 70 failed/timed-out tests passed on detailed-mode comparison. The H_vucsr CSR-classification gap is fixed and all 7 H-privileged tests now pass in CA. Remaining reproducible failures cluster around Ssnpm pointer masking, two-stage translation/fault reporting, and interrupt delivery; S_Zicntr is the lone test that timed out at 60 seconds. A PMM low-tag sweep currently differs at a load result in cycle mode while detailed mode passes, so the pipeline-specific pointer-mask path still needs tracing.
- [ ] Validate whether CoreMark-trained PGO helps other workloads before recommending it. Same-source Clang 22 PGO + ThinLTO measured 259.29 MIPS vs. 237.84 native baseline (+9.0%); against native Spike, medians were 259.31 vs. 260.91 MIPS over 20 alternating runs, with three Spike outliers (CV 8.5%).

## Beta.1 qualification and release

- [ ] Pass the existing clean GCC/Clang and RV32/RV64 build matrix, release checks, smoke tests, and gate suites; include `hosted-rv32` and the complete RVA23 ACT4 suite.
- [ ] Validate the four CPack components and portable Linux, RPM, and DEB outputs in clean environments; inspect package contents and dependencies.
- [ ] Before cutting the beta, synchronize the version in CMakeLists.txt, release manifest, CITATION.cff, and CHANGELOG.md, then run the release checker and confirm CI is green.
- [ ] Create the `v3.1.0-beta.1` tag and publish only after the candidate is merged and all required CI qualification is green.

# SimRV 3.0.0 GA release

Branch: `release/3.0.0`
Target: `dev`

## Completed scope for v3.0.0

- [x] Fix core, ISA, CSR, pipeline, memory, FDT, explainer, trace, schema, and tooling audit findings ahead of GA.
- [x] Align CI workflows, man pages, user/architecture documentation, and `.agents` workflows with 3.0.0 CLI and 4-package layout.
- [x] Synchronize version `3.0.0` across `CMakeLists.txt`, `release/release-manifest.json`, `CITATION.cff`, and `CHANGELOG.md`.
- [x] Add regression tests covering audit fixes across `CoreSemanticsTests`, `RiscvProfileTests`, `TraceTests`, `FdtGeneratorTests`, and `ReleaseTests`.
- [ ] Run remote CI qualification matrix across PR to `dev` before creating git tags or GitHub release assets.

- [x] Replace fixed ISA/pipeline presets with dynamic `IsaSpec`, `discover_cpu_models()`, and `PipelineTopology` NTTP kernels.
- [x] Implement protocol-neutral `Bus` and `TemplatedBus<BusProtocolSpec>` for TileLink-C/UH/UL and AXI4/AXI4-Lite.
- [x] Specialize memory fast paths (`MemoryTopologySpec`), MMU/PTW walks (`SvModeSpec`), and FP/vector traits (`FloatTraits`, `dispatch_sew`).
- [x] Add `rvb23u64` / `rvb23s64` profile coverage and `profile_default_isa_string` mapping.
- [x] Verify RV64 & RV32 gate suites and CoreMark throughput vs. Spike (637.70 MIPS median, 1.067x Spike).

## Completed scope for v3.0.0-rc.19

- [x] Flatten ALU opcode dispatch in fast execution path into dense compiler jump table.
- [x] Unify partitioned execution switches into a single contiguous fast dispatch jump table.
- [x] Remove legacy `-fno-jump-tables` compile override on `CpuFastExecution.cpp`.
- [x] Measure and verify execution throughput improvements across CoreMark benchmarks (+26.7% throughput gain, 450+ MIPS).
- [x] Fix plugin package component placement (`COMPONENT Tools`) to prevent dynamic runtime shared library leaks into `simrv.deb`.
- [x] Add `gcc-toolset-15-libstdc++-devel` to UBI9 RPM release workflow for static C++ runtime linkage.
- [x] Validate RV64 and native RV32 integration gates (34/34 passed on each build).
- [x] Validate hosted RV32 ISA smoke coverage on the RV64 build (37/37 passed).
- [x] Allow vector memory instructions when VS is enabled and scalar FS is disabled.
- [x] Modernize CLI execution summary with adaptive durations, visual progress bar, peak/average MIPS throughput, and conditional RVC share display.
- [x] Unbuffer UART TX in CLI mode to ensure guest prompts display without delay.
- [x] Eliminate legacy Python harnesses and rewrite compliance/benchmarking in native C++.
- [x] Validate release metadata, schema consistency, and code formatting across codebase.
- [ ] Required CI qualification remains pending. The native package-consumer test passed for both
      builds. Local linting of Fedora-generated rc.19 packages found issues to triage: rpmlint 2.9.0
      reported 1 error and 17 warnings across four RPMs; lintian 2.122.0 reported 21 errors and 16
      warnings across four DEBs.

This candidate is being qualified locally. Do not tag or publish it as part of this handoff.
The distributed artifact remains the RV64-capable `simrv` binary; native RV32 is the strict-width
validation target. Packages include source examples and model configurations, not cross compilers,
generated guest binaries, Linux images, or external test suites.

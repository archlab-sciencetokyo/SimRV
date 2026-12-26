# RISC-V Compliance Scope

SimRV's primary 64-bit implementation target is the ratified RISC-V **RVA23 Profile** (`rva23s64` and `rva23u64`). The profile selector also recognizes all ratified RVI20, RVA20, RVA22, and RVB23 U/S profile names and supplies each profile's mandatory ISA string. Those profile descriptors do not imply implementation qualification: the conformance evidence below remains specific to RVA23S64. This is an implementation and verification target, not a claim of formal RISC-V International architectural certification. A release is considered verified only for behavior covered by the checked-in semantic tests, the Architectural Compatibility Test (ACT) test suite, the configured `riscv-tests` suites, vector tests, and Spike lockstep workloads run by the release gates.

**RVA23S64 is the implementation target.** Profile selection alone is not proof of conformance;
the implementation claims below are tied to instruction suites, semantic tests, ACT results, and
the profile requirements. The latest upstream ACT4 suite passed locally; full release-gate evidence is
recorded below and in release CI.

CPU and SoC presets that do not implement Zic64b are outside Zic64b-specific checks; their
configuration files remain unchanged. The RVA23 target uses 64-byte cache blocks
throughout the coherent cache path and reports 64-byte CMO blocks. Runtime support for each
preset's configured cache-line geometry remains a separate platform requirement.

## Architectural scope

| Area | Implemented scope | Verification evidence |
| --- | --- | --- |
| Standard profiles | RVI20U32/U64, RVA20U/S64, RVA22U/S64, RVA23U/S64, and RVB23U/S64 descriptors; RVA23S64 implementation target | Profile descriptor regressions; ACT4 and extension evidence applies to RVA23S64 only |
| Base ISA | RV32I and RV64I | RV32/RV64 ISA gates, ACT suite, and Spike lockstep |
| General-purpose extensions | M, A, F, D, C; see FP qualification note below | ISA gates, focused semantic tests, ACT suite, lockstep |
| Instruction-fetch fence | Zifencei `FENCE.I` orders prior explicit memory accesses before later instruction fetches on the same hart; remote harts require their own synchronization | RVA23 local instruction-state flush test; SMP instruction-fetch coherence tests |
| Bit manipulation | Zba, Zbb, Zbc, Zbs (`Zb*`) | Bitmanip ISA tests, ACT suite, and lockstep |
| Conditional operations | Zicond (`czero.eqz`, `czero.nez`) | Core semantic, RVA23 profile gates, and ACT suite |
| Compressed may-be-operations | Zcmop `C.MOP.n` encodings decode as architectural no-ops | RVA23 profile unit tests |
| May-be-operations | Zimop MOP.R and MOP.RR encodings write zero to `rd` | RVA23 profile unit tests |
| Additional compressed integer | Zcb's byte/halfword loads and stores, multiply, and bit-manipulation instructions | RVA23 compressed decode tests |
| Non-temporal locality hints | Zihintntl NTL.P1/PALL/S1/ALL and C.NTL variants decode as ignorable HINTs | RVA23 hint-encoding tests |
| Pause hint | Zihintpause `PAUSE` (`FENCE W,0`) decodes as a valid fence with no successor set | RVA23 pause-encoding test |
| Cache management | CMO (`cbo.clean`, `cbo.flush`, `cbo.inval`, `cbo.zero`, `prefetch.*`) | Core semantic, RVA23 profile gates, and ACT suite |
| Cache-block size | Zic64b: 64-byte naturally aligned blocks across L1/L2/L3, coherence, and CMO; FDT advertises Zic64b and all CMO block sizes | Cache geometry, CMO, and FDT regression tests |
| Misaligned main-memory accesses | Zicclsm loads and stores, including accesses spanning cache-block and page boundaries; FDT advertises Zicclsm | RVA23 main-memory alignment and FDT tests |
| Reservation-set size | Za64rs uses naturally aligned 64-byte reservation sets; FDT advertises Za64rs | RVA23 reservation-set and FDT tests |
| LR/SC eventual progress | With competing constrained attempts and no unconditional writer, one SC succeeds and invalidates the other reservation; FDT advertises Ziccrse | RVA23 multi-hart LR/SC progress test and existing atomic-coherence tests |
| Atomic instruction fetch | Ziccif aligned instruction fetches up to 32 bits are synchronized against instruction-mode SMP writes; cycle-mode fetch uses coherent I-cache line fills; FDT advertises Ziccif | RVA23 concurrent fetch/store test and cycle-mode cache-coherence tests |
| Main-memory AMOs | Ziccamoa: all Zaamo arithmetic and logical AMOs on main memory; FDT advertises Ziccamoa | RVA23 AMO integration tests across word and doubleword widths |
| Minimal half precision | Zfhmin transfers, moves, and binary16 conversions; Zvfhmin widening/narrowing vector conversions at SEW=16; FDT advertises both | RVA23 scalar conversion, vector conversion, and FDT tests |
| Additional scalar FP | Zfa RV64 instructions: FLI.S/D, FMINM/FMAXM, FLEQ/FLTQ, FROUND/FROUNDNX, and FCVTMOD.W.D; FDT advertises Zfa | RVA23 instruction decode, semantics, flags, and FDT tests |
| Wait-on-reservation-set | Zawrs WRS.NTO/WRS.STO encodings retire immediately (SimRV does not model low-power waits); FDT advertises Zawrs | RVA23 decode, reserved-encoding, retirement, and FDT tests |
| Vector bit manipulation | Zvbb operations decode and execute for supported SEW widths; FDT advertises Zvbb | Core semantic tests for bitwise, rotate, count, reverse, and widening-shift operations |
| Vector data-independent latency | All implemented Zvkt-listed operations have operand-independent guest-cycle latency; FDT advertises Zvkt | Pipeline cycle tests across vector operand patterns and three- and five-stage models |
| Data-independent latency | Implemented Zkt-listed instructions have operand-independent guest-cycle latency; DIV/REM are excluded as specified; Zkt is independent of scalar cryptography (`Zk`); FDT advertises Zkt | Pipeline tests for integer multiply and listed bit-manipulation operations across operand patterns in three- and five-stage models |
| Lower-mode XLEN | RV64 U-mode supports UXL=64 through the `mstatus`/`sstatus` CSR path; RV64 FDT advertises Ssu64xl | RVA23 CSR WARL and FDT tests |
| Supervisor timer interrupts | Sstc exposes `stimecmp` when M-mode enables STCE and asserts/deasserts supervisor timer pending from `mtime`; FDT advertises Sstc | Privilege-memory audit tests for XLEN-specific `stimecmp`, STCE access control, and timer transitions; FDT test |
| Base counters and timers | Zicntr implements `cycle`, `time`, and `instret`; lower-mode reads obey the `mcounteren`/`scounteren` gates; FDT advertises Zicntr | RVA23 counter-value and U/S access tests; FDT tests |
| Hardware performance counters | Zihpm counters 3–31 and event selectors are implemented; `mcounteren` and `scounteren` expose writable enables for implemented counters as required by Sscounterenw; FDT advertises Zihpm and Sscounterenw | HPM overflow/filtering tests and RVA23 S/U counter-enable access tests; FDT tests |
| State-enable CSR banks | `mstateen0-3`, `sstateen0-3`, and H-gated `hstateen0-3` storage is present; M/S enable bits gate CSR visibility, and `hstateen.SEO` controls guest access to `sstateen` CSRs with virtual-instruction faults | RVA23 state-enable CSR access, visibility, and guest SEO tests |
| Hypervisor counter-enable CSR | H-gated `hcounteren` is writable for implemented counters and gates VS/VU counter reads with the required virtual-instruction behavior; S/U access also observes `scounteren` | RVA23 guest-counter-enable and counter-access tests |
| Hypervisor CSR and return substrate | H/VS CSR state and access checks are present; `hgatp` accepts Bare and SvNNx4 modes, `vsatp` follows `satp` WARL modes, S CSR aliases select VS state in virtualization mode, MPV/MRET and SPV/SRET support guest returns, and synchronous traps can route to VS or HS. The RVA23S64 profile enables H; explicit ISA and CPU-model configurations retain their selected MISA | RVA23 H/VS CSR, guest return, and trap-routing tests |
| Hypervisor virtual-machine memory instructions | `HLV.*`, `HLVX.HU/WU`, and `HSV.*` decode and execute with SPVP-selected VS/VU privilege, VS/G-stage translation, load/store fault classes, `GVA`/`htval` reporting, and Ssnpm pointer-mask selection; HLVX uses execute permission while reporting load faults | RVA23 H virtual load/store tests cover decode, VS/G translation, execute-only HLVX, stores, load-page-fault routing, and retirement/writeback |
| Hypervisor interrupt routing | VS software/timer/external pending state, `hideleg`/`mideleg`, VS CSR aliases, and VS trap entry implement standard VS cause-number translation; guest external interrupt files use the H-permitted `GEILEN=0` configuration | RVA23 interrupt delegation WARL and VS trap-entry tests |
| Hypervisor fault values | `vstval` is populated on delegated VS traps; `htval` records GPA >> 2 for guest-page faults from G-stage translation, including VS Bare accesses | RVA23 VS trap-value and Shtvala guest-physical fault-value tests |
| Counter overflow filtering | Sscofpmf implements M/S/U event filtering, counter inhibit, sticky overflow reporting, and delegated LCOFIP; FDT advertises Sscofpmf | RVA23 CSR, overflow, and interrupt-delegation tests |
| User pointer masking | Ssnpm selects U-mode PMLEN=0 or PMLEN=7 through `senvcfg.PMM`; Supm is implied; RV64 FDT advertises both | RVA23 WARL and tagged physical load/store tests; FDT tests |
| NAPOT translation contiguity | Svnapot maps aligned 64 KiB regions through level-0 PTEs for Sv39/Sv48/Sv57; invalid N encodings fault; FDT advertises Svnapot | Svnapot alias translation and reserved-encoding tests; FDT tests |
| Hypervisor guest-stage translation core | CPU fetch and data translation select `vsatp` in guest mode and compose VS-stage walks with G-stage translation through `hgatp`; guest VS Bare accesses and HS HLV/HLVX/HSV accesses also pass through G-stage. `HFENCE.VVMA` and `HFENCE.GVMA` invalidate local translation state. G-stage page-table reads are currently synchronous internal RAM reads, including in cycle mode | RVA23 CPU two-stage translation through `vsatp`, H virtual-memory instruction, guest-physical walker, and HFENCE decode/privilege tests |
| Page-based memory types | Svpbmt decodes PMA/NC/IO leaf attributes and faults reserved PBMT encodings; NC/IO accesses bypass L1 data-cache paths and use coherent TileLink transfers; ordered execution and fences preserve IO and cross-attribute ordering; AMOs fault on non-PMA mappings without atomicity support; FDT advertises Svpbmt | Svpbmt PTE legality, uncached access, dirty-owner writeback, cache-bypass, non-PMA AMO-fault, and cycle-mode mixed-attribute fence-order tests |
| Accessed/dirty tracking | Svade faults when a required PTE A/D bit is clear. Optional Svadu controls hardware updates through `menvcfg.ADUE`; with Svadu disabled, ADUE is read-only zero | RVA23 page-walk and ADUE WARL tests; optional Svadu requires separate qualification |
| Supervisor trap entry | Sstvecd Direct mode stores any four-byte-aligned BASE; Sstvala records required delegated fault addresses and the faulting instruction for illegal-instruction exceptions; FDT advertises both | RVA23 supervisor trap tests for Direct vector WARL behavior and delegated fault values; FDT tests |
| TLB invalidation | Svinval (`sinval.vma`, `sfence.w.inval`, `sfence.inval.ir`) | Core semantic, RVA23 profile gates, and ACT suite |
| Vector | RISC-V Vector 1.0 (`V`), with configurable VLEN; RVA23 minimum VLEN=128 | 2391 Chips Alliance vector tests pass at VLEN=128 and 256; current ACT vector checks remain part of the full-suite qualification |
| Privilege | M/S/U execution, traps, interrupts, and CSR access (Privileged ISA 1.13) | Core semantic, ACT suite, and Linux boot gates |
| Address translation | Sv32 for RV32 and Sv39 for RV64; Bare mode is supported; Ssccptr hardware page-table reads use coherent main memory; FDT advertises Ssccptr | MMU and Svade page-walk tests, and Linux boot gates; FDT tests |

RVA23S64 includes every RVA23U64 mandatory extension, plus Zifencei and the privileged
requirements defined by RVA23S64. The profile's mandatory unprivileged set starts with the
little-endian RV64I base, followed by M, A, F, D,
C, B, Zicsr, Zicntr, Zihpm, Ziccif, Ziccrse, Ziccamoa, Zicclsm, Za64rs, Zihintpause, Zic64b,
Zicbom, Zicbop, Zicboz, Zfhmin, Zkt, V, Zvfhmin, Zvbb, Zvkt, Zihintntl, Zicond, Zimop, Zcmop,
Zcb, Zfa, Zawrs, and Supm. RVA23S64 additionally mandates Zifencei, Ss1p13, Svbare, Sv39,
Svade, Ssccptr, Sstvecd, Sstvala, Sscounterenw, Svpbmt, Svinval, Svnapot, Sstc, Sscofpmf, Ssnpm,
Ssu64xl, and Sha. Sha comprises H, Ssstateen, Shcounterenw, Shvstvala, Shtvala, Shvstvecd,
Shvsatpa, and Shgatpa. The table above records SimRV's implementation and evidence for these
requirements; the [ratified RVA23 v1.0 profile](https://docs.riscv.org/reference/rva23/v1.0/rva23-profiles.html)
defines their normative behavior.

## Optional RVA23 extensions

The ratified profile also defines optional extensions; the mandatory-only ACT configuration does
not qualify them. The following inventory identifies evidence to examine, not a claim of full
extension conformance. RVA23S64 includes the RVA23U64 options.

| Category | Options | Current evidence or follow-up |
| --- | --- | --- |
| U64 localized | Zvkng, Zvksg | Vector cryptography components exist; audit aggregate dependencies and independent instruction coverage. |
| U64 development | Zabha, Zacas, Ziccamoc, Zvbc, Zama16b | Zabha and Zacas have focused execution and gating tests; Zvbc has focused decoding and extension-gating tests. Audit AMOCAS.Q, memory atomicity and independent tests before qualifying these options. |
| U64 expansion | Zfh, Zbc, Zicfilp, Zicfiss, Zvfh, Zfbfmin, Zvfbfmin, Zvfbfwma | Zbc has bit-manipulation tests. Zvfh arithmetic is not advertised. Audit the remaining execution paths and independent tests. |
| S64 expansion | Sv48, Sv57, Zkr, Svadu, Sdtrig, Ssstrict, Svvptc, Sspm | Page-walk support and focused tests exist for several options; audit extension gating, privilege behavior, all execution modes and independent tests. Svadu and Sspm have CSR tests, which alone do not qualify full behavior. |

The [ratified RVA23 profile](https://docs.riscv.org/reference/rva23/v1.0/rva23-profiles.html)
defines these categories and requirements. Prioritize completing the existing Zabha, Zacas and
Svadu paths and obtaining independent evidence before expanding the advertised set.

Zacas needs particular attention in cycle mode: the memory stage currently implements
compare-and-swap as separate loads and stores, including separate accesses to each half of a wide operation.
The existing focused Zacas tests exercise instruction-fast execution. They do not establish
atomicity against other harts or precise wide-access fault behavior in cycle mode. Instruction-mode
SMP execution uses a machine-wide memory lock around AMOs, but that does not establish the same
guarantees for cycle-mode interconnect transactions. Treat Zacas as requiring further
qualification until these paths have concurrency and fault tests.

`G` includes I, M, A, F, D, Zicsr, and Zifencei. The `Zb` and `V` extensions above are additional
extensions; they are not implied by `G`. MISA contains the single-letter extension bits only and
therefore cannot describe individual `Zb*` subsets. MISA's S and U bits report privilege-mode
support; they are not instruction-extension letters in an ISA naming string.

The `--isa gc` preset selects G plus C and does not implicitly enable B or V. SimRV's canonical
extension preset is `gcv` (or `gc` for profiles without vector); RVA23 profile selection is the
primary way to request the project's target architecture. XLEN-qualified forms
such as `rv64gcv` and `rv64gc` are standard. Ratified Bitmanip sub-extensions (`zba`, `zbb`, `zbc`, `zbs`)
are appended canonically (e.g. `rv64gcv_zba_zbb_zbc_zbs` or `rv64gc_zba_zbb_zbc_zbs`). The standard
single-letter form `gcbv` is accepted as G, C, B, and V. Nonstandard `zb` shorthand is rejected;
use the ratified sub-extension names. Naming the preset explicitly does not override the vector
qualification limits below.

For Vector 1.0, `vlenb` reflects the configured VLEN, `vstart` has enough writable bits for the
maximum VLMAX, prestart elements remain undisturbed, and successful vector instructions clear
`vstart`. Restartable vector memory faults retain the faulting element index. Operations that the
specification defines as non-restartable with nonzero `vstart` raise an illegal-instruction trap.
Dispatched vector instructions conservatively transition `mstatus.VS` to Dirty, including
instructions that update restart state before a fault.

## Architectural Compatibility Testing (ACT)

SimRV verifies its default 64-bit profile (`rva23s64`) against the RISC-V Architectural Compatibility Test (ACT) framework:

- **Signature dumping**: Bare-metal execution supports `--signature <file>` or `+signature=<file>`, extracting memory between `begin_signature` (or `rvtest_sig_begin`) and `end_signature` (or `rvtest_sig_end`) to format-compliant hex output files.
- **RVA23 Mandatory Extensions**: Automated regression suites verify Zicond, CMO, Svinval, Bitmanip (`zba`, `zbb`, `zbs`), and profile CSR configurations against golden architectural signatures.
- **Continuous Integration**: The `rva23-act` suite is registered as a required verification gate in RV64 release evidence generation. It is not an RV32 profile test; the RV32 CI matrix runs its own width-specific gates.

The rc.19 baseline used ACT4 commit `3d5cc368e64565360dd57e9811ad863cf325beca` and generated
3191 ELFs: 3116 passed and 75 failed. Differential execution isolated two time-counter failures
to the fast path; the other 73 also failed in detailed execution. Fast-path counter polling and
other architectural fixes were subsequently added.

The current upstream ACT4 `act4` head checked for this run is
`1c3e9f2a89e103eeed0a3e6ba1bc699f100fd481` (2026-11-14). Its full RVA23S64 suite at VLEN=128
contains 3202 ELFs; the local run passed **3202/3202**, with zero failures or timeouts. The CI job
resolves the upstream branch head at run time, records its revision, and checks both before and
after qualification that the branch has not moved. Every generated ELF must pass. Shared ACT output is kept under
`../../tests/act4/<ACT commit>` with provenance beside the suite.
The source suite revision is the `riscv-arch-test` suite (configured via `RISCV_ARCH_TEST_DIR`).
[ACT run instructions are maintained in the repository](https://github.com/archlab-sciencetokyo/SimRV/blob/dev/tests/act4/README.md).

## RVA23S64 qualification status

Local RVA23S64 evidence includes profile-specific regressions, 2391 Chips Alliance base-V tests at
VLEN=128 and VLEN=256, Sha's seven constituent ACT categories, and the current upstream ACT4 suite
(3202/3202 at VLEN=128). Both local architecture CTest gates pass. Remote release CI gates must
also pass before the release is considered complete. This test evidence is not formal
RISC-V International certification.

FDT advertisements describe implemented capabilities and are not themselves evidence of
conformance.

- Scalar and vector floating-point support RNE, RTZ, RDN, RUP, and RMM. Scalar RMM arithmetic,
  fused operations, narrowing, and integer-to-float conversions use software tie detection over
  host RNE results; integer conversions to integer and binary16 conversions implement RMM
  explicitly. Focused scalar and vector semantic tests cover halfway cases and accrued flags. This
  has focused halfway-case and accrued-flag coverage; the vector suite additionally exercises the
  mandatory base vector FP instruction families at VLEN=128 and VLEN=256.
- The Chips Alliance vector suite covers the base V instruction families and passes at the RVA23
  minimum VLEN=128 and at VLEN=256. The profile-mandated Zvbb, Zvfhmin, and Zvkt features have
  focused implementation tests. Zvkb is not a separate RVA23 mandatory extension. Optional Zvfh
  arithmetic is not advertised; SEW=16 vector FP is limited to the conversions required by
  Zvfhmin.

Vector FP arithmetic observes `frm`, accrues host IEEE exceptions into `fflags`, canonicalizes NaN
results, and uses fused host operations for architecturally fused multiply-accumulate instructions.
Invalid dynamic rounding modes and scalar FP widths/extensions cause illegal-instruction traps.

## Privileged-state notes

- Trap entry and xRET maintain the architectural interrupt-enable stack and clear reservations.
  Reads of `mepc`/`sepc`, including implicit xRET reads, mask bit 1 whenever disabling C changes
  IALIGN from 16 to 32. RV64-hosted RV32 cause values translate the architectural interrupt bit
  without changing native RV32 cause storage.
- SXL and UXL accept only the implemented RV32/RV64 WARL encodings and are initialized consistently
  with the selected machine XLEN. Without S-mode, supervisor status fields are read-only zero;
  without U-mode, MPRV and UXL are read-only zero. MPP accepts only implemented privilege modes and
  xRET resets it to U when U-mode
  is implemented, otherwise M. SRET clears SPP to zero. TVM, TW, TSR, MPRV, SUM, MXR, FS, and VS
  follow their privilege/extension
  presence rules. Obsolete draft-N user interrupt bits, delegation CSRs, and URET are not
  implemented and remain reserved/illegal. Supervisor CSR encodings are inaccessible when the
  selected ISA preset omits S, including from M-mode.
- `medeleg` exposes only exception causes that can originate below S-mode: causes 0-8, 12, 13,
  and 15. Supervisor/Machine ECALL, hypervisor, reserved, and double-trap causes are read-only zero.
- RV32 high-half counter CSRs are illegal in an RV64 personality. Unimplemented HPM counters and
  event selectors are legal hardwired-zero WARL registers, while unsupported environment-control
  (`*envcfg`) CSRs remain reserved rather than appearing as zero-valued implementations.
- `mstatus.SD` is synthesized from Dirty FS, VS, or XS state and moves to architectural bit 31 for
  an RV32 personality hosted by the RV64 build. Debug-only CSR encodings remain inaccessible to
  ordinary guest M-mode. With no implemented PMP entries, legal PMP CSRs are hardwired to zero;
  RV64's reserved odd-numbered `pmpcfg` encodings still trap as illegal instructions.
- The platform PLIC reserves interrupt source zero: its priority and enable bits read as zero and
  ignore writes. Equal-priority claims retain the standard lowest-source-ID tie break. `mip.MSIP`,
  MTIP, and MEIP are read-only signals from CLINT/PLIC; M-mode can write SSIP, STIP, and the
  software component of SEIP when S-mode exists. PLIC-driven and software-driven SEIP are tracked
  separately and read back as their architectural logical OR. Writable STIP is likewise retained
  independently of the direct-SBI timer signal, so timer reevaluation cannot erase a software-posted
  supervisor timer interrupt.
- Address translation always uses the active architectural XLEN, including Sv32 in an RV64-capable
  build and MPRV accesses using MPP's effective XLEN. Failed physical PTE reads produce the
  instruction/load/store access fault corresponding to the original access; malformed or
  permission-denied PTEs produce page faults. Instruction fetch likewise propagates physical bus
  errors and does not wrap a split 32-bit instruction across the end of RAM. Physical DRAM routing
  compares the complete address and access width, so high RV64 address bits and end-of-region
  accesses cannot alias through the RAM backing mask.

## Platform and SBI boundary

SimRV has two distinct supervisor-environment paths:

- With an FDT/OpenSBI image or multi-hart SMP configuration, supervisor ECALLs trap architecturally into the guest's M-mode
  firmware. OpenSBI owns the SBI version and extension set (including multi-hart HSM and IPI management) in this configuration.
- In single-hart direct-boot mode without external M-mode firmware, SimRV provides a built-in direct SBI environment. It advertises Base,
  TIME, RFENCE, IPI, and SRST.

The direct SBI environment follows the standard two-register return convention for ratified SBI
(v2.0 / v3.0, returning specification version 2.0) and intercepts only supervisor ECALLs; machine
ECALLs remain ordinary architectural traps. RFENCE and IPI hart-mask arguments are validated against
the active hart set. A successful SRST request is terminal: shutdown stops the machine and cold/warm
reboot requests a machine restart.

The device tree describes the platform independently of Linux so other supervisor software and
RTOSes can use the same UART, interrupt controller, timer, PCIe/VirtIO, and syscon power devices.

## Interpreting test results

A passing native build is not evidence of ISA compliance. Release evidence should record the XLEN,
ISA preset, VLEN, compiler, external test-suite revision, reference-model revision, and any skipped
tests. Missing external suites are reported as unavailable and must not be presented as passes.

Known deviations or untested optional behavior must be removed from the advertised profile or
listed here before release. The release manifest is the authoritative list of profiles shipped in a
particular release.

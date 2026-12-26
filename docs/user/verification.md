# Verification runners

The `simrv-tests` package includes the ACT4 and vector runner programs. It does not include the
upstream test repositories, generated test ELFs, or a RISC-V cross-toolchain. Obtain those inputs
separately and keep generated files in a work directory outside the source tree.

## ACT4

The ACT4 runner consumes generated ELF files; it does not generate them. Follow the
[ACT4 setup and generation notes](https://github.com/archlab-sciencetokyo/SimRV/blob/dev/tests/act4/README.md)
to select an upstream revision, install its prerequisites, and build the RVA23S64 corpus. Then run:

```sh
simrv-act4-tests --simrv /path/to/simrv \
  --elf-dir /path/to/generated/rva23s64/elfs \
  --report /path/to/work/simrv-report.json \
  --jobs 4
```

Use `--mode cycle-accurate` to run the same ELFs through the cycle-accurate model. Increase
`--timeout` for that slower mode. `--compare-detailed-on-failure` can rerun failed ELFs in
instruction-detailed mode. The JSON report includes the selected mode, SimRV build identity,
per-test status, and duration.

## Vector tests

The vector runner uses the external
[`chipsalliance/riscv-vector-tests`](https://github.com/chipsalliance/riscv-vector-tests)
repository, a RISC-V GCC toolchain, and matching `objcopy` and `nm` utilities. It can build the
test generator itself when Go is installed, or use a prebuilt generator with `--generator`.

```sh
simrv-vector-tests \
  --simrv /path/to/simrv \
  --xlen 64 \
  --gcc /path/to/riscv64-unknown-elf-gcc \
  --objcopy /path/to/riscv64-unknown-elf-objcopy \
  --nm /path/to/riscv64-unknown-elf-nm \
  --vector-tests-dir /path/to/riscv-vector-tests \
  --work-dir /path/to/work/vector \
  --jobs 4
```

Choose `--xlen 32` for an RV32 SimRV build. `--mode cycle-accurate`, `--timeout`, and
`--generator-timeout` control execution and corpus-generation limits. Use `--help` for all options.

Both runners need the SimRV tests component (or source build). Results depend on the
upstream corpus revision and toolchain, so record those alongside reports when comparing runs.

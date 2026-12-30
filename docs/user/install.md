# Install SimRV

SimRV provides host builds for Linux and macOS. Host architecture describes the computer running
the simulator; guest architecture describes the RISC-V system being simulated. The installed
`simrv` executable runs RV64 guests and provides RV32 guest compatibility. Native RV32 builds remain
a source-level validation target and are not distributed separately.

| Host | Architectures | Release artifacts |
| --- | --- | --- |
| Linux | `x86_64`, `aarch64` | RPM and DEB bundles, plus static musl archives with tools and development files for both architectures. |
| macOS | `arm64` | Archives with the simulator and companion binaries. They require Homebrew's Boost and libslirp libraries. |
| Windows | Use Linux builds in WSL2 | SimRV relies on POSIX terminal I/O, file descriptors, polling, and process APIs; it has no native Windows build. |

The `aarch64` Linux archive targets the generic ARMv8-A baseline. VirtIO-FS directory sharing is
Linux-only. User-mode networking uses libslirp on Linux and macOS. See the
[WSL2 guide](https://learn.microsoft.com/windows/wsl/) for the Linux compatibility option on
Windows.

Download the package bundle or host archive for your system from
[GitHub Releases](https://github.com/archlab-sciencetokyo/SimRV/releases). Beta releases are marked
as prereleases.

## Install the macOS release archive

The release workflow provides an `arm64` archive for Apple silicon. Install its runtime libraries,
extract it under a dedicated directory, and add its `bin` directory to `PATH`:

```bash
brew install boost libslirp
SIMRV_PREFIX="$HOME/.local/opt/simrv"
mkdir -p "$SIMRV_PREFIX"
tar -xzf "SimRV-macos-arm64-vVERSION.tar.gz" -C "$SIMRV_PREFIX"
export PATH="$SIMRV_PREFIX/bin:$PATH"
simrv --version
```

The binaries are not signed or notarized, so macOS may ask you to approve them before first use.
See [Uninstall and clean up](#uninstall-and-clean-up) when you no longer need it.

## Build from source on macOS

The release workflow validates macOS 26 with GCC 16 on Apple silicon.
The source build and release archive require Homebrew's Boost and libslirp libraries. CI smoke
tests do not qualify every TUI feature.

Install the dependencies with Homebrew, then configure and build:

```bash
brew install boost libslirp cmake ninja gcc
cmake -S . -B build/macos -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=gcc-16 \
  -DCMAKE_CXX_COMPILER=g++-16 \
  -DSIMRV_XLEN=64 \
  -DSIMRV_ALLOW_UNQUALIFIED_TOOLCHAIN=ON \
  -DSIMRV_ENABLE_LTO=OFF
cmake --build build/macos --target SimRV --parallel 2
build/macos/simrv --help
```

Graphical guest display uses Kitty graphics when detected, then SIXEL when available; support
depends on the terminal emulator, not just the host OS. The TUI falls back to text when neither is
available.

## Portable archive

Portable archives contain the simulator, tools, test runners, and development files. Their
executables are fully statically linked against musl. They cannot load shared-library extensions;
use a native package or source build for device, CFU, or parity plugins. The bundled C++ SDK was
built against musl and requires a compatible musl toolchain and dependencies. The contents of
older releases may differ; inspect the archive file list before installing.
Use the `x86_64` archive for x86_64 Linux and the `aarch64` archive for 64-bit ARM Linux; neither
needs host glibc or SimRV runtime libraries. For a per-user install, extract into a dedicated,
versioned prefix, replacing `VERSION` with the downloaded release version:

```bash
ARCH="$(uname -m)" # x86_64 or aarch64
SIMRV_PREFIX="$HOME/.local/opt/simrv-vVERSION"
tar -tzf "SimRV-linux-${ARCH}-vVERSION.tar.gz"
mkdir -p "$SIMRV_PREFIX"
tar -xzf "SimRV-linux-${ARCH}-vVERSION.tar.gz" \
  --strip-components=1 -C "$SIMRV_PREFIX"
export PATH="$SIMRV_PREFIX/bin:$PATH"
simrv --version
```

Add the `PATH` export to your shell startup file for future sessions. The archive is useful on
older distributions, containers, and compute servers. It does not register with the package manager
or remove files left by older versions. Use a new prefix when upgrading; after inspecting its
contents, remove an old dedicated prefix when it is no longer needed. Native `.deb` and `.rpm`
installs normally need administrator rights but provide managed upgrades and removal.

## Fedora and RPM systems

The RPM bundle contains repository metadata and four package types for each supported Linux host
architecture. Select the package matching the current host. For a normal simulator installation,
install only the runtime package:

```bash
mkdir simrv-rpm && tar -xzf SimRV-rpm-packages-vVERSION.tar.gz -C simrv-rpm
RPM_ARCH="$(rpm --eval '%{_arch}')"
sudo dnf install ./simrv-rpm/simrv-[0-9]*."$RPM_ARCH".rpm
simrv --version
```

Install `simrv-devel-*.rpm` to develop C++ applications against SimRV, `simrv-tools-*.rpm` for
the configuration wizard, generic parity/benchmark utilities, and Linux/Buildroot image builder,
and `simrv-tests-*.rpm` for the compliance test runners. The ACT4 and vector runners require
separately obtained test sources, generated ELFs, and/or cross-toolchains; these are not bundled.
See the [verification runner guide](verification.md) for prerequisites and examples. Upgrade by
installing the corresponding packages from a newer bundle. Remove them with
`sudo dnf remove simrv simrv-devel simrv-tools simrv-tests`.

To install the runtime and SDK together from the downloaded bundle:

```bash
RPM_ARCH="$(rpm --eval '%{_arch}')"
sudo dnf install ./simrv-rpm/simrv-[0-9]*."$RPM_ARCH".rpm \
  ./simrv-rpm/simrv-devel-[0-9]*."$RPM_ARCH".rpm
```

## Debian and Ubuntu

The DEB bundle includes a `Packages` dependency manifest. Install the runtime package with APT so
host-library dependencies are resolved normally:

```bash
mkdir simrv-deb && tar -xzf SimRV-deb-packages-vVERSION.tar.gz -C simrv-deb
DEB_ARCH="$(dpkg --print-architecture)"
sudo apt install ./simrv-deb/simrv_*_"$DEB_ARCH".deb
simrv --version
```

The optional `simrv-devel` package provides the C++ SDK; the `simrv-tools` and `simrv-tests`
packages also depend on the matching `simrv` version. Install the needed `.deb` files with the
same command. For example, to add the tools and headers for extension development:

```bash
sudo apt install ./simrv-deb/simrv-tools_*_"$DEB_ARCH".deb \
  ./simrv-deb/simrv-devel_*_"$DEB_ARCH".deb
```
Upgrade from a newer bundle or remove packages with
`sudo apt remove simrv simrv-devel simrv-tools simrv-tests`.

To install the runtime and SDK together from the downloaded bundle:

```bash
DEB_ARCH="$(dpkg --print-architecture)"
sudo apt install ./simrv-deb/simrv_*_"$DEB_ARCH".deb \
  ./simrv-deb/simrv-devel_*_"$DEB_ARCH".deb
```

## C++ development package

The native `simrv-devel` package contains SimRV's public C++ headers, the static runtime library,
and the CMake package that exports `SimRV::runtime`. It is optional for native packages. Native SDK
packages are qualified on Ubuntu 24.04 and RHEL 10-compatible systems; the SDK expects a C++23-capable compiler. Source installs also provide the
CMake package and do not require a native development package.

Link the exported target from a CMake project:

```cmake
find_package(SimRV 3.0 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE SimRV::runtime)
```

The target supplies the C++23 compile requirement and required system link dependencies. A
consumer can then include public headers such as `simrv/core/MachineConfig.hpp`.

The native package puts the CMake config in the system search path. A full source install also
installs the SDK under its chosen prefix; for the default `/usr/local/simrv` source prefix, pass
`-DCMAKE_PREFIX_PATH=/usr/local/simrv` when configuring the consumer. The portable archive also
includes the SDK, built for musl; consumers need a compatible musl toolchain and dependencies,
including pkg-config and libslirp development files.

## Supported Linux distributions

Native RPM and DEB packages are built for `x86_64` and `aarch64`, with package installation and removal
checked in release CI. Portable TGZ archives are published for both Linux architectures:

!!! info "Choose an install format"
    Use the RPM or DEB bundle for OS-managed installation and removal. Choose the static TGZ for
    older distributions, containers, or servers where you want to avoid host C++ runtime
    dependencies.

| Package | Tested distributions | Notes |
| --- | --- | --- |
| RPM | Rocky Linux 10 and Fedora 44 | `x86_64` and `aarch64` packages, built against the RHEL 10 glibc baseline; the simulator statically links its C++ runtime. |
| DEB | Ubuntu 24.04 and Debian sid | `amd64` and `arm64` packages, built against Ubuntu 24.04; the simulator statically links its C++ runtime. |
| Static TGZ | Fedora 40, Ubuntu 22.04/24.04, and Debian 12/13 | `x86_64` and `aarch64` archives; no glibc, libstdc++, or TOML runtime packages required. |

The distribution matrix exercises these systems on `x86_64`. Separate native package jobs build
and test RPMs on Rocky Linux 10 and DEBs on Ubuntu 24.04 for both `x86_64` and `aarch64`; the
portable archives are built and smoke-tested on Alpine for both architectures. The additional
distribution-matrix entries do not establish `aarch64` coverage. Unlisted distributions are not
covered by that compatibility testing; validate the archive on an unlisted host before deployment.

## What the packages include

| Package | Included content | Compatibility notes |
| --- | --- | --- |
| `simrv` | Simulator, CPU model configs, user docs, example assembly/source, and classroom mission files | `x86_64` or `aarch64` Linux host; RV64 guests and RV32 guest compatibility |
| `simrv-devel` | Public C++ headers, static runtime library, and `SimRV::runtime` CMake package | Optional native SDK; C++23 compiler and host-compatible C++ standard library |
| `simrv-tools` | CPU configuration wizard, RTL parity, benchmarking, and optional Linux/Buildroot image builder with its templates and profiles | Standalone utilities; image building requires Linux host build dependencies, and RTL parity also needs the selected external RTL/toolchain environment |
| `simrv-tests` | Architectural compliance test drivers (ACT4 and Vector test runners) | Standalone test execution drivers; requires separately prepared test suites |

Packages do not include a RISC-V cross compiler, generated guest ELF files, Linux images, or
external test suites. Install a RISC-V ELF toolchain to build the examples. The ISA lesson
Makefile writes to `/tmp` by default; the hello Makefile uses a local build directory unless
`OUT` is set. The sample mission and its source are installed under
`/usr/share/doc/SimRV/examples/isa`. Copy that tree to a writable directory before building an
installed example. For example, with a RISC-V GCC toolchain whose executable is named
`riscv64-unknown-elf-gcc`:

```bash
example_dir="$(mktemp -d)"
cp -a /usr/share/doc/SimRV/examples/isa "$example_dir/"
cd "$example_dir/isa"
make XLEN=64 RISCV_PREFIX=riscv64-unknown-elf-
simrv --tui --baremetal \
  -m /tmp/simrv-isa-rv64/control-flow-calls.elf \
  --mission lessons/control-flow-calls.mission
```

To use another cross toolchain, set `RISCV_PREFIX` to its compiler prefix and ensure it targets
the selected XLEN and ABI. The generated ELF stays in `/tmp`; the mission path is relative to the
copied source tree. The side-by-side mission layout needs a terminal at least 144 columns wide.

## Build from source

Source builds require a C++23 compiler, CMake 3.31 or newer, Ninja, Boost headers, libslirp
development files, and pkg-config:

```bash
git clone https://github.com/archlab-sciencetokyo/SimRV.git
cd SimRV
cmake --preset rv64-release
cmake --build --preset rv64-release -j"$(nproc)"
./build/rv64-release/simrv --version
```

By default, source installs keep SimRV's files separate from other applications under
`/usr/local/simrv`. The executable is `/usr/local/simrv/bin/simrv`; add that `bin` directory to
your `PATH` to invoke it as `simrv`:

```bash
sudo cmake --install build/rv64-release --prefix /usr/local/simrv
export PATH="/usr/local/simrv/bin:$PATH"
simrv --version
```

Put the `export PATH=...` line in your shell's startup file if you want it in future sessions. To
choose another prefix, configure with `-DCMAKE_INSTALL_PREFIX=/path/to/prefix` or override it for
one install with `cmake --install build/rv64-release --prefix /path/to/prefix`. In either case,
the executable is installed under `<prefix>/bin` and SimRV data under `<prefix>/share/SimRV`.

For a per-user Linux installation with tools, headers, and shared-plugin support, build the package
binaries with the Linux builder enabled, then install to a dedicated prefix. This uses the host
compiler and libraries, which must be available to your account:

```bash
cmake --preset rv64-release -DSIMRV_ENABLE_LINUX_TOOLS=ON
cmake --build --preset rv64-release --target simrv-package-binaries
cmake --install build/rv64-release --prefix "$HOME/.local/opt/simrv"
export PATH="$HOME/.local/opt/simrv/bin:$PATH"
simrv --version
```

On macOS, use the GCC configuration from [Build from source on macOS](#build-from-source-on-macos),
then build and install its package binaries without the Linux-only image builder:

```bash
cmake --build build/macos --target simrv-package-binaries --parallel 2
cmake --install build/macos --prefix "$HOME/.local/opt/simrv"
export PATH="$HOME/.local/opt/simrv/bin:$PATH"
```

Use `-DCMAKE_PREFIX_PATH="$HOME/.local/opt/simrv"` when configuring an extension or SDK consumer.
Add the `PATH` export to your shell startup file for future sessions. The dedicated prefix can be
removed after inspecting its contents; see [Uninstall and clean up](#uninstall-and-clean-up).

The install also includes
`/usr/local/simrv/share/SimRV/SimRVBuildMetadata.json`. It records the SimRV version, source Git
revision, target XLEN, compiler, generator, host platform, and optional `SOURCE_DATE_EPOCH` used
for reproducible builds. Its schema is installed at
`/usr/local/simrv/share/SimRV/schemas/simrv-build-metadata.schema.json`.

The tools package provides shell autocompletion for Bash, Zsh, and Fish via `simrv-tools completion`:

```bash
# Bash (add to ~/.bashrc for persistence):
eval "$(simrv-tools completion bash)"

# Zsh (add to ~/.zshrc before compinit):
eval "$(simrv-tools completion zsh)"

# Fish (run once to install for future sessions):
mkdir -p ~/.config/fish/completions
simrv-tools completion fish > ~/.config/fish/completions/simrv.fish
```

Build `rv32-release` only when a native RV32 strict-width implementation is required for
verification. Normal users should use the RV64-capable build.

## First run

The runtime package includes source for a small bare-metal hello program, but not a RISC-V cross
compiler or prebuilt guest ELF. Install a bare-metal RISC-V GCC toolchain and ensure
`riscv64-unknown-elf-gcc` and `riscv64-unknown-elf-objcopy` are on `PATH`. Copy the example from
`<prefix>/share/doc/SimRV/examples/hello` to a writable directory (`<prefix>` is `/usr` for native
packages, or your chosen archive or source-install prefix):

```bash
example_dir="$(mktemp -d)"
cp -R /usr/share/doc/SimRV/examples/hello "$example_dir/"
make -C "$example_dir/hello" XLEN=64 OUT=/tmp/simrv-hello-rv64
simrv --cli --baremetal -m /tmp/simrv-hello-rv64/hello.elf
```

Replace `/usr` in the copy command with your installation prefix if needed. The copied source is
in `$example_dir`; remove it after inspection if you no longer need it. A successful run prints
`Hello from SimRV!`, followed by the example's counting and arithmetic output. For a differently
named toolchain, pass `RISCV_PREFIX=<compiler-prefix>` to `make`.

## Uninstall and clean up

Remove native packages with the package manager commands above. For a macOS archive or source
installation in a dedicated prefix, inspect that directory and remove it only if it contains no
other files you need. For a dedicated per-user prefix, for example:

```bash
SIMRV_PREFIX="$HOME/.local/opt/simrv-vVERSION" # use your actual dedicated prefix
ls -la "$SIMRV_PREFIX"
# After checking the contents:
rm -rf "$SIMRV_PREFIX"
```

Source installs into a shared prefix can be inspected using the build tree's `install_manifest.txt`; do
not blindly delete its entries, because files may have been replaced by another installation. The
manifest may also omit install-time aliases. If the build tree or original portable archive is gone,
there is no complete automatic uninstall record: inspect the prefix and remove only confirmed SimRV
files, or use a package manager for future installations.

Uninstalling does not remove user-created projects or guest images. Optional files to inspect and
remove separately include:

- Linux builder caches: `${XDG_CACHE_HOME:-$HOME/.cache}/SimRV/linux-build`.
- Linux builder images: `${XDG_DATA_HOME:-$HOME/.local/share}/SimRV/images` (these may contain valuable guest data).
- Linux builder version settings: `${XDG_CONFIG_HOME:-$HOME/.config}/SimRV/linux-versions.conf`.
- TUI preferences: `${XDG_CONFIG_HOME:-$HOME/.config}/simrv/tui.conf`, or the path selected by
  `SIMRV_TUI_PREFERENCES` when it names a file (`off` disables persistence).
- User-installed extensions: `${XDG_DATA_HOME:-$HOME/.local/share}/simrv/extensions` and `plugins`.
- Example projects, `/tmp/simrv-hello-rv64`, and any custom build or image directories chosen via environment variables.
- Shell startup changes for `PATH` or completion, and the Fish completion file if you created one.

Review each location before removal. Source checkouts can also contain build trees and `images/`;
keep any work or guest data you need before deleting them.

## Next steps

- Follow the [CLI quickstart](index.md) to run a bare-metal image.
- Read [Bare-Metal and Embedded](baremetal.md) for physical-memory and platform details.
- Read [Full-System Linux](linux.md) to build and boot a Linux image.

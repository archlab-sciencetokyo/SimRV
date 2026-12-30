#!/bin/sh
set -eu

: "${SIMRV_ASSET_BASE:?SIMRV_ASSET_BASE is required}"
: "${SIMRV_ARCH:?SIMRV_ARCH is required}"
: "${SIMRV_HOST_UID:?SIMRV_HOST_UID is required}"
: "${SIMRV_HOST_GID:?SIMRV_HOST_GID is required}"

case "$(uname -m)" in
    x86_64) host_arch=x86_64 ;;
    aarch64) host_arch=aarch64 ;;
    *) echo "Unsupported portable build host: $(uname -m)" >&2; exit 1 ;;
esac
test "$SIMRV_ARCH" = "$host_arch"

asset="${SIMRV_ASSET_BASE}.tar.gz"

restore_workspace_owner() {
    for path in build portable-package "$asset" portable-archive.list /ccache /usr/local; do
        if [ -e "$path" ]; then
            chown -R "${SIMRV_HOST_UID}:${SIMRV_HOST_GID}" "$path"
        fi
    done
}
trap restore_workspace_owner EXIT

# Alpine provides a musl-native GCC toolchain. GCC 15 supplies the C++23
# headers; the static system libraries let the archive run without host glibc.
apk add --no-cache build-base boost-dev ccache cmake file gettext-static glib-dev glib-static \
    linux-headers meson ninja pcre2-static pkgconf python3 tar wget zlib-static

if [ ! -f /usr/local/lib/libslirp.a ] || [ ! -f /usr/local/lib/pkgconfig/slirp.pc ]; then
    wget -q https://gitlab.freedesktop.org/slirp/libslirp/-/archive/v4.9.5/libslirp-v4.9.5.tar.bz2 \
        -O /tmp/libslirp-v4.9.5.tar.bz2
    echo '4f59df896cb345ea76d7f68b1e820872feaa9d8255a6761f6bf8a0f2d5144bcd  /tmp/libslirp-v4.9.5.tar.bz2' \
        | sha256sum -c -
    tar -xjf /tmp/libslirp-v4.9.5.tar.bz2 -C /tmp
    meson setup /tmp/libslirp-build /tmp/libslirp-v4.9.5 \
        --prefix=/usr/local --buildtype=release --default-library=static -Dstatic=true
    ninja -C /tmp/libslirp-build install
    # libslirp's Meson build creates a static_library when `static=true`, but that
    # target is not marked for installation. Stage it explicitly so CMake's
    # pkg-config dependency resolves to the archive instead of a missing library.
    install -Dm644 /tmp/libslirp-build/libslirp.a /usr/local/lib/libslirp.a
    # Meson/GNU ar emits a thin archive whose members are relative to the archive.
    # Keep its member directory beside the staged archive so the linker can resolve it.
    cp -a /tmp/libslirp-build/libslirp.a.p /usr/local/lib/
fi
export PKG_CONFIG_PATH=/usr/local/lib/pkgconfig

if [ -d /ccache ]; then
    export CCACHE_DIR=/ccache
    export CCACHE_MAXSIZE=2G
    export CCACHE_COMPRESS=true
fi

cmake -S . -B build/rv64-musl-release -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DSIMRV_XLEN=64 -DSIMRV_ENABLE_LINUX_TOOLS=ON \
    -DCMAKE_C_COMPILER_LAUNCHER=ccache \
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DSIMRV_X86_64_V3_BASELINE=OFF \
    -DSIMRV_NATIVE_HOST_OPTIMIZATIONS=OFF \
    -DSIMRV_WARNINGS_AS_ERRORS=ON \
    -DSIMRV_ALLOW_UNQUALIFIED_TOOLCHAIN=ON \
    -DPKG_CONFIG_ARGN=--static \
    -DCMAKE_PROJECT_SimRV_INCLUDE="${PWD}/.github/scripts/static-library-search.cmake" \
    -DCMAKE_EXE_LINKER_FLAGS="-L/usr/local/lib -static -static-libgcc -static-libstdc++"
cmake --build build/rv64-musl-release --target simrv-package-binaries --parallel "$(nproc)"

file build/rv64-musl-release/simrv | grep -E 'statically linked|static-pie linked'
if readelf -d build/rv64-musl-release/simrv | grep -q ' NEEDED '; then
    echo "Portable archive binary has dynamic library dependencies" >&2
    exit 1
fi

mkdir -p portable-package
cpack --config build/rv64-musl-release/CPackConfig.cmake -G TGZ \
    -D CPACK_COMPONENTS_ALL="Runtime;Tools;Tests;Development" \
    -D CPACK_COMPONENTS_GROUPING=ALL_COMPONENTS_IN_ONE -B portable-package
archive_count="$(find portable-package -maxdepth 1 -type f -name '*.tar.gz' | wc -l | tr -d ' ')"
test "$archive_count" -eq 1
archive="$(find portable-package -maxdepth 1 -type f -name '*.tar.gz' | head -n 1)"
mv "$archive" "$asset"
tar -tzf "$asset" > portable-archive.list
for entry in usr/bin/simrv usr/bin/simrv-tools usr/bin/simrv-benchmark \
    usr/bin/simrv-config-wizard usr/bin/simrv-cpu-wizard \
    usr/bin/simrv-rtl-parity usr/bin/simrv-parity usr/bin/simrv-act4-tests usr/bin/simrv-act \
    usr/bin/simrv-vector-tests usr/bin/simrv-vector usr/bin/simrv-linux-builder \
    usr/bin/simrv-buildroot-post-build usr/bin/simrv-linux-builder-post-build \
    usr/include/simrv/device/ExternalDevice.h \
    usr/share/cmake/SimRV/SimRVConfig.cmake usr/share/SimRV/SimRVBuildMetadata.json; do
    grep -qx "$entry" portable-archive.list
done
for binary in simrv simrv-tools simrv-benchmark simrv-config-wizard simrv-rtl-parity \
    simrv-act4-tests simrv-vector-tests simrv-linux-builder simrv-buildroot-post-build; do
    file "build/rv64-musl-release/$binary" | grep -E 'statically linked|static-pie linked'
    if readelf -d "build/rv64-musl-release/$binary" | grep -q ' NEEDED '; then
        echo "$binary has dynamic library dependencies" >&2
        exit 1
    fi
    "build/rv64-musl-release/$binary" --version >/dev/null
done
grep -q '^usr/share/SimRV/schemas/simrv-build-metadata.schema.json$' portable-archive.list
# Validate the exported SDK against the actual archive, with the same musl toolchain and
# static dependencies used to produce it. A glibc host toolchain cannot consume this SDK.
sdk_test_dir="$(mktemp -d)"
mkdir -p "$sdk_test_dir/extracted"
tar -xzf "$asset" -C "$sdk_test_dir/extracted"
for binary in simrv simrv-tools simrv-benchmark simrv-config-wizard simrv-cpu-wizard \
    simrv-rtl-parity simrv-parity simrv-act4-tests simrv-act simrv-vector-tests simrv-vector \
    simrv-linux-builder simrv-buildroot-post-build simrv-linux-builder-post-build; do
    "$sdk_test_dir/extracted/usr/bin/$binary" --version >/dev/null
done
cmake -S tests/package-consumer -B "$sdk_test_dir/consumer" -G Ninja \
    -DCMAKE_PREFIX_PATH="$sdk_test_dir/extracted/usr" \
    -DPKG_CONFIG_ARGN=--static \
    -DCMAKE_PROJECT_INCLUDE="${PWD}/.github/scripts/static-library-search.cmake" \
    -DCMAKE_EXE_LINKER_FLAGS="-L/usr/local/lib -static -static-libgcc -static-libstdc++"
cmake --build "$sdk_test_dir/consumer"
"$sdk_test_dir/consumer/simrv-package-consumer"
rm -rf "$sdk_test_dir"
build/rv64-musl-release/simrv --version >/dev/null
build/rv64-musl-release/simrv --isa-info >/dev/null
build/rv64-musl-release/simrv --license >/dev/null

#!/usr/bin/env bash
# Build Espressif's QEMU with the esKema ESP32 GPIO patch.
#
#   tools/build_qemu_esp32.sh            # clone, patch, build, install
#   JOBS=8 tools/build_qemu_esp32.sh
#
# Installs to third_party/qemu-esp32/{bin,share/qemu}, where the ESP32 lab looks first.
# Needs: git, python3, ninja, a C compiler, pkg-config, glib2, pixman, libgcrypt, libslirp
#   Debian/Ubuntu: sudo apt install git python3-venv ninja-build build-essential pkg-config \
#                    libglib2.0-dev libpixman-1-dev libgcrypt20-dev libslirp-dev
#   Fedora:        sudo dnf install git python3 ninja-build gcc pkgconf glib2-devel \
#                    pixman-devel libgcrypt-devel libslirp-devel
#   Arch:          sudo pacman -S git python ninja base-devel glib2 pixman libgcrypt libslirp
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(dirname "$HERE")"
PATCH="$HERE/qemu-esp32-gpio.patch"
WORK="${WORK:-$ROOT/third_party/qemu-esp32-src}"
PREFIX="$ROOT/third_party/qemu-esp32"
REPO="${QEMU_REPO:-https://github.com/espressif/qemu.git}"
# the commit the patch was made against (esp-develop branch)
REV="${QEMU_REV:-093b0c343e5457f16ead57d89cf2a75361cf3acf}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

if [ ! -d "$WORK/.git" ]; then
    git clone --filter=blob:none --branch esp-develop "$REPO" "$WORK"
fi
cd "$WORK"
git fetch --quiet origin "$REV" 2>/dev/null || true
git checkout --quiet --force "$REV"
git checkout --quiet -- .                                   # undo an earlier patch run
git apply --whitespace=nowarn "$PATCH"
echo "patch applied"

mkdir -p build && cd build
if [ ! -f build.ninja ]; then
    ../configure --target-list=xtensa-softmmu --prefix="$PREFIX" \
        --enable-gcrypt --enable-slirp --disable-werror --disable-docs --disable-user \
        --disable-capstone --disable-vnc --disable-sdl --disable-gtk
fi
make -j"$JOBS" qemu-system-xtensa

mkdir -p "$PREFIX/bin" "$PREFIX/share/qemu"
cp qemu-system-xtensa "$PREFIX/bin/"
cp ../pc-bios/esp32-v3-rom.bin ../pc-bios/esp32-v3-rom-app.bin "$PREFIX/share/qemu/"
echo "installed $PREFIX/bin/qemu-system-xtensa"
"$PREFIX/bin/qemu-system-xtensa" -machine help | grep -q esp32 && echo "ESP32 machine OK"

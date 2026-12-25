#!/usr/bin/env bash
# Compile-and-link check of the GAME target (ascension/CMakeLists.txt: the
# boot harness, the title's host code, the runtime) without any game files.
#
# The PPU lift is the ps3kit boot-smoke title's synthetic one, and the patch
# table is an empty stand-in, both made inside the build tree. What this
# proves: everything of the port that is NOT generated from the EBOOT builds
# for the target. It does not run the game.
#
#   tools/check-game-host.sh <build-dir> [extra cmake args...]
#
# Desktop arm64 under qemu:  ... -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake
# Android:  ... -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
#               -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
B="${1:?usage: $0 <build-dir> [cmake args...]}"; shift
mkdir -p "$B"; B="$(cd "$B" && pwd)"
KIT="$REPO/ps3kit"

# 1. The smoke title's lift: ppu_recomp.h from ppu_lifter.py's own preamble.
FAKE="$B/fake-lift"
mkdir -p "$FAKE"
python3 "$KIT/tools/make_smoke_elf.py" --out "$FAKE/smoke.elf" --header "$FAKE/ppu_recomp.h" >/dev/null
cp "$KIT/runtime/ppu/tests/smoke/smoke_recomp.c" "$FAKE/"
# 2. An empty patch table (tools/rpcs3_patch.py runtime writes the real one).
cat > "$FAKE/ascension_patch_table.inc" <<'INC'
/* Stand-in for tools/check-game-host.sh: no patches. */
#define ASCENSION_PATCH_ELF "PPU-none"
static const unsigned char k_patch_bytes[] = { 0 };
static const ascension_patch_write k_patch_writes[] = { { 0u, 0u, 0u, 0u } };
static const ascension_patch k_patches[] = {
    { "(none)", "PPU", 0, 0u, 0u, "", "", "" },
};
INC

# 3. The few lifted functions the title's host code calls by name
#    (host/ascension_vram_guard.cpp and friends), as empty stand-ins, and the
#    trampoline pointer the real lift's source declares.
FUNCS="$(grep -ohE '\bfunc_[0-9A-F]{8}\b' "$REPO/ascension/host"/*.cpp "$REPO/ascension/host/spu"/*.c | sort -u)"
{
    echo '/* tools/check-game-host.sh: names the real lift provides. */'
    echo '#ifdef __cplusplus'
    echo 'extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);'
    for f in $FUNCS; do echo "void $f(ppu_context* ctx);"; done
    echo '#endif'
} >> "$FAKE/ppu_recomp.h"
{
    echo '/* tools/check-game-host.sh: empty stand-ins for lifted functions. */'
    echo '#include "ppu_recomp.h"'
    for f in $FUNCS; do echo "void $f(ppu_context* ctx) { (void)ctx; }"; done
} > "$FAKE/check_stubs.cpp"

# 4. One empty lifted SPU image, so the SPU side of the title (host/spu/*.c,
#    the musttail dispatcher) is compiled as it is with a real lift.
mkdir -p "$B/fake-spu/check_image"
echo '/* tools/check-game-host.sh: an empty lifted SPU image. */' > "$B/fake-spu/check_image/spu_recomp.c"

cmake -S "$REPO/ascension" -B "$B/game" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DRECOMP_DIR="$FAKE" -DSPU_DIR="$B/fake-spu" "$@"
cmake --build "$B/game" --parallel
echo "game host target built:"
find "$B/game" -maxdepth 1 \( -name 'AscensionRecomp' -o -name 'libgowa.so' \) -exec ls -la {} \;

#!/usr/bin/env bash
# The Vulkan renderer checks, on Mesa's lavapipe (a CPU Vulkan driver), with
# the runtime configured as on Android: host I/O (no SDL), glslang built from
# source (PS3RECOMP_FETCH_GLSLANG), clang. Needs: clang, cmake, ninja,
# libvulkan-dev, mesa-vulkan-drivers, git (for glslang).
#
#   tools/run-vulkan-tests.sh [build-dir]        (default build/vulkan)
#
# 1. the host-owned window path (what the app's SurfaceView uses), on
#    VK_EXT_headless_surface: attach, present, detach, resize, release
# 2. ps3kit's host scenes through the Vulkan backend, fixed-function and the
#    guest's own programs (HLSL -> SPIR-V through glslang)
# 3. the boot smoke title on the Vulkan backend
#
# FETCHCONTENT_SOURCE_DIR_GLSLANG=<checkout of glslang 15.1.0> skips the clone.
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
B="${1:-$REPO/build/vulkan}"; mkdir -p "$B"; B="$(cd "$B" && pwd)"
fail=0
check() { local n="$1"; shift; if "$@" >"$B/$n.log" 2>&1; then echo "PASS $n"; else echo "FAIL $n (log: $B/$n.log)"; tail -n 20 "$B/$n.log"; fail=1; fi; }
# A host scene passes when its last line ends in OK.
scene() { local log; log="$("$@" 2>&1)" || { echo "$log" | tail -n 20; return 1; }; echo "$log" | tail -n 3; echo "$log" | tail -n 1 | grep -q ' OK$'; }

EXTRA=()
[ -n "${FETCHCONTENT_SOURCE_DIR_GLSLANG:-}" ] && EXTRA+=(-DFETCHCONTENT_SOURCE_DIR_GLSLANG="$FETCHCONTENT_SOURCE_DIR_GLSLANG")
CC=clang CXX=clang++ cmake -S "$REPO/ps3kit" -B "$B/rt" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DPS3RECOMP_RSX_VULKAN=ON -DPS3RECOMP_IO_HOST=ON -DPS3RECOMP_FETCH_GLSLANG=ON \
      -DPS3RECOMP_BUILD_TESTS=ON "${EXTRA[@]}" >"$B/configure.log" 2>&1 || { tail -n 40 "$B/configure.log"; exit 1; }
grep -q 'guest programs available' "$B/configure.log" || { echo "glslang was not built in"; exit 1; }
cmake --build "$B/rt" --target test_vk_host_window test_iso_vfs ps3recomp_host ps3recomp_boot_smoke >"$B/build.log" 2>&1 \
    || { tail -n 40 "$B/build.log"; exit 1; }

# 1. host window
check host_window "$B/rt/test_vk_host_window"
grep -q 'test_vk_host_window: OK' "$B/host_window.log" || { echo "FAIL host_window: no device (skipped)"; fail=1; }

# 2. host scenes
H="$B/rt/ps3recomp_host"
for s in "" --draw --tex --depth --quads; do
    check "scene${s:-_clear}" scene "$H" $s
done
for s in --shader --mip --rtt --depthtex --mrt --mrt-a --cube; do
    check "guest${s}" scene env PS3RECOMP_VK_GUEST_PROGRAMS=1 "$H" $s
done

# PS3RECOMP_VK_STATS: the engine's draw/drop counters (phase 4 diagnostics)
check engine_stats sh -c 'PS3RECOMP_VK_STATS=1 PS3RECOMP_VK_GUEST_PROGRAMS=1 "$0" --shader 2>&1 | grep -q "stats (last).* drawn=[1-9]"' "$H"

# the disc read straight from an ISO image (not Vulkan, but the same build)
check iso_vfs ctest --test-dir "$B/rt" -R '^iso_vfs$' --output-on-failure

# 3. boot smoke on Vulkan
python3 "$REPO/ps3kit/tools/make_smoke_elf.py" --out "$B/smoke.elf" >/dev/null
SMOKE="$(find "$B/rt" -maxdepth 2 -type f -name ps3recomp_boot_smoke | head -n1)"
check boot_smoke_vulkan "$SMOKE" "$B/smoke.elf"
check boot_smoke_vulkan_up grep -q '\[rsx\] Vulkan backend up' "$B/boot_smoke_vulkan.log"

[ "$fail" = 0 ] && echo "all Vulkan checks passed" || { echo "some Vulkan checks failed"; exit 1; }

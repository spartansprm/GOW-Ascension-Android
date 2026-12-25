#!/usr/bin/env bash
# Make the game-specific sources from YOUR OWN decrypted EBOOT.ELF -- the bash
# port of scripts/windows/prepare.ps1, step for step, for Linux / macOS / CI.
# Nothing made here may be shared: it is translated game code (it stays out
# of git, see .gitignore).
#
#   scripts/linux/prepare.sh            # everything
#   scripts/linux/prepare.sh --force    # redo the steps that are already done
#
# Settings (environment, all optional):
#   WORK_DIR    folder holding pristine/EBOOT.ELF          (default ../work)
#   PS3KIT_DIR  the runtime and translators                (default ../ps3kit)
#   PYTHON      Python 3.10+ with ps3kit/requirements.txt  (default python3)
#   LIFT_JOBS   parallel PPU lifter workers                (default: CPU count, max 16)
#
# Input: $WORK_DIR/pristine/EBOOT.ELF, the decrypted, unpatched disc EBOOT of
# God of War: Ascension BCES01741 1.00.
# Output (all generated, never committed):
#   $WORK_DIR/jobmods/jobmod_*.bin      the SPU job modules carved from the EBOOT
#   $WORK_DIR/patches/all-on.ELF        the EBOOT with every game patch applied
#   meta/patch_sites.json               the instructions the game patches change
#   meta/spu/*.elf                      the SPU programs embedded in the EBOOT
#   host/ascension_patch_table.inc      the patch switch table
#   src/recomp/                         the PPU code, translated to C++
#   src/spu/                            the SPU programs, translated to C
set -u
set -o pipefail

FORCE=0
for a in "$@"; do
    case "$a" in
        --force|-f) FORCE=1 ;;
        -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
        *) echo "unknown argument: $a" >&2; exit 2 ;;
    esac
done

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"          # ascension/
abspath() { case "$1" in /*) printf '%s\n' "$1" ;; *) printf '%s\n' "$ROOT/$1" ;; esac; }
WORK="$(abspath "${WORK_DIR:-../work}")"
KITDIR="$(abspath "${PS3KIT_DIR:-../ps3kit}")"
PY="${PYTHON:-python3}"
NCPU="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
JOBS="${LIFT_JOBS:-$(( NCPU > 16 ? 16 : NCPU ))}"

KIT="$KITDIR/tools"
TOOLS="$ROOT/tools"
META="$ROOT/meta"
RECOMP="$ROOT/src/recomp"
SPU="$ROOT/src/spu"
LOGS="$ROOT/build/logs"
PRISTINE="$WORK/pristine/EBOOT.ELF"
PATCHDIR="$WORK/patches"
ALLON="$PATCHDIR/all-on.ELF"
SITES="$META/patch_sites.json"
TABLE="$ROOT/host/ascension_patch_table.inc"
mkdir -p "$LOGS" "$PATCHDIR" "$META/spu"

hash_of() {   # hash_of <md5|sha1> <file>, upper-case like PowerShell's Get-FileHash
    local h
    if [ "$1" = md5 ]; then
        h="$( (md5sum "$2" 2>/dev/null || md5 -r "$2") | cut -d' ' -f1)"
    else
        h="$( (sha1sum "$2" 2>/dev/null || shasum -a 1 "$2") | cut -d' ' -f1)"
    fi
    printf '%s\n' "$h" | tr 'a-f' 'A-F'
}

# step <name> <log> <command...>: run, log everything, stop on failure.
step() {
    local name="$1" log="$2"; shift 2
    echo "== $name (log: $log)"
    local t0=$SECONDS
    local rc=0
    "$@" >"$log" 2>&1 || rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "FAILED: $name (exit $rc). Last lines of $log:"
        tail -n 15 "$log"
        exit 1
    fi
    local dt=$(( SECONDS - t0 ))
    printf '   done in %02d:%02d\n' $(( dt / 60 )) $(( dt % 60 ))
}

if [ ! -f "$PRISTINE" ]; then
    echo "missing $PRISTINE"
    echo "Decrypt your own disc's PS3_GAME/USRDIR/EBOOT.BIN to EBOOT.ELF (RPCS3: Utilities > Decrypt PS3 Binaries,"
    echo "or tools/decrypt_self.py with your own key file) and put it there."
    exit 1
fi
if ! "$PY" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)' 2>/dev/null; then
    echo "$PY is not Python 3.10 or newer"; exit 1
fi
MD5="$(hash_of md5 "$PRISTINE")"
echo "EBOOT.ELF md5 $MD5"

# 1. The SPU job modules (carved by their layout; the names are the SHA-1 of the bytes).
JM="$WORK/jobmods"
MARK="$JM/jobmod_7868e9b847d1_e6D98.bin"
if [ "$FORCE" = 1 ] || [ ! -f "$MARK" ]; then
    step "carve the SPU job modules" "$LOGS/prepare-jobmods.log" \
        "$PY" -I "$TOOLS/jobmods_carve.py" "$PRISTINE" "$TOOLS/jobmods_extra_funcs.json" "$JM" trailer+0 --write
    if [ ! -f "$MARK" ]; then
        echo "the job modules do not match the known 1.00 disc EBOOT (is it BCES01741 1.00, decrypted?)"; exit 1
    fi
fi

# 2. The game patches as run-time switches: the table of patch bytes, the patch
#    sites the PPU lift translates both ways and the all-patches-on EBOOT the SPU
#    programs are compared with. RPCS3's own patch.yml is used too if you put a
#    copy at $WORK_DIR/patches/patch.yml (optional; nothing is downloaded).
PATCH_FILES=("$ROOT/patches-rpcs3/ascension-1.00.yml")
[ -f "$PATCHDIR/patch.yml" ] && PATCH_FILES=("$PATCHDIR/patch.yml" "${PATCH_FILES[@]}")
step "patch table" "$LOGS/prepare-patches.log" \
    "$PY" -I "$TOOLS/rpcs3_patch.py" runtime --elf "$PRISTINE" --table "$TABLE" --sites "$SITES" \
        --out "$ALLON" --patches "${PATCH_FILES[@]}"

# 3. The PPU code -> src/recomp, then the post-lift hooks (as apply-patches.ps1).
post_lift_hooks() {
    "$PY" "$TOOLS/vram_guard_patch.py" "$RECOMP" &&
    "$PY" "$TOOLS/vram_plan_patch.py" apply "$RECOMP" &&
    "$PY" "$TOOLS/zprepass_patch.py" "$RECOMP" &&
    "$PY" "$TOOLS/texstream_patch.py" "$RECOMP" &&
    "$PY" "$TOOLS/gamelog_patch.py" "$RECOMP" &&
    "$PY" -I "$TOOLS/mksrc.py" "$RECOMP"   # online: SSL off / TSS plain (switched) + 2 NULL guards
}
if [ "$FORCE" = 1 ] || [ ! -f "$RECOMP/ppu_recomp.h" ]; then
    step "translate the PPU code" "$LOGS/prepare-ppu.log" \
        "$PY" "$KIT/ppu_lifter.py" "$PRISTINE" --functions "$META/functions.json" \
            --hle-stubs "$META/EBOOT.imports.json" --toc 0x81EF60 --code-end 0x62C4CC \
            --chunk-lines 150000 -j "$JOBS" --patch-sites "$SITES" -o "$RECOMP"
    step "post-lift hooks" "$LOGS/prepare-hooks.log" post_lift_hooks
    printf 'runtime:%s:%s' "$MD5" "$(hash_of sha1 "$SITES")" > "$RECOMP/.lifted-from"
fi

# 4. The SPU programs embedded in the EBOOT -> meta/spu (as the patches leave
#    them, plus the original of each one a patch changes: spu_xorig_*), and the
#    Wws policy module, which the EBOOT carries as raw SPU code.
TMP="$(mktemp -d "${TMPDIR:-/tmp}/ascension-prep.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/allon" "$TMP/orig"
extract_spu() {
    "$PY" "$KIT/extract_spu_images.py" "$ALLON" -o "$TMP/allon" &&
    "$PY" "$KIT/extract_spu_images.py" "$PRISTINE" -o "$TMP/orig" &&
    "$PY" "$TOOLS/extract_spu_pm.py" "$PRISTINE" "$META/spu/spu_wws_pm_at_0077CA80.elf" \
        --address 0x77CA80 --size 12288 --fnv 0xC8D774963A96DCF2
}
step "extract the SPU programs" "$LOGS/prepare-spu-extract.log" extract_spu
shopt -s nullglob
for f in "$TMP/allon"/*.elf; do
    name="$(basename "$f")"
    cp -f "$f" "$META/spu/$name"
    o="$TMP/orig/$name"
    if [ -f "$o" ] && ! cmp -s "$o" "$f"; then
        cp -f "$o" "$META/spu/spu_xorig_${name:4}"
    fi
done
spu_elves=("$META/spu"/*.elf)
echo "   ${#spu_elves[@]} SPU programs in meta/spu"

# 5. The SPU programs -> src/spu (register-local form, as relift-spu.ps1).
if [ "$FORCE" = 1 ] || [ ! -f "$SPU/spu_workloads.c" ]; then
    mkdir -p "$SPU"
    export SPU_LIFT_XREGS=1
    LIFT_JOBMODS_MERGE=1 step "translate the SPU job modules" "$LOGS/prepare-spu-jobmods.log" \
        "$PY" "$KIT/lift_jobmods.py" --jobmods "$JM" --out "$SPU" --register "$SPU/jobmods_register.c" \
            --symbol-prefix ascension --extra-funcs-json "$TOOLS/jobmods_extra_funcs.json"
    step "translate the SPU code fragments" "$LOGS/prepare-spu-fragments.log" \
        "$PY" "$KIT/lift_spu_pic.py" --elf "$PRISTINE" --fragments "$TOOLS/job_fragments.json" \
            --out "$SPU" --register "$SPU/pic_register.c" --symbol-prefix ascension
    step "translate the SPU programs" "$LOGS/prepare-spu-images.log" \
        "$PY" "$KIT/build_spu_workloads.py" --images "$META/spu" --lifted "$SPU" \
            --out "$SPU/spu_workloads.c" --register-fn ascension_spu_register_all --constructor \
            --title ascension --relift --extra-funcs "spu_wws_pm_at_0077CA80=0xA2C,0xA68,0x3368,0x3378"
    unset SPU_LIFT_XREGS
fi
echo "prepared. Next: the Android build (android/README.md) or a desktop CMake build."

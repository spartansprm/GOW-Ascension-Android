# GoW Ascension Recomp — Android port

This repository is an Android/arm64 port of
[GoW-Ascension-Recomp](https://github.com/bc160201983/GoW-Ascension-Recomp),
a static recompilation of the PS3 game (code and runtime MIT, see `licenses/`
and `upstream/`).

**No game data or game code is in this repository, and none must ever be
added.** To get the game code, you translate your own decrypted EBOOT.
That output (`ascension/src/`, `ascension/meta/spu/`, and the rest listed in
`.gitignore`) stays out of git.

## Status

| Phase | Content | Status |
|---|---|---|
| 1 | Code generation on Linux/CI (`ascension/scripts/linux/prepare.sh`) | done |
| 2 | Headless ARM64 runtime (null renderer), bionic, host I/O, launcher app | done |
| 3 | Vulkan renderer on Android (host window, guest shaders via glslang) | done, verified on a Galaxy A54 |
| 4 | `rsx_live_draw` port (D3D12 → Vulkan/Mali) | in progress |
| 5 | Touch, AAudio, video, launcher UI | pending (the pad/audio API is in place) |
| 6 | Optimisation | pending |

With phases 1–3 the game boots with the Vulkan renderer in a
full-screen window. Don't expect a correct picture of the game yet. The
generic renderer runs its shaders, but the game was tuned for the
D3D12-specific engine (`rsx_live_draw`), which is phase 4.

## What phase 3 adds

- `rsx_vulkan_backend.c` on Android:
  - loads `libvulkan.so` at run time;
  - no SDL;
  - presents into a window **owned by the app**
    (`ps3kit/include/ps3emu/host_video.h`). The app attaches the window,
    resizes it or takes it away (home button, screen off) whenever it
    likes; the renderer follows at each present and releases the window
    when it no longer uses it, as `surfaceDestroyed` requires;
  - keeps the 16:9 picture with black bars.
- Guest programs (HLSL → SPIR-V) with **glslang 15.1.0 built from source**
  (`PS3RECOMP_FETCH_GLSLANG`, on by default on Android).
- The boot harness picks Vulkan and falls back to the null backend if
  Vulkan doesn't come up (`PS3_RSX_BACKEND=null` forces null).
- App:
  - `GameActivity` (process `:runtime`, landscape, full screen) with a
    `SurfaceView` and a frame/fps counter;
  - the "Vulkan renderer test" button: ps3kit's `--shader` scene drawn on
    the phone's GPU with guest programs;
  - "Boot game (Vulkan window)".
- Upstream bug fixed: with clang -O2, AVX2 detection (`cpuid`) overwrote a
  register and every draw of the draw engine crashed. This only affected
  x86.

## What phase 2 changes in the runtime

- POSIX/arm64 build of `ps3kit`: Win32 shims, NEON paths for SPU
  lock-line copies, portable timer (`CNTVCT_EL0`), and stubs of the D3D12
  renderer.
- `getcontext`/`makecontext`/`swapcontext` for arm64, which bionic lacks
  (`ps3kit/runtime/platform/ps3_ucontext*`).
- Android specifics:
  - affinity via `sched_setaffinity`
  - guest-pointer trap disabled (ART uses the low 4 GB; re-enable it with
    `PS3_GUEST_PTR_TRAP=1`)
  - 16 KB pages
- `PS3RECOMP_IO_HOST` (forced on in Android builds): pad and audio are fed by
  the app (`ps3kit/include/ps3emu/host_io_feed.h`), with no SDL.
- Library mode: the game is `libgowa.so`, and its `main` is exported as
  `gowa_boot_main`. The app loads it with `dlopen` on a thread with a 64 MB
  stack, in a separate process (`:runtime`).
- The x86 SPU float mode (MXCSR) is not needed on ARM: the NEON helpers
  emulate the truncation in software. `test_spu_float_neon` checks this bit
  for bit.

## Checks without the game

```sh
tools/run-arm64-tests.sh            # x86-64 Linux host: clang, gcc-aarch64-linux-gnu, qemu-user
tools/run-vulkan-tests.sh           # Vulkan on lavapipe: mesa-vulkan-drivers, libvulkan-dev
```

`run-vulkan-tests.sh` checks the host-window path
(`VK_EXT_headless_surface`), the scenes with and without guest programs,
and the boot on Vulkan, all with the Android configuration (no SDL, glslang
built from source).

The script builds and runs under qemu:

- the boot smoke title
- `sync_stress` and `fiber_switch`
- the four SPU NEON tests
- the game target on a synthetic lift (`tools/check-game-host.sh`)
- the app launcher path (`dlopen` + `gowa_boot_main`)

The `CI` workflow runs the same checks, then builds `libgowa.so` with the
NDK and the self-test APK.

## Building the game (your own EBOOT)

1. Decrypt your own disc's `PS3_GAME/USRDIR/EBOOT.BIN` (BCES01741 1.00) to
   `EBOOT.ELF`.
2. Locally: put it in `work/pristine/EBOOT.ELF` and run
   `ascension/scripts/linux/prepare.sh` (Python ≥ 3.10 with
   `ps3kit/requirements.txt`). Then run
   `cmake -S ascension` with the NDK toolchain, and
   `cd android && ./gradlew -PgowaGameDir=<directory containing libgowa.so> assembleDebug`.
3. In CI (**private repository only**): upload `EBOOT.ELF.zip` as an asset
   of a release with the tag `private-inputs`, then run the
   `Game build` workflow by hand.

## On the phone

1. Install the APK.
2. Copy your disc to
   `Android/data/org.gowaport.android/files/disc/` so that
   `disc/PS3_GAME/USRDIR/EBOOT.ELF` exists.
3. Open the app:
   - "Runtime self-test" runs the synthetic title, with no image.
   - "Vulkan renderer test (8 s)" draws a test scene on the GPU. The log
     should end in `draws through guest programs: 1 OK`.
   - "Boot game (Vulkan window)" starts the game with the renderer.
   - "Boot game (headless, log only)" starts it with no image.
4. Logs are written to `Android/data/org.gowaport.android/files/logs/`.

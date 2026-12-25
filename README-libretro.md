# PearPC libretro core

A libretro core for [PearPC](https://github.com/sebastianbiallas/pearpc), the PowerPC
Macintosh emulator. This tree is upstream PearPC plus:

| Path | What |
|---|---|
| `src/libretro/libretro.cc` | libretro API; runs PearPC's `main()` on a worker thread |
| `src/libretro/lr_bridge.h` | frontend-thread <-> PearPC bridge |
| `src/libretro/lr_exit.h` | force-included; redirects `exit()`/`_exit()` to `lr_exit()` |
| `src/system/ui/libretro/syslibretro.cc` | new UI backend: framebuffer, keyboard, mouse |
| `src/libretro/config.h` | hand-written config.h (no autotools needed) |
| `src/libretro/libretro.h` | from libretro-common |
| `Makefile.libretro` | builds `pearpc_libretro.so` |
| `pearpc_libretro.info` | core info file for RetroArch |
| `src/main.cc` | `main()` -> `pearpc_main()` under `__LIBRETRO__`, no signal handlers, `execinfo.h` only on non-Windows |
| `src/system/osapi/win32/*`, `src/tools/snprintf.cc` | small 64-bit / case-sensitivity / C++11 fixes so the Win32 layer builds with MinGW-w64 |
| `src/cpu/cpu_generic/ppc_mmu.cc` | `ppc_read_effective_byte` made non-inline (undefined symbol otherwise) |

## Build

Needs g++, make, flex, bison.

Linux (x86-64):

    make -f Makefile.libretro -j$(nproc)            # -> pearpc_libretro.so

Windows (cross-compiled with MinGW-w64, `g++-mingw-w64-x86-64-posix`):

    make -f Makefile.libretro platform=win -j$(nproc)   # -> pearpc_libretro.dll

Build notes:

* Verified with GCC 13, 14 and 16 (Linux native, and MinGW-w64 cross builds), with GCC 14-style hard
  errors (`-Werror=incompatible-pointer-types` etc.) enabled. C is built as `-std=gnu11`, C++ as `-std=gnu++11`.
* Native MSYS2 build: `make -f Makefile.libretro platform=win CC=gcc CXX=g++` (install `make flex bison`).
  `-lwinpthread` is linked explicitly, so both posix- and win32-thread MinGW toolchains work.

The DLL is statically linked against the C++ runtime and imports only system DLLs
(KERNEL32, USER32, ADVAPI32, WINMM, msvcrt). It is for 64-bit RetroArch.

Copy the core to RetroArch's `cores/` folder (`pearpc_libretro.so` / `.dll`) and
`pearpc_libretro.info` to `info/`.

## Use

Load a PearPC config file as content. Paths inside it (disk images, `video.x`, `nvram`)
are resolved relative to the directory of the `.cfg`, so keep `video.x` next to it.
You supply the guest OS media yourself (e.g. `ppccfg.test` + Mandrake Linux PPC 9.1 CD1).

* Keyboard: enable Game Focus mode (Scroll Lock) so hotkeys don't swallow keys.
  Keys map to ADB the same way as PearPC's SDL build. F12 toggles mouse grab (starts grabbed).
* Mouse: RetroArch's relative mouse device.
* Video: XRGB8888; guest mode changes are reported via SET_GEOMETRY (max 2560x1600).
* Audio: PearPC emulates no sound hardware; the core outputs silence to keep the clock fed.

## Status / limitations

Tested (Linux `.so` natively, Windows `.dll` under Wine 9 -- not on real Windows): core loads in a host harness, PearPC boots into its Open Firmware boot menu, the
framebuffer renders correctly, keyboard input reaches the guest (ESC aborts the menu), and
unloading doesn't hang. **Not tested:** booting a full guest OS (no install media available
in the build environment), mouse input in a running guest, RetroArch itself.

* **Generic interpreter CPU only.** The x86-64 JIT needs a non-PIE executable (`call rel32`
  into a `MAP_32BIT` cache), which a shared library can't provide without extra work; the
  AArch64 JIT is written around macOS (`MAP_JIT`). Expect it to be slow.
* The Windows build has not been run on real Windows or inside RetroArch.
* PearPC's TAP-Windows network code compiles but is untested.
* No savestates, no reset (reload the content), no networking setup, no audio.
* PearPC's `exit()`/`_exit()` calls (bad config, missing disk image, fatal CPU errors) are redirected
  (`src/libretro/lr_exit.h`) so they only stop the emulation: the core shows a message, keeps the last
  frame on screen and leaves it to you to close the content. Genuine crashes (segfaults, `abort()`)
  can't be caught and still take the frontend down.
* Closing and reopening content in one session isn't supported (PearPC has global state);
  restart RetroArch.
* GPLv2, same as PearPC.

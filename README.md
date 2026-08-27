# InfoNES on a ZKTeco SpeedFace V4L

An NES emulator running on the same face-recognition access-control
terminal as the
[zkteco-speedface-v4l-doom](https://github.com/S7ruc7ureV01d/zkteco-speedface-v4l-doom)
project (Hisilicon Hi3516DV300/Hi3516CV500, ARMv7, kernel 4.9.37).
This reuses essentially all of that project's infrastructure: the
musl static toolchain, the `hifb` framebuffer driver quirks, the
touchscreen input handling, and the glibc-companion-process pattern
for real hardware audio. InfoNES was picked specifically for its
negligible CPU requirements on this modest single/dual-core Cortex-A7
- unlike a SNES/PS1-class emulator, the whole NES core plus a 60fps
render/audio pipeline runs comfortably here.

This is a fork of
[jay-kumogata/InfoNES](https://github.com/jay-kumogata/InfoNES) with
a new platform driver layer (`src/zkt/InfoNES_System_ZKT.cpp`) -
InfoNES's core CPU/PPU/APU emulation (`InfoNES.cpp`,
`InfoNES_Mapper.cpp`, `InfoNES_pAPU.cpp`, `K6502.cpp`) is untouched
upstream code; only the "system" layer (video/input/sound/ROM
loading) that every InfoNES port implements from scratch is new here,
following the same shape as its existing SDL/Linux/GBA ports.

## What had to be written

InfoNES's platform interface (`src/InfoNES_System.h`) is small:
`ReadRom`, `LoadFrame`, `PadState`, three `Sound*` calls, plus a
couple of trivial memcpy/memset/debug-print hooks. `src/zkt/InfoNES_System_ZKT.cpp`
implements all of it:

- **Video** - `InfoNES_LoadFrame()` takes InfoNES's 256x240 `WorkFrame`
  buffer (already-resolved RGB565 pixels, not palette indices) and
  rotates/scales it into the panel's 480x800 portrait framebuffer,
  reusing the exact same transform (and the same `hifb`
  GET-only-never-SET rule, full-buffer-write-from-offset-0 rule, and
  bpp-agnostic fallback) worked out for fbDOOM's `i_video_fbdev.c`.
  It also does the frame-rate pacing here (~60fps via
  `clock_gettime`/`nanosleep`) since this is the one place in
  InfoNES's HSync loop called exactly once per rendered frame -
  without it the emulation would just spin the CPU rendering as fast
  as the CPU core allows.
- **Input** - `touch_init()`/`touch_poll()` are near-verbatim from
  fbDOOM's `i_input_tty.c`: the goodix-ts touchscreen is found by
  device *name* (not a hardcoded `/dev/input/eventN` path, which
  isn't stable across reboots), read directly via evdev MT protocol
  B. The touch surface is split into a left-half virtual D-pad
  (angle-based around its own local center - up/down/left/right by
  whichever axis the touch point is furthest from center on) and a
  right-half A/B zone. A narrow top-middle strip (same geometry
  fbDOOM used for its menu-confirm zone) is Select. The physical
  touch-on-glass ring button - the same discrete key code fbDOOM
  bound to "use" - is Start here.
- **Sound** - `nessound_helper` (built the same device-glibc-sysroot
  way as fbDOOM's `doomsound_helper`, see that project's
  `docs/AUDIO_INTEGRATION.md` for why this split exists at all:
  InfoNES is a static musl binary, the Hisilicon `HI_MPI_AO` audio
  API is a glibc shared library, and a static musl process can't link
  a glibc `.so`). Unlike DOOM's discrete per-effect trigger protocol,
  InfoNES already mixes its 5 APU channels into one continuous 8-bit
  PCM stream internally, so this is much simpler: `InfoNES_SoundOutput`
  just pipes that stream raw to the helper's stdin, and the helper
  resamples it (linear interpolation, same technique as
  `doomsound_helper`) from InfoNES's APU rate down to whatever
  `HI_MPI_AO_GetPubAttr` reports (fixed at 8000Hz on this hardware)
  through a ring buffer, decoupling InfoNES's write pace from the AO
  frame pace.
- **ROM loading / SRAM** - plain `fopen`/`fread` iNES header parsing,
  same as InfoNES's reference SDL port. Battery-save persistence
  (`.srm` files) isn't wired up yet.

## Building

Same musl static toolchain as fbDOOM - no runtime dependency on the
device's glibc 2.24, sidesteps the "FATAL: kernel too old" exec check
its 4.9.37 kernel does against modern glibc cross-toolchains:

```sh
curl -LO https://musl.cc/armv7l-linux-musleabihf-cross.tgz
tar xf armv7l-linux-musleabihf-cross.tgz

make CROSS_COMPILE=$PWD/armv7l-linux-musleabihf-cross/bin/armv7l-linux-musleabihf- \
     LDFLAGS="-static -Wl,-s,--gc-sections"

readelf -l infones | grep INTERP   # should print nothing - confirms static
```

`nessound_helper` isn't built by this Makefile - it's built the
device-glibc-sysroot way, identically to fbDOOM's `research/` tools
(see that project's `research/README.md` for the exact toolchain
reconstruction and build commands):

```sh
clang -target armv7-linux-gnueabihf -mfpu=neon -mfloat-abi=hard \
      -O2 -fno-builtin -fno-stack-protector -c research/nessound_helper.c -o nessound_helper.o

ld.lld -EL -X --hash-style=gnu --build-id --eh-frame-hdr -m armelf_linux_eabi -pie \
       -dynamic-linker /lib/ld-linux.so.3 \
       -L sysroot/lib -rpath-link sysroot/lib -rpath /mnt/mtdblock/lib \
       _start.o nessound_helper.o "<musl-toolchain>/lib/gcc/armv7l-linux-musleabihf/11.2.1/libgcc.a" \
       -o nessound_helper --no-as-needed -lc -lhimpp -lpthread
```

Sanity-check both binaries under QEMU before touching real hardware
(same caveat as fbDOOM's research tools - `HI_MPI_AO_GetPubAttr` will
fail under emulation since there's no real MPP driver, but a clean
error instead of a segfault confirms the struct layouts are right):

```sh
qemu-arm ./infones somerom.nes
QEMU_LD_PREFIX=sysroot qemu-arm -L sysroot -E LD_LIBRARY_PATH=/lib ./nessound_helper 22050
```

## Deploying

```sh
ssh -p 3718 zkteco@<device-ip> "cat > /tmp/infones" < infones
ssh -p 3718 zkteco@<device-ip> "cat > /tmp/nessound_helper" < nessound_helper
ssh -p 3718 zkteco@<device-ip> "mkdir -p /root/nes && mv /tmp/infones /tmp/nessound_helper /root/nes/ && chmod +x /root/nes/infones /root/nes/nessound_helper"
scp -O -p 3718 deploy/play_stop.sh deploy/resume.sh zkteco@<device-ip>:/root/nes/
scp -O -p 3718 yourgame.nes zkteco@<device-ip>:/root/nes/
```

**A ROM file isn't included** - unlike fbDOOM's freely-distributable
shareware `doom1.wad`, there's no equivalent universally-legal NES
ROM. Supply your own (homebrew/public-domain titles work fine, or
back up a cartridge you own).

Then, as root (`su`):

```sh
cd /root/nes && ./play_stop.sh yourgame.nes
```

This freezes the stock app and launches InfoNES. **The device will
hard-reboot on its own after roughly 55-60 seconds** (unresolved
watchdog behavior, see the fbDOOM project's `docs/WATCHDOG_AUDIT.md`)
- run `resume.sh` (and quit InfoNES) before that window closes if you
want your session back instead of a reboot.

## Controls

- Touch, left half of the screen: virtual D-pad, angle-based around
  its own center (whichever direction - up/down/left/right - the
  touch point is furthest from center on wins).
- Touch, right half of the screen: B (left side) / A (right side).
- Touch, narrow strip along the top-middle edge: Select.
- The device's physical touch-on-glass ring button: Start.

No on-screen labels yet (unlike fbDOOM's icon-labeled corners) -
the zone boundaries are large and forgiving enough to find by feel,
but a labeled overlay would help newcomers and is a natural follow-up.

## Known limitations

- The ~55-60 second reboot, see above.
- Single-touch only - the D-pad and A/B zones latch one active touch
  at a time (same simplification fbDOOM's quadrant controls use), so
  diagonal movement works (it's angle-based) but pressing a direction
  and a face button simultaneously doesn't. The goodix touch
  controller does support real multi-touch (protocol B slots); a
  future version could track two independent slots to fix this.
- No SRAM/battery-save persistence - games that save progress to
  cartridge SRAM (e.g. many RPGs) won't retain it across sessions.
- No on-screen touch zone labels.
- Mappers are whatever upstream InfoNES supports (`src/mapper/`,
  ~130 mapper implementations) - not all NES games use a supported
  mapper.

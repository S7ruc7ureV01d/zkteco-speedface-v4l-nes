# InfoNES on a ZKTeco SpeedFace V4L

![Super Mario Bros' title screen running on the SpeedFace V4L's own display](docs/images/nes-running.jpg)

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
render pipeline runs comfortably here.

This is a fork of
[jay-kumogata/InfoNES](https://github.com/jay-kumogata/InfoNES) with
a new platform driver layer (`src/zkt/InfoNES_System_ZKT.cpp`) -
InfoNES's core CPU/PPU/APU emulation (`InfoNES.cpp`,
`InfoNES_Mapper.cpp`, `InfoNES_pAPU.cpp`, `K6502.cpp`) is untouched
upstream code; only the "system" layer (video/input/sound/ROM
loading) that every InfoNES port implements from scratch is new here,
following the same shape as its existing SDL/Linux/GBA ports.

## Docs

- [`docs/TOUCH_CONTROLS.md`](docs/TOUCH_CONTROLS.md) - the touch
  zone layout, and why holding two inputs at once (e.g. a D-pad
  direction + a jump button) isn't possible on this specific
  hardware, confirmed by testing rather than assumed.
- [`research/README.md`](research/README.md) - how `nessound_helper`
  is built without a matching vendor cross-toolchain (same technique
  the sibling fbDOOM project's `research/` tools use).

## What had to be written

InfoNES's platform interface (`src/InfoNES_System.h`) is small:
`ReadRom`, `LoadFrame`, `PadState`, three `Sound*` calls, plus a
couple of trivial memcpy/memset/debug-print hooks.
`src/zkt/InfoNES_System_ZKT.cpp` implements all of it:

- **Video** - `InfoNES_LoadFrame()` takes InfoNES's 256x240 `WorkFrame`
  buffer (already-resolved RGB565 pixels, not palette indices) and
  rotates/scales it into the panel's 480x800 portrait framebuffer,
  reusing the exact same transform (and the same `hifb`
  GET-only-never-SET rule, full-buffer-write-from-offset-0 rule, and
  bpp-agnostic fallback) worked out for fbDOOM's `i_video_fbdev.c`.
  It also does frame-rate pacing here (~60fps via
  `clock_gettime`/`nanosleep`) since this is the one place in
  InfoNES's HSync loop called exactly once per rendered frame -
  without it the emulation would just spin the CPU rendering as fast
  as the CPU core allows.
- **Input** - the goodix-ts touchscreen is found by device *name*
  (not a hardcoded `/dev/input/eventN` path, which isn't stable
  across reboots), same as fbDOOM's `i_input_tty.c`. See
  [`docs/TOUCH_CONTROLS.md`](docs/TOUCH_CONTROLS.md) for the zone
  layout and why no two inputs can be held simultaneously on this
  hardware. A USB-keyboard input path was also tried
  (`/dev/tty0` + `K_MEDIUMRAW`, same raw-scancode technique fbDOOM
  uses) and pulled after it correlated with the device
  hanging/rebooting when launched over SSH with no attached physical
  console session - touch and the physical ring button are the only
  supported inputs.
- **Sound** - **currently broken, not working.** A companion process
  (`nessound_helper`, built the same device-glibc-sysroot way as
  fbDOOM's `doomsound_helper` - see that project's
  `docs/AUDIO_INTEGRATION.md` for why this split exists at all)
  streams InfoNES's mixed APU output to the Hisilicon `HI_MPI_AO`
  audio API. It starts up and runs without crashing, but what comes
  out of the speaker doesn't sound right (a resampler desync bug that
  caused a repeating-beep artifact was found and fixed, but audio
  still isn't correct after that fix) - needs more investigation
  before it's usable. `nessound_helper` still gets deployed and
  launched since `infones` `exec`s it at startup, but don't expect
  working sound yet.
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

## Deploying

Prebuilt binaries are available on the
[Releases](../../releases) page if you'd rather not build from
source - download the tarball, extract it, and skip to the `scp`
step below.

```sh
ssh -p 3718 zkteco@<device-ip> "cat > /tmp/infones" < infones
ssh -p 3718 zkteco@<device-ip> "cat > /tmp/nessound_helper" < nessound_helper
ssh -p 3718 zkteco@<device-ip> "mkdir -p /root/nes && mv /tmp/infones /tmp/nessound_helper /root/nes/ && chmod +x /root/nes/infones /root/nes/nessound_helper"
scp -O -p 3718 deploy/play_stop.sh deploy/resume.sh deploy/play_overlay.sh zkteco@<device-ip>:/root/nes/
scp -O -p 3718 yourgame.nes zkteco@<device-ip>:/root/nes/
```

(This device's dropbear has no `sftp-server`, so plain `scp` may not
work either - the `cat >` redirect trick above works everywhere.)

**A ROM file isn't included** - unlike fbDOOM's freely-distributable
shareware `doom1.wad`, there's no equivalent universally-legal NES
ROM. Supply your own (homebrew/public-domain titles work fine, or
back up a cartridge you own).

Then, as root (`su`):

```sh
cd /root/nes && ./play_stop.sh yourgame.nes
```

This freezes the stock app (preserving its display configuration) and
launches InfoNES. **The device will hard-reboot on its own after roughly
55-60 seconds** - see the fbDOOM project's `docs/WATCHDOG_AUDIT.md`
for why this couldn't be fixed. Run `resume.sh` (and quit InfoNES)
before that window closes if you want your session back instead of a
reboot.

Note: this device's SSH server (dropbear) has been observed to kill
background child processes when a session disconnects. If you're
scripting a bounded test run, do the freeze → launch → wait → resume
sequence inside a *single* SSH command invocation rather than across
several separate connections, so `resume.sh` always runs even if
something goes wrong.

### Avoiding the reboot entirely: keep the stock app running

The 55-60 second reboot is specifically tied to the stock app being
*frozen* (SIGSTOP'd) - if it's left running normally instead, the
watchdog never fires (see the fbDOOM project's `docs/WATCHDOG_AUDIT.md`
postscript for how this was found). InfoNES can be launched that way
too, and it'll draw directly over the live UI without disturbing it:

1. On the device's own touchscreen: **Settings → Personalize**, and
   set both **Menu Screen Timeout** and **Idle Time to Slide Show**
   to **Disabled**. Without this, the stock app will eventually blank
   the screen or start its slideshow, which fights with InfoNES's own
   framebuffer writes.
2. Navigate to any static (non-animating) screen and leave it there -
   **Settings → System Info** works well.
3. From there, launch InfoNES *without* freezing `main` - run
   `deploy/play_overlay.sh` instead of `play_stop.sh`:
   ```sh
   cd /root/nes && ./play_overlay.sh yourgame.nes
   ```
   This skips the `kill -STOP` step entirely and just execs `infones`
   directly. Since `main` is still alive and running (not stopped),
   the watchdog has nothing to complain about - no 55-60 second
   timer, no reboot, and no `resume.sh` needed afterward.

This is the better option for actually playing rather than a quick
test; `play_stop.sh`/`resume.sh` are still fine for short sessions
where you don't want to touch device settings first.

## Controls

- Touch, bottom-clustered for one-handed thumb reach:
  - D-pad: left half of the screen, angle-based around its own local
    center (whichever direction a touch is furthest from center on
    wins - supports diagonals).
  - B (near side) / A (far side): right half of the screen.
  - Select: narrow strip along the top-middle.
- The device's physical touch-on-glass ring button: Start.
- **No two inputs can be held at the same time** - not two touch
  zones, and not a touch zone + the ring button either. See
  [`docs/TOUCH_CONTROLS.md`](docs/TOUCH_CONTROLS.md) for what was
  tried and why this appears to be a hardware limitation of this
  specific touch controller.

## Known limitations

- **Sound doesn't work correctly yet** - see above.
- **No input combos** - see [`docs/TOUCH_CONTROLS.md`](docs/TOUCH_CONTROLS.md).
  Practically: you can walk, jump, or run individually, but not a
  running jump.
- The ~55-60 second reboot when using `play_stop.sh` (same watchdog
  behavior as fbDOOM) - avoidable entirely with `play_overlay.sh`
  instead, see "Avoiding the reboot entirely" above.
- No SRAM/battery-save persistence - games that save progress to
  cartridge SRAM (e.g. many RPGs) won't retain it across sessions.
- No USB keyboard support (tried, pulled - see "What had to be
  written" above).
- Mappers are whatever upstream InfoNES supports (`src/mapper/`,
  ~130 mapper implementations) - not all NES games use a supported
  mapper.
- InfoNES fully takes over the display - there's no way to run it
  alongside the live app's own UI without stopping the app (same
  situation as fbDOOM; see that project's `docs/RGN_OVERLAY_RESEARCH.md`
  for the unsuccessful attempt to get a true hardware overlay working
  instead).

# research/

Standalone tools built outside the main musl-static `infones` build.

| Tool | What it does |
|---|---|
| `nessound_helper.c` | Companion glibc process InfoNES `exec`s at startup, meant to stream mixed APU audio to the Hisilicon `HI_MPI_AO` API. Currently broken - see the main README's "What had to be written" section. |
| `_start.S` | Hand-written ARM entry point used to link `nessound_helper` without a period-matching `crt1.o` - copied from the sibling fbDOOM project's `research/_start.S`. |

## Why `nessound_helper` doesn't use a normal cross-compiler

The device runs **glibc 2.24** (2016-era). Any modern ARM
cross-toolchain embeds a minimum-kernel-version note the device's
4.9.37 kernel refuses to exec ("FATAL: kernel too old"). Instead of
chasing a period-correct toolchain, `nessound_helper` is built by
reconstructing the device's actual runtime as a local sysroot and
linking against it directly - the exact same technique, and the exact
same reconstructed sysroot, as the fbDOOM project's `research/` tools
and its own `doomsound_helper`. See that project's `research/README.md`
for the full sysroot-reconstruction steps and QEMU sanity-check
approach; the build command for `nessound_helper` itself is in this
repo's main README.

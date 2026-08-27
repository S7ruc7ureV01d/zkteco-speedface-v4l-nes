/*===================================================================*/
/*                                                                   */
/*  InfoNES_System_ZKT.cpp : Platform driver layer for the ZKTeco    */
/*  SpeedFace V4L (Hisilicon Hi3516CV500, ARMv7, kernel 4.9.37).     */
/*                                                                   */
/*  Reuses the framebuffer/touch-input/audio infrastructure built    */
/*  for the fbDOOM port on this same device - see that project's     */
/*  README/docs for the underlying hardware quirks this works        */
/*  around (hifb driver, goodix-ts touch controller, HI_MPI_AO       */
/*  audio path). Built as a static musl binary, same as fbDOOM.      */
/*                                                                   */
/*===================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <linux/fb.h>
#include <linux/input.h>

#include "../InfoNES.h"
#include "../InfoNES_System.h"
#include "../InfoNES_pAPU.h"

/*-------------------------------------------------------------------*/
/*  ROM image file information                                       */
/*-------------------------------------------------------------------*/

char szRomName[ 256 ];
char szSaveName[ 256 ];
int nSRAM_SaveFlag;

/*-------------------------------------------------------------------*/
/*  Palette - real RGB565 values (WorkFrame stores fully-resolved    */
/*  RGB565 pixels, not palette indices - unlike DOOM's 8bpp buffer)  */
/*-------------------------------------------------------------------*/

WORD NesPalette[ 64 ] =
{
  0x39ce, 0x1071, 0x0015, 0x2013, 0x440e, 0x5402, 0x5000, 0x3c20,
  0x20a0, 0x0100, 0x0140, 0x00e2, 0x0ceb, 0x0000, 0x0000, 0x0000,
  0x5ef7, 0x01dd, 0x10fd, 0x401e, 0x5c17, 0x700b, 0x6ca0, 0x6521,
  0x45c0, 0x0240, 0x02a0, 0x0247, 0x0211, 0x0000, 0x0000, 0x0000,
  0x7fff, 0x1eff, 0x2e5f, 0x223f, 0x79ff, 0x7dd6, 0x7dcc, 0x7e67,
  0x7ae7, 0x4342, 0x2769, 0x2ff3, 0x03bb, 0x0000, 0x0000, 0x0000,
  0x7fff, 0x579f, 0x635f, 0x6b3f, 0x7f1f, 0x7f1b, 0x7ef6, 0x7f75,
  0x7f94, 0x73f4, 0x57d7, 0x5bf9, 0x4ffe, 0x0000, 0x0000, 0x0000
};

/*-------------------------------------------------------------------*/
/*  Framebuffer                                                      */
/*-------------------------------------------------------------------*/

static int fd_fb = -1;
static struct fb_var_screeninfo fb = {};
static unsigned char *fbbuf = NULL;

static void fb_init(void)
{
    fd_fb = open("/dev/fb0", O_RDWR);
    if (fd_fb < 0) {
        fprintf(stderr, "InfoNES_System_ZKT: can't open /dev/fb0\n");
        exit(1);
    }

    /* Same GET-only rule as fbDOOM: never FBIOPUT_VSCREENINFO while
     * the stock app owns the display - it silently corrupts the
     * pixel channel swizzle on this hifb driver build. Retry briefly
     * for the boot-timing race where it reports a bogus mode. */
    ioctl(fd_fb, FBIOGET_VSCREENINFO, &fb);
    int retries = 0;
    while ((fb.xres > 1000 || fb.bits_per_pixel != 32) && retries < 20) {
        usleep(100000);
        ioctl(fd_fb, FBIOGET_VSCREENINFO, &fb);
        retries++;
    }
    if (fb.xres > 1000 || fb.bits_per_pixel != 32) {
        fprintf(stderr, "fb_init: bogus geometry after retries (xres=%d bpp=%d) - forcing known-good 480x800x32 ARGB\n",
                fb.xres, fb.bits_per_pixel);
        fb.xres = 480; fb.yres = 800;
        fb.xres_virtual = 480; fb.yres_virtual = 800;
        fb.bits_per_pixel = 32;
        fb.red.offset = 16; fb.red.length = 8; fb.red.msb_right = 0;
        fb.green.offset = 8; fb.green.length = 8; fb.green.msb_right = 0;
        fb.blue.offset = 0; fb.blue.length = 8; fb.blue.msb_right = 0;
        fb.transp.offset = 24; fb.transp.length = 8; fb.transp.msb_right = 0;
        fb.xoffset = 0; fb.yoffset = 0;
        ioctl(fd_fb, FBIOPUT_VSCREENINFO, &fb);
        ioctl(fd_fb, FBIOGET_VSCREENINFO, &fb);
    }

    fprintf(stderr, "fb_init: %dx%d bpp=%d RGBA lengths=%d%d%d%d offsets=%d/%d/%d/%d\n",
            fb.xres, fb.yres, fb.bits_per_pixel,
            fb.red.length, fb.green.length, fb.blue.length, fb.transp.length,
            fb.red.offset, fb.green.offset, fb.blue.offset, fb.transp.offset);

    size_t fbsize = (size_t)fb.xres * fb.yres * (fb.bits_per_pixel / 8);
    fbbuf = (unsigned char *)malloc(fbsize);

    if (fb.bits_per_pixel == 32 && fb.transp.length > 0) {
        uint32_t black_opaque = (uint32_t)((1 << fb.transp.length) - 1) << fb.transp.offset;
        uint32_t *p32 = (uint32_t *)fbbuf;
        size_t n32 = fbsize / 4;
        for (size_t i = 0; i < n32; i++) p32[i] = black_opaque;
    } else {
        memset(fbbuf, 0, fbsize);
    }
}

/* Transfer the contents of work frame on the screen. WorkFrame is a
 * 256x240 buffer of already-resolved RGB565 pixels. Rotated 90
 * degrees and scaled into the 480x800 portrait panel, same transform
 * fbDOOM uses for its 320x200 buffer. Also paces to ~60fps here,
 * since this is the one place called exactly once per rendered
 * frame (InfoNES_Wait() runs once per scanline - far too often for a
 * frame-rate throttle). */
static struct timespec next_frame_ts = {0, 0};

void InfoNES_LoadFrame()
{
    int bytes_per_pixel = fb.bits_per_pixel / 8;
    if (bytes_per_pixel < 1) bytes_per_pixel = 1;
    if (bytes_per_pixel > 4) bytes_per_pixel = 4;
    int stride_bytes = fb.xres * bytes_per_pixel;

    int rot_w = fb.yres;
    int rot_h = fb.xres;
    int scale = rot_w / NES_DISP_WIDTH;
    if (rot_h / NES_DISP_HEIGHT < scale) scale = rot_h / NES_DISP_HEIGHT;
    if (scale < 1) scale = 1;

    int out_w = NES_DISP_WIDTH * scale;
    int out_h = NES_DISP_HEIGHT * scale;
    int margin_x = (fb.xres - out_h) / 2;
    int margin_y = (fb.yres - out_w) / 2;

    WORD *pw = WorkFrame;
    for (int dy = 0; dy < NES_DISP_HEIGHT; dy++) {
        for (int dx = 0; dx < NES_DISP_WIDTH; dx++) {
            WORD pix565 = pw[dy * NES_DISP_WIDTH + dx];
            uint32_t r5 = (pix565 >> 10) & 0x1F;
            uint32_t g5 = (pix565 >> 5) & 0x1F;
            uint32_t b5 = pix565 & 0x1F;
            uint32_t r = (r5 << 3) | (r5 >> 2);
            uint32_t g = (g5 << 3) | (g5 >> 2);
            uint32_t b = (b5 << 3) | (b5 >> 2);

            uint32_t rr = r >> (8 - fb.red.length);
            uint32_t gg = g >> (8 - fb.green.length);
            uint32_t bb = b >> (8 - fb.blue.length);
            uint32_t pix = (rr << fb.red.offset) | (gg << fb.green.offset) | (bb << fb.blue.offset);
            if (fb.transp.length > 0)
                pix |= (uint32_t)((1 << fb.transp.length) - 1) << fb.transp.offset;

            int base_x = margin_x + (NES_DISP_HEIGHT - 1 - dy) * scale;
            int base_y = margin_y + dx * scale;

            for (int sy = 0; sy < scale; sy++) {
                unsigned char *row = fbbuf + (size_t)(base_y + sy) * stride_bytes;
                if (bytes_per_pixel == 4) {
                    uint32_t *row32 = (uint32_t *)(row + (size_t)base_x * 4);
                    for (int sx = 0; sx < scale; sx++) row32[sx] = pix;
                } else {
                    for (int sx = 0; sx < scale; sx++) {
                        unsigned char *out = row + (size_t)(base_x + sx) * bytes_per_pixel;
                        for (int bi = 0; bi < bytes_per_pixel; bi++)
                            out[bi] = (unsigned char)(pix >> (bi * 8));
                    }
                }
            }
        }
    }

    lseek(fd_fb, 0, SEEK_SET);
    write(fd_fb, fbbuf, (size_t)fb.xres * fb.yres * bytes_per_pixel);

    /* ~60fps pacing - InfoNES has no built-in frame limiter (the
     * reference SDL/linux ports rely on SDL_Delay in their blocking
     * audio callback for pacing instead), and without one this loop
     * would just spin the CPU rendering as fast as the CPU emulation
     * allows. */
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (next_frame_ts.tv_sec == 0 && next_frame_ts.tv_nsec == 0) {
        next_frame_ts = now;
    }
    next_frame_ts.tv_nsec += 16666667L;
    if (next_frame_ts.tv_nsec >= 1000000000L) {
        next_frame_ts.tv_nsec -= 1000000000L;
        next_frame_ts.tv_sec += 1;
    }
    if (next_frame_ts.tv_sec > now.tv_sec ||
        (next_frame_ts.tv_sec == now.tv_sec && next_frame_ts.tv_nsec > now.tv_nsec)) {
        struct timespec req;
        req.tv_sec = next_frame_ts.tv_sec - now.tv_sec;
        req.tv_nsec = next_frame_ts.tv_nsec - now.tv_nsec;
        if (req.tv_nsec < 0) { req.tv_nsec += 1000000000L; req.tv_sec -= 1; }
        nanosleep(&req, NULL);
    } else {
        /* Fell behind - resync instead of trying to catch up in a burst. */
        next_frame_ts = now;
    }
}

/*-------------------------------------------------------------------*/
/*  Input - touchscreen (goodix-ts, found by name) + physical ring   */
/*  button + optional USB keyboard. Same discovery/quirks as         */
/*  fbDOOM's i_input_tty.c: eventN numbering isn't stable across     */
/*  reboots, tx spans the panel's long physical axis (~0-800), ty    */
/*  the short axis (~0-480) and is inverted relative to on-screen    */
/*  vertical position.                                               */
/*-------------------------------------------------------------------*/

static int touch_fd = -1;
static int touch_tx = -1, touch_ty = -1;
static int touch_down = 0;
static int touch_active_bit = -1;   /* which PAD1 bit is currently latched by touch, -1 = none */

#define TOUCH_TX_MID 400
#define TOUCH_TY_MID 240
#define TOUCH_RING_KEYCODE 12

#define TOUCH_SELECT_HALF_W 90
#define TOUCH_SELECT_Y_THRESHOLD 350

/* PAD1 bit layout (see InfoNES.h): A=0, B=1, Select=2, Start=3,
 * Up=4, Down=5, Left=6, Right=7. */
#define PAD_BIT_A     0
#define PAD_BIT_B     1
#define PAD_BIT_SELECT 2
#define PAD_BIT_START 3
#define PAD_BIT_UP    4
#define PAD_BIT_DOWN  5
#define PAD_BIT_LEFT  6
#define PAD_BIT_RIGHT 7

static DWORD touch_pad1 = 0;
static DWORD ring_pad1 = 0;   /* physical ring button -> Start */

static void touch_init(void)
{
    char path[32];
    char name[64];

    for (int n = 0; n < 16; n++) {
        snprintf(path, sizeof(path), "/dev/input/event%d", n);
        touch_fd = open(path, O_RDONLY | O_NONBLOCK);
        if (touch_fd < 0) continue;

        name[0] = '\0';
        if (ioctl(touch_fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strstr(name, "goodix") != NULL) {
            fprintf(stderr, "Touch controls enabled on %s (%s).\n", path, name);
            return;
        }
        close(touch_fd);
        touch_fd = -1;
    }
    fprintf(stderr, "Touch controls unavailable (no goodix-ts input device found).\n");
}

/* Left half of the touch surface (tx < mid) is a virtual D-pad,
 * angle-based around its own local center. Right half is A/B. A
 * narrow top-middle strip (same geometry fbDOOM used for its
 * enter/menu-confirm zone) is Select. The physical ring button is
 * Start. */
static int touch_zone_bit(int tx, int ty)
{
    if (ty > TOUCH_SELECT_Y_THRESHOLD &&
        tx > TOUCH_TX_MID - TOUCH_SELECT_HALF_W && tx < TOUCH_TX_MID + TOUCH_SELECT_HALF_W)
        return PAD_BIT_SELECT;

    if (tx < TOUCH_TX_MID) {
        int dx = tx - (TOUCH_TX_MID / 2);
        int dy = ty - TOUCH_TY_MID;
        if (abs(dx) > abs(dy))
            return (dx > 0) ? PAD_BIT_RIGHT : PAD_BIT_LEFT;
        else
            /* ty inverted relative to on-screen vertical position. */
            return (dy >= 0) ? PAD_BIT_UP : PAD_BIT_DOWN;
    } else {
        return (tx < 600) ? PAD_BIT_B : PAD_BIT_A;
    }
}

static void touch_poll(void)
{
    struct input_event ev;
    if (touch_fd < 0) return;

    while (read(touch_fd, &ev, sizeof(ev)) == (int)sizeof(ev)) {
        if (ev.type == EV_ABS) {
            if (ev.code == ABS_MT_POSITION_X) touch_tx = ev.value;
            else if (ev.code == ABS_MT_POSITION_Y) touch_ty = ev.value;
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            touch_down = ev.value;
        } else if (ev.type == EV_KEY && ev.code == TOUCH_RING_KEYCODE) {
            /* Same dual kernel-handler quirk fbDOOM found: this key
             * code also feeds the console kbd layer independently,
             * but this port never opens /dev/tty in MEDIUMRAW mode,
             * so there's nothing to collide with here. */
            if (ev.value) ring_pad1 = (1 << PAD_BIT_START);
            else ring_pad1 = 0;
        } else if (ev.type == EV_SYN) {
            if (touch_down && touch_active_bit < 0 && touch_tx >= 0 && touch_ty >= 0) {
                touch_active_bit = touch_zone_bit(touch_tx, touch_ty);
                touch_pad1 = (1 << touch_active_bit);
            } else if (!touch_down && touch_active_bit >= 0) {
                touch_pad1 = 0;
                touch_active_bit = -1;
            }
        }
    }
}

/* Get a joypad state */
void InfoNES_PadState( DWORD *pdwPad1, DWORD *pdwPad2, DWORD *pdwSystem )
{
    touch_poll();
    *pdwPad1 = touch_pad1 | ring_pad1;
    *pdwPad2 = 0;
    *pdwSystem = 0;
}

/*-------------------------------------------------------------------*/
/*  Sound - continuous PCM stream to a companion glibc process        */
/*  (nessound_helper), same musl/glibc split fbDOOM's doomsound_      */
/*  helper works around: this binary is a static musl process and    */
/*  can't link libhimpp.so (the Hisilicon HI_MPI_AO audio API)        */
/*  directly. Unlike DOOM's discrete PLAY/STOP-per-effect protocol,   */
/*  InfoNES already mixes its own 5 APU channels into one stream, so  */
/*  this just pipes raw 8-bit unsigned mono PCM continuously - the    */
/*  helper resamples and forwards it to HI_MPI_AO_SendFrame.          */
/*-------------------------------------------------------------------*/

static int snd_pipe_fd = -1;
static pid_t snd_pid = -1;

void InfoNES_SoundInit( void ) {}

int InfoNES_SoundOpen( int samples_per_sync, int sample_rate )
{
    (void)samples_per_sync;
    int fds[2];
    if (pipe(fds) != 0) return 0;

    snd_pid = fork();
    if (snd_pid == 0) {
        /* child */
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        close(fds[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) dup2(devnull, STDERR_FILENO);
        char rate_arg[16];
        snprintf(rate_arg, sizeof(rate_arg), "%d", sample_rate);
        execl("/root/nes/nessound_helper", "nessound_helper", rate_arg, (char *)NULL);
        _exit(127);
    }
    close(fds[0]);
    if (snd_pid < 0) { close(fds[1]); snd_pid = -1; return 0; }
    snd_pipe_fd = fds[1];
    return 1;
}

void InfoNES_SoundClose( void )
{
    if (snd_pipe_fd >= 0) { close(snd_pipe_fd); snd_pipe_fd = -1; }
    if (snd_pid > 0) { waitpid(snd_pid, NULL, 0); snd_pid = -1; }
}

/* Sound Output 5 Waves - 2 Pulse, 1 Triangle, 1 Noise, 1 DPCM.
 * Mixed the same way the reference SDL port does (plain average),
 * then streamed raw to the helper. */
void InfoNES_SoundOutput(int samples, BYTE *wave1, BYTE *wave2, BYTE *wave3, BYTE *wave4, BYTE *wave5)
{
    if (snd_pipe_fd < 0) return;

    static BYTE mixed[4096];
    if (samples > (int)sizeof(mixed)) samples = sizeof(mixed);
    for (int i = 0; i < samples; i++) {
        mixed[i] = (BYTE)(((int)wave1[i] + wave2[i] + wave3[i] + wave4[i] + wave5[i]) / 5);
    }
    ssize_t written = write(snd_pipe_fd, mixed, samples);
    (void)written;
}

/*-------------------------------------------------------------------*/
/*  ROM loading / misc                                                */
/*-------------------------------------------------------------------*/

int InfoNES_ReadRom( const char *pszFileName )
{
    FILE *fp = fopen(pszFileName, "rb");
    if (fp == NULL) return -1;

    fread(&NesHeader, sizeof NesHeader, 1, fp);
    if (memcmp(NesHeader.byID, "NES\x1a", 4) != 0) {
        fclose(fp);
        return -1;
    }

    memset(SRAM, 0, SRAM_SIZE);

    if (NesHeader.byInfo1 & 4) {
        fread(&SRAM[0x1000], 512, 1, fp);
    }

    ROM = (BYTE *)malloc(NesHeader.byRomSize * 0x4000);
    fread(ROM, 0x4000, NesHeader.byRomSize, fp);

    if (NesHeader.byVRomSize > 0) {
        VROM = (BYTE *)malloc(NesHeader.byVRomSize * 0x2000);
        fread(VROM, 0x2000, NesHeader.byVRomSize, fp);
    }

    fclose(fp);
    return 0;
}

void InfoNES_ReleaseRom()
{
    if (ROM) { free(ROM); ROM = NULL; }
    if (VROM) { free(VROM); VROM = NULL; }
}

int InfoNES_Menu()
{
    return 0;
}

void *InfoNES_MemoryCopy( void *dest, const void *src, int count )
{
    memcpy(dest, src, count);
    return dest;
}

void *InfoNES_MemorySet( void *dest, int c, int count )
{
    memset(dest, c, count);
    return dest;
}

void InfoNES_DebugPrint( char *pszMsg )
{
    fprintf(stderr, "%s\n", pszMsg);
}

void InfoNES_MessageBox( char *pszMsg, ... )
{
    fprintf(stderr, "%s\n", pszMsg ? pszMsg : "");
}

/* Frame pacing lives in InfoNES_LoadFrame() (called once per
 * rendered frame) - this is called once per scanline, far too often
 * for a useful sleep. */
void InfoNES_Wait() {}

/*===================================================================*/
/*                main() : Application main                          */
/*===================================================================*/

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <path-to-rom.nes>\n", argv[0]);
        return 1;
    }

    fb_init();
    touch_init();

    strncpy(szRomName, argv[1], sizeof(szRomName) - 1);

    if (InfoNES_Load(szRomName) == 0) {
        InfoNES_Main();
    } else {
        fprintf(stderr, "%s isn't a valid .nes file.\n", argv[1]);
    }

    InfoNES_ReleaseRom();
    if (touch_fd >= 0) close(touch_fd);
    if (fd_fb >= 0) close(fd_fb);
    return 0;
}

/* End of InfoNES_System_ZKT.cpp */

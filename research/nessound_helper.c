/* Standalone audio helper for the SpeedFace V4L InfoNES port.
 *
 * Same musl/glibc split as fbDOOM's doomsound_helper (see that
 * project's docs/AUDIO_INTEGRATION.md for the full story): InfoNES
 * itself is a static musl binary, libhimpp.so (Hisilicon's HI_MPI_AO
 * audio API) is a glibc shared library, and a static musl process
 * can't link a glibc .so directly. This helper is a separate
 * glibc-linked process, built the exact same device-sysroot way as
 * doomsound_helper/aotest, spawned by InfoNES over a pipe wired to
 * its stdin.
 *
 * Unlike doomsound_helper's discrete PLAY/STOP-per-effect protocol,
 * InfoNES already mixes its own 5 APU channels into one stream
 * internally, so the protocol here is just a continuous raw binary
 * stream: 8-bit unsigned mono PCM at the source rate given on argv[1]
 * (InfoNES's own APU sample rate - 22050 or 44100), written straight
 * to stdin as fast as InfoNES generates it. This helper resamples
 * (linear interpolation, same approach as doomsound_helper) down to
 * whatever rate HI_MPI_AO_GetPubAttr reports (fixed at 8000Hz on this
 * hardware) and feeds HI_MPI_AO_SendFrame continuously from a ring
 * buffer, decoupling InfoNES's writer pace from the AO frame pace.
 *
 * Deliberately declares its own libc/pthread prototypes instead of
 * including system headers, for the same reason doomsound_helper
 * does - see research/README.md in the fbDOOM repo.
 */

typedef void FILE;
typedef unsigned long size_t;
typedef long ssize_t;
#define NULL ((void*)0)

extern int fprintf(FILE *f, const char *fmt, ...);
extern ssize_t read(int fd, void *buf, size_t count);
extern void *malloc(size_t size);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *s, int c, size_t n);
extern int atoi(const char *s);
extern FILE *stderr;

typedef unsigned long pthread_t;
typedef struct { char opaque[64]; } pthread_mutex_t;
extern int pthread_create(pthread_t *thread, const void *attr, void *(*fn)(void *), void *arg);
extern int pthread_join(pthread_t thread, void **retval);
extern int pthread_mutex_init(pthread_mutex_t *m, const void *attr);
extern int pthread_mutex_lock(pthread_mutex_t *m);
extern int pthread_mutex_unlock(pthread_mutex_t *m);

typedef unsigned char HI_U8;
typedef unsigned int HI_U32;
typedef unsigned long long HI_U64;
typedef int HI_S32;
typedef int AUDIO_DEV;
typedef int AO_CHN;

typedef struct {
    HI_S32 enSamplerate;
    HI_S32 enBitwidth;
    HI_S32 enWorkmode;
    HI_S32 enSoundmode;
    HI_U32 u32EXFlag;
    HI_U32 u32FrmNum;
    HI_U32 u32PtNumPerFrm;
    HI_U32 u32ChnCnt;
    HI_U32 u32ClkSel;
    HI_S32 enI2sType;
} AIO_ATTR_S;

typedef struct {
    HI_S32 enBitwidth;
    HI_S32 enSoundmode;
    HI_U8 *u64VirAddr[2];
    HI_U64 u64PhyAddr[2];
    HI_U64 u64TimeStamp;
    HI_U32 u32Seq;
    HI_U32 u32Len;
    HI_U32 u32PoolId[2];
} AUDIO_FRAME_S;

extern HI_S32 HI_MPI_AO_GetPubAttr(AUDIO_DEV AoDevId, AIO_ATTR_S *pstAttr);
extern HI_S32 HI_MPI_AO_EnableChn(AUDIO_DEV AoDevId, AO_CHN AoChn);
extern HI_S32 HI_MPI_AO_DisableChn(AUDIO_DEV AoDevId, AO_CHN AoChn);
extern HI_S32 HI_MPI_AO_SendFrame(AUDIO_DEV AoDevId, AO_CHN AoChn, const AUDIO_FRAME_S *pstData, HI_S32 s32MilliSec);
extern HI_S32 HI_MPI_SYS_MmzAlloc(HI_U64 *pu64PhyAddr, void **ppVirAddr, const char *strMmb, const char *strZone, HI_U32 u32Len);

#define AO_DEV 0
#define AO_CHN_ID 0

/* Ring buffer of source-rate 8-bit unsigned samples, filled by
 * main()'s blocking read() loop, drained (with linear-interp
 * resampling) by the AO output thread. Sized generously - a few
 * hundred ms at 44100Hz - so a burst from InfoNES never overruns it
 * before the output thread catches up. */
#define RING_SIZE (64 * 1024)
static unsigned char ring[RING_SIZE];
static volatile unsigned int ring_write = 0;
static volatile unsigned int ring_read = 0;
static pthread_mutex_t ring_lock;

static int src_rate = 22050;
static int dev_samplerate = 8000;
static int dev_ptnum = 320;
static volatile int running = 1;

static unsigned int ring_available(void)
{
    return (ring_write - ring_read) & (RING_SIZE - 1);
}

static void ring_push(const unsigned char *data, unsigned int n)
{
    pthread_mutex_lock(&ring_lock);
    for (unsigned int i = 0; i < n; i++) {
        ring[ring_write & (RING_SIZE - 1)] = data[i];
        ring_write++;
        /* On overrun, drop the oldest sample rather than blocking -
         * InfoNES's writer must never stall waiting on audio. */
        if (ring_write - ring_read > RING_SIZE - 1) ring_read++;
    }
    pthread_mutex_unlock(&ring_lock);
}

/* Fixed-point linear-interpolation resample from the ring buffer,
 * source src_rate -> dev_samplerate. Same technique doomsound_helper
 * uses to avoid the aliasing nearest-neighbor decimation causes. */
#define FRAC_BITS 8
static unsigned int resample_pos_fp = 0;

static void *mix_thread_fn(void *arg)
{
    (void)arg;
    HI_U64 phy;
    void *virt;
    HI_U32 buflen = (HI_U32)dev_ptnum * 2;
    if (HI_MPI_SYS_MmzAlloc(&phy, &virt, "nessound", NULL, buflen) != 0) {
        fprintf(stderr, "mix_thread: MmzAlloc failed\n");
        return NULL;
    }
    short *out = (short *)virt;

    unsigned int step_fp = 0;

    while (running) {
        if (step_fp == 0) step_fp = ((unsigned int)src_rate << FRAC_BITS) / dev_samplerate;

        /* One lock per AO frame (not per sample) - this ring buffer
         * has a single producer (main()'s read loop) and single
         * consumer (this thread), so once we've snapshotted `avail`
         * and `base` under the lock, it's safe to read ring[] freely
         * without re-locking: the producer only ever appends ahead of
         * what we've been told is available, never rewrites data
         * behind our read cursor. Locking per-sample here (as an
         * earlier version did) meant ~3x dev_ptnum lock/unlock calls
         * every ~40ms frame - on this SoC's weak core that was enough
         * scheduling jitter to stall the AO pacing and cause audible
         * choppiness. */
        pthread_mutex_lock(&ring_lock);
        unsigned int avail = ring_available();
        unsigned int base = ring_read;
        pthread_mutex_unlock(&ring_lock);

        for (int i = 0; i < dev_ptnum; i++) {
            unsigned int idx0 = resample_pos_fp >> FRAC_BITS;
            if (idx0 + 1 >= avail) {
                /* Underrun - not enough buffered audio for this
                 * sample yet. Emit silence and, critically, do NOT
                 * advance resample_pos_fp here: an earlier version
                 * always advanced it regardless of whether real data
                 * backed that advance, which desynced it from
                 * ring_read (clamped separately below to what was
                 * actually available) - the two positions would drift
                 * apart over time, and the resampler would end up
                 * re-reading small stale ring segments over and over,
                 * which is what produced the "repeating beep" sound.
                 * Leaving resample_pos_fp untouched means next frame
                 * retries from exactly the same (still-valid) position
                 * once more data has arrived. */
                out[i] = 0;
            } else {
                unsigned int frac = resample_pos_fp & ((1 << FRAC_BITS) - 1);
                int s0 = (int)ring[(base + idx0) & (RING_SIZE - 1)] - 128;
                int s1 = (int)ring[(base + idx0 + 1) & (RING_SIZE - 1)] - 128;
                int interp = s0 + (((s1 - s0) * (int)frac) >> FRAC_BITS);
                int sample = interp * 256;
                if (sample > 32767) sample = 32767;
                if (sample < -32768) sample = -32768;
                out[i] = (short)sample;
                resample_pos_fp += step_fp;
            }
        }

        /* consumed is now guaranteed <= avail (resample_pos_fp only
         * ever advanced past a verified-in-range idx0), modulo at
         * most one step's worth of overshoot from the final
         * increment - the clamp below is just a safety margin, not
         * load-bearing the way it was before this fix. */
        unsigned int consumed = resample_pos_fp >> FRAC_BITS;
        resample_pos_fp &= (1 << FRAC_BITS) - 1;
        if (consumed > avail) consumed = avail;

        pthread_mutex_lock(&ring_lock);
        ring_read += consumed;
        pthread_mutex_unlock(&ring_lock);

        AUDIO_FRAME_S af;
        memset(&af, 0, sizeof(af));
        af.enBitwidth = 1;
        af.enSoundmode = 0;
        af.u64VirAddr[0] = (HI_U8 *)virt;
        af.u64PhyAddr[0] = phy;
        af.u32Len = buflen;
        HI_MPI_AO_SendFrame(AO_DEV, AO_CHN_ID, &af, 1000);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc >= 2) {
        src_rate = atoi(argv[1]);
        if (src_rate <= 0) src_rate = 22050;
    }

    pthread_mutex_init(&ring_lock, NULL);

    AIO_ATTR_S attr;
    memset(&attr, 0, sizeof(attr));
    if (HI_MPI_AO_GetPubAttr(AO_DEV, &attr) != 0) {
        fprintf(stderr, "HI_MPI_AO_GetPubAttr failed\n");
        return 1;
    }
    dev_samplerate = attr.enSamplerate;
    dev_ptnum = (int)attr.u32PtNumPerFrm;
    fprintf(stderr, "nessound_helper: src_rate=%d AO samplerate=%d ptnum=%d\n",
            src_rate, dev_samplerate, dev_ptnum);

    HI_MPI_AO_EnableChn(AO_DEV, AO_CHN_ID);

    pthread_t tid;
    pthread_create(&tid, NULL, mix_thread_fn, NULL);

    unsigned char buf[4096];
    ssize_t n;
    while (running && (n = read(0, buf, sizeof(buf))) > 0) {
        ring_push(buf, (unsigned int)n);
    }

    running = 0;
    pthread_join(tid, NULL);
    HI_MPI_AO_DisableChn(AO_DEV, AO_CHN_ID);
    return 0;
}

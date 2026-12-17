/*
 * vebra_blit_check.c - checks src/vebra_blit.c (the blitter of the VEBRA emulation)
 * against the stream of the C model of the bitstream (fpga-vera/blit-0.1/test/blit_model.c),
 * the same stream tb_blitter.v runs on the HDL.
 *
 * Usage:  vebra_blit_check cases.txt         every blit, list and register readback of the stream
 *         vebra_blit_check -b bench.txt      clocks of every blit (bench_gen.py); compare with the
 *                                            "BENCH blit" lines of tb_blitter +BENCH=1 +CONT=<large>
 *         vebra_blit_check -d                the power-on desktop
 *         vebra_blit_check -g SEED N         a stream with the engine's own result as the expected
 *                                            image (also for wrong uses): run it on tb_blitter
 *
 * Stream tokens: Z base nwords seed | R idx data | G | L | P base nwords w.. | Q idx val |
 *                C base nwords w.. | F w.. (the whole VRAM) | E
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/vebra_blit.h"

#define VRAM_SIZE 131072

static uint8_t ram[VRAM_SIZE];
static unsigned long writes;

static uint32_t rd32(void *ctx, uint32_t w)
{
    const uint8_t *p = ram + ((w << 2) & (VRAM_SIZE - 1));
    (void)ctx;
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr(void *ctx, uint32_t w, unsigned lanes, uint8_t d)
{
    unsigned i;
    (void)ctx;
    writes++;
    for (i = 0; i < 4; i++)
        if (lanes & (1u << i)) ram[((w << 2) + i) & (VRAM_SIZE - 1)] = d;
}

static VEBRA_BLT_t blt;
static const VEBRA_BLT_mem_t mem = { NULL, rd32, wr };

static uint32_t getw(uint32_t w) { return rd32(NULL, w); }

static void reg_write(unsigned idx, unsigned data)
{
    VEBRA_BLT_Write(&blt, 0x1B, (uint8_t)idx);
    VEBRA_BLT_Write(&blt, 0x1C, (uint8_t)data);
}

/* GO or LISTGO, then wait for the end; returns the clocks, or -1 if it never ends */
static long run_to_end(unsigned ctrl)
{
    uint64_t t0 = blt.now;
    unsigned ev = 0, n = 0;

    VEBRA_BLT_Write(&blt, 0x1D, (uint8_t)ctrl);
    while (VEBRA_BLT_Busy(&blt)) {                      /* one clock at a time: the exact end */
        ev |= VEBRA_BLT_Run(&blt, blt.now + 1);
        if (++n > 100000000u) return -1;
    }
    return (ev & VEBRA_BLT_EV_DONE) ? (long)(blt.now - t0) : -2;
}

static int desktop_check(void)
{
    unsigned ev = 0, i, bad = 0;
    uint64_t t0;

    VEBRA_BLT_Init(&blt, &mem, 0);
    memset(ram, 0x5A, sizeof ram);
    t0 = blt.now;
    if (!VEBRA_BLT_Busy(&blt)) { printf("FAIL desktop: not BUSY after the reset\n"); return 1; }
    VEBRA_BLT_Write(&blt, 0x1D, 0x01);                  /* the CPU is ignored meanwhile */
    reg_write(0x12, 0x33);
    while (VEBRA_BLT_Busy(&blt) && blt.now - t0 < 1000000) ev |= VEBRA_BLT_Run(&blt, blt.now + 100);
    if (!(ev & VEBRA_BLT_EV_BOOT)) { printf("FAIL desktop: never finished\n"); return 1; }
    if (ev & VEBRA_BLT_EV_DONE) { printf("FAIL desktop: it raised a blit-done event\n"); bad++; }
    for (i = 0; i < 38400; i++) {
        unsigned y = i / 80;
        uint8_t want = (y & 1) ? 0x55 : 0xAA;
        if (ram[i] != want) { if (bad++ < 5) printf("FAIL desktop: byte %u is %02x, wanted %02x\n", i, ram[i], want); }
    }
    for (i = 38400; i < VRAM_SIZE; i++)
        if (ram[i] != 0x5A) { if (bad++ < 5) printf("FAIL desktop: byte %u outside the screen changed\n", i); break; }
    {
        static const struct { unsigned idx, val; } want[] = {
            { 0x00, 0x50 }, { 0x01, 0x00 }, { 0x02, 0x00 }, { 0x08, 0xA0 }, { 0x0C, 0x7F }, { 0x0D, 0x02 },
            { 0x0E, 0xEF }, { 0x0F, 0x00 }, { 0x10, 0x0C }, { 0x11, 0x00 }, { 0x12, 0x55 }, { 0x13, 0x00 }, { 0x16, 0x00 }
        };
        VEBRA_BLT_Write(&blt, 0x1B, 0x00);
        for (i = 0; i < 0x17; i++) {
            unsigned v = VEBRA_BLT_Read(&blt, 0x1C), j;
            for (j = 0; j < sizeof want / sizeof want[0]; j++)
                if (want[j].idx == i && want[j].val != v) { printf("FAIL desktop: register %02x reads %02x, wanted %02x\n", i, v, want[j].val); bad++; }
        }
    }
    printf("%s desktop: painted in %lu clocks = %lu us (the HDL: about 2.4 ms)\n", bad ? "FAIL" : "PASS",
           (unsigned long)(blt.now - t0), (unsigned long)((blt.now - t0) / 25));
    return bad != 0;
}


/* ---- -g SEED COUNT: a stream whose expected image is what THIS engine makes, for the cases the
 * C model does not describe (wrong direction of an overlapping copy, rows that overlap, a line
 * with M > L): run it on the HDL (tb_blitter) to check that the order of the RAM accesses is the
 * same, not only the result of the correct uses. */
static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int rr(int lo, int hi) { return hi <= lo ? lo : lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

static void put_reg(int idx, int v)
{
    printf("R %d %d\n", idx, v & 255);
    reg_write((unsigned)idx, (unsigned)(v & 255));
}

static int generate(uint32_t seed, int count)
{
    int i, n;
    uint32_t x, w;

    rs = seed * 2654435761u | 1;
    x = rnd() | 1;
    printf("Z 0 32768 %u\n", x);
    for (w = 0; w < VRAM_SIZE / 4; w++) {
        uint8_t *p = ram + 4 * w;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); p[2] = (uint8_t)(x >> 16); p[3] = (uint8_t)(x >> 24);
    }
    VEBRA_BLT_Init(&blt, &mem, 0);
    blt.boot = 0;
    for (n = 0; n < count; n++) {
        int type = rr(0, 4), dst = 0x2000 + rr(0, 0x1800), src = dst + rr(-300, 300);
        int w_ = rr(1, 120), h = rr(1, 12), line = 0, mode = 0, rev = rr(0, 1);
        int dp = rr(-130, 130), sp = rr(-130, 130), L = 0, M = 0;

        if (type == 0) mode = 0;
        else if (type == 1) mode = 1;
        else if (type == 2 || type == 3) mode = 2 + rr(0, 1);
        else { line = 1; L = rr(1, 200); M = rr(0, L + (rr(0, 3) == 0 ? 20 : 0)); w_ = 1; }
        if (type == 3) { dp = rr(80, 100) * (rr(0, 1) ? 1 : -1); sp = dp; }     /* the shape of a window move */
        put_reg(0, dst); put_reg(1, dst >> 8); put_reg(2, 0); put_reg(3, rr(0, 7));
        put_reg(4, src); put_reg(5, src >> 8); put_reg(6, 0); put_reg(7, rr(0, 7));
        put_reg(8, dp); put_reg(9, dp >> 8);
        if (line) { put_reg(10, M); put_reg(11, M >> 8); } else { put_reg(10, sp); put_reg(11, sp >> 8); }
        put_reg(12, w_ - 1); put_reg(13, (w_ - 1) >> 8);
        if (line) { put_reg(14, L); put_reg(15, L >> 8); } else { put_reg(14, h - 1); put_reg(15, 0); }
        put_reg(16, rr(0, 15));
        put_reg(17, (line ? 8 | (rr(0, 1) << 4) : 0) | (rev << 2) | mode);
        put_reg(18, rr(0, 255));
        put_reg(19, rr(0, 255) & 0xF8); put_reg(20, (0x1000 + rr(0, 0x800)) >> 8); put_reg(21, 0);
        put_reg(22, rr(0, 7));
        printf("G\n");
        if (run_to_end(0x01) < 0) { fprintf(stderr, "case %d: never ends\n", n); return 1; }
    }
    printf("F\n");
    for (i = 0; i < VRAM_SIZE / 4; i++) printf("%08x\n", (unsigned)getw((uint32_t)i));
    printf("E\n");
    return 0;
}

int main(int argc, char **argv)
{
    FILE *f;
    char tok[16];
    int bench = 0, errors = 0, cases = 0, i;
    const char *fname;

    if (argc == 2 && !strcmp(argv[1], "-d")) return desktop_check();
    if (argc == 4 && !strcmp(argv[1], "-g")) return generate((uint32_t)strtoul(argv[2], 0, 0), atoi(argv[3]));
    if (argc == 3 && !strcmp(argv[1], "-b")) { bench = 1; fname = argv[2]; }
    else if (argc == 2) fname = argv[1];
    else { fprintf(stderr, "usage: %s [-b] cases.txt | -d\n", argv[0]); return 2; }
    f = fopen(fname, "r");
    if (!f) { perror(fname); return 2; }

    VEBRA_BLT_Init(&blt, &mem, 0);
    blt.boot = 0;                                       /* no desktop: the stream starts from its own RAM */

    while (fscanf(f, "%15s", tok) == 1 && strcmp(tok, "E")) {
        unsigned base, nw, seed, idx, data, w;
        if (!strcmp(tok, "Z")) {
            uint32_t x;
            if (fscanf(f, "%u %u %u", &base, &nw, &seed) != 3) return 2;
            x = seed;
            for (w = 0; w < nw; w++) {
                uint8_t *p = ram + 4 * (base + w);
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); p[2] = (uint8_t)(x >> 16); p[3] = (uint8_t)(x >> 24);
            }
        } else if (!strcmp(tok, "R")) {
            if (fscanf(f, "%u %u", &idx, &data) != 2) return 2;
            reg_write(idx, data);
        } else if (!strcmp(tok, "P") || !strcmp(tok, "C")) {
            int poke = tok[0] == 'P', n = 0;
            if (fscanf(f, "%u %u", &base, &nw) != 2) return 2;
            for (w = 0; w < nw; w++) {
                unsigned v;
                if (fscanf(f, "%x", &v) != 1) return 2;
                if (poke) {
                    uint8_t *p = ram + 4 * (base + w);
                    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
                } else if (getw(base + w) != v) {
                    if (n++ < 4) printf("FAIL case %d: word %u is %08x, wanted %08x\n", cases, base + w, getw(base + w), v);
                }
            }
            if (n) { errors++; printf("  %d words differ\n", n); }
        } else if (!strcmp(tok, "G") || !strcmp(tok, "L")) {
            long c = run_to_end(tok[0] == 'G' ? 0x01 : 0x04);
            cases++;
            if (c < 0) { errors++; printf("FAIL case %d: %s\n", cases, c == -1 ? "still busy" : "no done event"); }
            else if (bench) printf("BENCH blit %d: %ld clocks = %ld us\n", cases, c, c / 25);
        } else if (!strcmp(tok, "Q")) {
            unsigned v;
            if (fscanf(f, "%u %u", &idx, &data) != 2) return 2;
            VEBRA_BLT_Write(&blt, 0x1B, (uint8_t)idx);
            v = VEBRA_BLT_Read(&blt, 0x1C);
            if (v != data) { errors++; printf("FAIL case %d: register %u reads %02x, wanted %02x\n", cases, idx, v, data); }
        } else if (!strcmp(tok, "F")) {
            int n = 0;
            for (w = 0; w < VRAM_SIZE / 4; w++) {
                unsigned v;
                if (fscanf(f, "%x", &v) != 1) return 2;
                if (getw(w) != v && n++ < 4) printf("FAIL final image: word %u is %08x, wanted %08x\n", w, getw(w), v);
            }
            if (n) { errors++; printf("  %d words of the whole VRAM differ\n", n); }
        } else {
            printf("FAIL: bad token %s\n", tok);
            return 2;
        }
    }
    fclose(f);
    (void)i;
    if (bench) return 0;
    printf("%s vebra_blit: %d blits and lists equal to the C model (%lu RAM writes)\n", errors ? "FAIL" : "PASS", cases, writes);
    return errors != 0;
}

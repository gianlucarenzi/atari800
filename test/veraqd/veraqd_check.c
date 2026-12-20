/*
 * veraqd_check.c - checks src/veraqd.c (the QuickDraw engine of the VERAQD emulation) against the
 * scenes of the C reference of QuickDraw of the board repository (VERA_ATARI_PBI,
 * fpga-vera/qd-0.1/test/qd_test.c with QD_RTL=dir: the scenes the HDL testbench tb_qd_top.v plays).
 *
 * Usage:  veraqd_check fw.hex scenedir NSCENES    play sNNNN.* of the directory, as the CPU would
 *
 * A scene: the command stream (.cmd, one hex byte a line), the answers it must give (.res), the VRAM
 * before (.init10 .init32: 16384 words of 4 bytes each, little endian) and the VRAM the reference
 * has after it (.exp10 .exp32).  The engine runs the real firmware (fw.hex), in the simulation build
 * (no power-on desktop), and everything below 0x1F000 must be equal when it is idle.  The commands
 * go in through $0D as a CPU does, 255 bytes at most at once, and the answers are read back.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/veraqd.h"

#define VRAM_SIZE 131072
#define SCRATCH_LO 0x1F000

static uint8_t ram[VRAM_SIZE];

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
    for (i = 0; i < 4; i++)
        if (lanes & (1u << i)) ram[((w << 2) + i) & (VRAM_SIZE - 1)] = d;
}

static const VEBRA_BLT_mem_t mem = { NULL, rd32, wr };
static uint16_t fw[VERAQD_PM_SIZE];

static int load_fw(const char *path)
{
    FILE *f = fopen(path, "r");
    unsigned v;
    int i = 0;

    if (!f) { perror(path); return -1; }
    while (i < VERAQD_PM_SIZE && fscanf(f, "%x", &v) == 1) fw[i++] = (uint16_t)v;
    fclose(f);
    return i;
}

/* a file of hex values, one a line */
static long load_hex(const char *path, unsigned *dst, long max)
{
    FILE *f = fopen(path, "r");
    long n = 0;
    unsigned v;

    if (!f) { perror(path); return -1; }
    while (n < max && fscanf(f, "%x", &v) == 1) dst[n++] = v;
    fclose(f);
    return n;
}

static void load_words(const char *path, uint8_t *dst)
{
    static unsigned w[16384];
    long i, n = load_hex(path, w, 16384);

    if (n != 16384) { fprintf(stderr, "%s: %ld words\n", path, n); exit(2); }
    for (i = 0; i < 16384; i++) {
        dst[4 * i] = (uint8_t)w[i]; dst[4 * i + 1] = (uint8_t)(w[i] >> 8);
        dst[4 * i + 2] = (uint8_t)(w[i] >> 16); dst[4 * i + 3] = (uint8_t)(w[i] >> 24);
    }
}

static uint8_t exp_ram[VRAM_SIZE];
static unsigned stream[1 << 20], resexp[1 << 16];

static int run_scene(const char *dir, int sc)
{
    static VERAQD_t q;
    char path[512];
    long ncmd, nres, sent = 0, got = 0, i;
    uint64_t t = 1000;
    long guard = 0;
    uint8_t res[1 << 16];

    snprintf(path, sizeof path, "%s/s%04d.cmd", dir, sc); ncmd = load_hex(path, stream, 1 << 20);
    snprintf(path, sizeof path, "%s/s%04d.res", dir, sc); nres = load_hex(path, resexp, 1 << 16);
    snprintf(path, sizeof path, "%s/s%04d.init10", dir, sc); load_words(path, ram);
    snprintf(path, sizeof path, "%s/s%04d.init32", dir, sc); load_words(path, ram + 65536);
    snprintf(path, sizeof path, "%s/s%04d.exp10", dir, sc); load_words(path, exp_ram);
    snprintf(path, sizeof path, "%s/s%04d.exp32", dir, sc); load_words(path, exp_ram + 65536);
    if (ncmd < 0 || nres < 0) return 1;

    VERAQD_Init(&q, &mem, fw, t, 1);
    for (;;) {
        unsigned free_b;
        int busy;

        t += 200;                       /* the CPU comes back every 8 us */
        VERAQD_Run(&q, t);
        free_b = VERAQD_Read(&q, 0x0F, 0);
        while (sent < ncmd && free_b > 0) { VERAQD_Write(&q, 0x0D, (uint8_t)stream[sent++]); free_b--; }
        while (VERAQD_Read(&q, 0x10, 0) > 0 && got < (1 << 16)) res[got++] = VERAQD_Read(&q, 0x0D, 0);
        busy = (VERAQD_Read(&q, 0x0E, 0) & 0x80) != 0;
        if (sent == ncmd && !busy && VERAQD_Read(&q, 0x10, 0) == 0) break;
        if (++guard > 400000000L) { printf("scene %d: the engine does not finish\n", sc); return 1; }
    }
    if (got != nres) { printf("scene %d: %ld answer bytes, the reference has %ld\n", sc, got, nres); return 1; }
    for (i = 0; i < nres; i++)
        if (res[i] != resexp[i]) { printf("scene %d: answer byte %ld is %02x, the reference has %02x\n", sc, i, res[i], resexp[i]); return 1; }
    for (i = 0; i < SCRATCH_LO; i++)
        if (ram[i] != exp_ram[i]) { printf("scene %d: VRAM differs at %05lx: %02x, the reference has %02x\n", sc, i, ram[i], exp_ram[i]); return 1; }
    printf("scene %d: %ld command bytes, %ld answer bytes, %llu clocks\n", sc, ncmd, got, (unsigned long long)(t - 1000));
    return 0;
}

int main(int argc, char **argv)
{
    int n, i, bad = 0;

    if (argc < 4) { fprintf(stderr, "usage: veraqd_check fw.hex scenedir nscenes\n"); return 2; }
    if (load_fw(argv[1]) < 100) { fprintf(stderr, "no firmware\n"); return 2; }
    n = atoi(argv[3]);
    for (i = 0; i < n; i++) bad += run_scene(argv[2], i);
    if (bad) { printf("FAIL veraqd: %d of %d scenes differ\n", bad, n); return 1; }
    printf("PASS veraqd: %d scenes equal to the reference\n", n);
    return 0;
}

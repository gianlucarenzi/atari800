/*
 * vebra_blit.h - the 1 bpp blitter and the power-on desktop of the VEBRA
 *                (VERA bitstream blit-0.1), as a clocked state machine
 *
 * VEBRA = Versatile Embedded Blitter Retro Adapter: the VERA board of the
 * VeraX16 PBI card with the blit-0.1 bitstream (fpga-vera/blit-0.1).  This
 * file is a port of blitter.v and boot_desktop.v, state by state: it reads
 * and writes the VRAM in the same order as the HDL and takes the same
 * number of 25 MHz clocks (no RAM contention), so the results of a blit
 * that overlaps its own source, and the time BUSY stays up, are those of
 * the chip.  Documentation/VERA-BLIT-0.1-Programmers-Reference.md of
 * VERA_ATARI_PBI describes the registers.
 *
 * Pure C: no atari800 headers, so that it can be tested alone against the
 * C model of the bitstream (test/vebra_blit_check.c).
 *
 * Copyright (C) 2026 Gianluca Renzi <gianlucarenzi@eurek.it>
 *
 * This file is part of the Atari800 emulator project which emulates
 * the Atari 400, 800, 800XL, 130XE, and 5200 8-bit computers.
 *
 * Atari800 is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef VEBRA_BLIT_H_
#define VEBRA_BLIT_H_

#include <stdint.h>

/* The RAM the blitter works on: 32768 words of 4 bytes (128 KB).  A read gets
 * a whole word (byte n = bits 8n+7:8n), a write the byte `data` in the lanes
 * of `lanes` (bit n = byte n of the word).  The write is called before the
 * RAM changes, so that the owner can mark the picture as changed. */
typedef struct {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t waddr);
    void     (*write)(void *ctx, uint32_t waddr, unsigned lanes, uint8_t data);
} VEBRA_BLT_mem_t;

typedef struct {
    VEBRA_BLT_mem_t mem;
    uint64_t now;               /* time of the blitter, in 25 MHz clocks */

    /* registers (blitter.v: the window $1B-$1D) */
    uint8_t  idx;               /* 6 bits */
    uint32_t dst, src;          /* 17 bits */
    uint8_t  dbit, sbit;        /* 3 bits */
    uint16_t dpitch, spitch;
    uint16_t wm1, hm1;          /* 12 bits */
    uint8_t  rop, smode, rev, line, ymaj, k, phase;
    uint32_t pat;               /* PAT[16:3] */

    /* working registers */
    int      state;
    uint32_t da, sa;
    uint16_t tot;               /* 13 bits */
    uint8_t  shamt, neg;
    uint16_t nrm1;              /* 11 bits */
    uint8_t  lmask, rmask;
    uint16_t cnt, rows;
    uint8_t  prow, first, prime, fun, m_cur, need_dst, fast, rowdone, wdata;
    uint16_t lp;                /* 15 bits: word address of the next list entry */
    uint8_t  lgo, lend, lact, minor, lb, held, nbyte;
    uint16_t err;               /* 11 bits */
    uint32_t baddr;             /* address of the access in progress */
    uint32_t rdword;            /* word it read */
    uint8_t  done_pulse;

    /* power-on desktop */
    int      boot;              /* 0 = done; 1..4 = the phases of boot_desktop.v */
} VEBRA_BLT_t;

#define VEBRA_BLT_NREGS 23      /* blitter registers 0..22 */

/* returned by VEBRA_BLT_Run */
#define VEBRA_BLT_EV_DONE 1     /* a blit or a list ended: IEN/ISR bit 3 */
#define VEBRA_BLT_EV_BOOT 2     /* the power-on desktop is painted: layer 0 and VGA on */

/* Power-on: reset registers, and the desktop starts at time `now`. */
void     VEBRA_BLT_Init(VEBRA_BLT_t *b, const VEBRA_BLT_mem_t *mem, uint64_t now);

/* Let the blitter work up to time `until`; returns VEBRA_BLT_EV_* flags. */
unsigned VEBRA_BLT_Run(VEBRA_BLT_t *b, uint64_t until);

/* The window as the CPU sees it: reg = 0x1B (index), 0x1C (data), 0x1D
 * (control / status).  The caller runs VEBRA_BLT_Run to the time of the access
 * first. */
void     VEBRA_BLT_Write(VEBRA_BLT_t *b, unsigned reg, uint8_t value);
uint8_t  VEBRA_BLT_Read(VEBRA_BLT_t *b, unsigned reg);

/* BUSY of $1D, the desktop included */
int      VEBRA_BLT_Busy(const VEBRA_BLT_t *b);

#endif /* VEBRA_BLIT_H_ */

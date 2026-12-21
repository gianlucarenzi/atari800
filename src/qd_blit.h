/*
 * qd_blit.h - the 1 bpp blitter of the qd bitstream, as a clocked state machine
 *
 * A port of blitter.v, state by state: it reads and writes the VRAM in the
 * same order as the HDL and takes the same number of 25 MHz clocks (no RAM
 * contention), so the results of a blit that overlaps its own source, and the
 * time BUSY stays up, are those of the chip.  Documentation/VERA-QD-Programmers-Reference.md
 * of VERA_ATARI_PBI describes the registers.
 *
 * Pure C: no atari800 headers, so that it can be tested alone.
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

#ifndef QD_BLIT_H_
#define QD_BLIT_H_

#include <stdint.h>

/* The RAM the blitter works on: 32768 words of 4 bytes (128 KB).  A read gets
 * a whole word (byte n = bits 8n+7:8n), a write the byte `data` in the lanes
 * of `lanes` (bit n = byte n of the word).  The write is called before the
 * RAM changes, so that the owner can mark the picture as changed. */
typedef struct {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t waddr);
    void     (*write)(void *ctx, uint32_t waddr, unsigned lanes, uint8_t data);
} QD_BLT_mem_t;

typedef struct {
    QD_BLT_mem_t mem;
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

} QD_BLT_t;

#define QD_BLT_NREGS 23      /* blitter registers 0..22 */

/* returned by QD_BLT_Run */
#define QD_BLT_EV_DONE 1     /* a blit or a list ended: IEN/ISR bit 3 */

/* Power-on: reset registers; the blitter time starts at `now`. */
void     QD_BLT_Init(QD_BLT_t *b, const QD_BLT_mem_t *mem, uint64_t now);

/* Let the blitter work up to time `until`; returns QD_BLT_EV_* flags. */
unsigned QD_BLT_Run(QD_BLT_t *b, uint64_t until);

/* The window as the CPU sees it: reg = 0x1B (index), 0x1C (data), 0x1D
 * (control / status).  The caller runs QD_BLT_Run to the time of the access
 * first. */
void     QD_BLT_Write(QD_BLT_t *b, unsigned reg, uint8_t value);
uint8_t  QD_BLT_Read(QD_BLT_t *b, unsigned reg);

/* BUSY of $1D */
int      QD_BLT_Busy(const QD_BLT_t *b);

#endif /* QD_BLIT_H_ */

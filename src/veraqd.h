/*
 * veraqd.h - the QuickDraw engine of the VERAQD (VERA bitstream qd-0.1), as a clocked machine
 *
 * VERAQD = the VERA board of the VeraX16 PBI card with the qd-0.1 bitstream (fpga-vera/qd-0.1 of
 * VERA_ATARI_PBI): a 640x480 1 bpp display with a 16x16 cursor, and a small processor, the QDE,
 * that runs QuickDraw from commands written to one register.  This file is the port of qde_core.v,
 * qde_sys.v and test/qde_iss.h (the instruction set simulator, which is the specification of the
 * engine): it executes the REAL firmware of the bitstream (fw/qd.s, assembled to 4096 words), so the
 * emulated card runs every command the board runs, the day the firmware changes included.
 *
 * Time: 25 MHz clocks, like the HDL.  An instruction takes two clocks (D, X), three for LD / LDA /
 * LDP / RET / MUL; an I/O instruction takes what the I/O unit of qde_sys.v takes (three clocks for a
 * port that does not wait, more for a command byte, a VRAM byte or the start of the blitter) and
 * waits as it does (an empty command FIFO, a full answer FIFO, the blitter busy).  The VRAM unit takes
 * VERAQD_VRAM_CLOCKS clocks an access and there is no contention with the video fetch: the
 * emulation is exact to a few clocks an instruction, not to the clock.  The blitter is
 * vebra_blit.c (blitter.v, state by state, the same module as blit-0.1).
 *
 * Pure C: no atari800 headers, so that it can be tested alone against the scenes of the C reference
 * of QuickDraw (test/veraqd/veraqd_check.c).  Documentation/VERA-QD-0.1-Programmers-Reference.md of
 * VERA_ATARI_PBI describes the registers and the commands.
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

#ifndef VERAQD_H_
#define VERAQD_H_

#include <stdint.h>
#include "vebra_blit.h"

#define VERAQD_PM_SIZE 4096             /* program memory, words */
#define VERAQD_DM_SIZE 512              /* data memory, words */
#define VERAQD_FIFO    512              /* command and answer FIFOs, bytes */
#define VERAQD_VRAM_CLOCKS 3            /* clocks the VRAM unit waits for the RAM (an estimate) */

/* the release of the bitstream (DCSEL 63: 'V', major, minor, build) and its interface (DCSEL 61: iface, caps) */
#define VERAQD_VERSION_MAJOR 0u
#define VERAQD_VERSION_MINOR 1u
#define VERAQD_VERSION_BUILD 1u
#define VERAQD_IFACE         1u
#define VERAQD_CAPS          0xFFu

typedef struct {
    VEBRA_BLT_t blt;            /* the blitter (blitter.v); its window is the CPU's while the engine is halted */
    VEBRA_BLT_mem_t mem;        /* the VRAM (the same RAM the blitter works on) */

    /* time, in 25 MHz clocks */
    uint64_t now;               /* of the engine: it is never behind the blitter's */

    /* the processor (qde_core.v) */
    uint16_t pm[VERAQD_PM_SIZE], dm[VERAQD_DM_SIZE];
    uint16_t r[16], pc, mh, stk[8];
    int sp, z, n, c, v;

    /* control */
    int halt;                   /* QD_CTRL bit 0 */
    int asleep;                 /* waiting for a command byte, or for room in the answer FIFO */
    int idle;                   /* waiting at GETC with the FIFO empty and the blitter free (BUSY = 0) */
    int nodesk;                 /* VERS bit 15: the simulation build, no power-on desktop (tests) */
    unsigned fw_addr, fw_lo;    /* the loader: FW_ADDR, FW_DATA_L */

    /* the FIFOs */
    uint8_t cmd[VERAQD_FIFO], res[VERAQD_FIFO];
    unsigned cmd_wr, cmd_rd, res_wr, res_rd;     /* 10 bit counters: count = (wr - rd) & 1023 */

    /* the I/O unit */
    uint32_t va;                /* VRAM address, 17 bits */
    int vinc;                   /* step after an access: 0, +1, -1, +2 */
    /* pictures (qde_sys.v): while sn != 0 GETB / GETC read the VRAM at sa instead of the FIFO; while rec every byte
       taken from the FIFO is also written at ra (rn counts them) */
    uint32_t sa, ra;            /* 17 bits */
    uint16_t sn, rn, rlim;     /* rlim: the most bytes a record takes; rov: one did not fit */
    int rec, rov;
    unsigned bidx;              /* the blitter window index the engine writes through */
    uint16_t scan;              /* the scanline the video is on (the owner keeps it) */

    /* what the display shows (mono_video.v) */
    int cur_en;
    unsigned cur_x, cur_y;      /* 11 bits, two's complement: the cursor can hang over the left / top edge */
    uint32_t cur_ptr;           /* word address of the cursor image */
    uint16_t col0, col1;        /* 12 bit RGB */
    uint32_t fb_base;           /* word address of the bitmap */
    int vctl;                   /* video output mode the engine asked for (OUT VCTL) */
    int vctl_we;                /* set by OUT VCTL: the owner copies vctl to DC_VIDEO and clears it */
} VERAQD_t;

/* returned by VERAQD_Run */
#define VERAQD_EV_IRQ 1        /* ISR bit 3: the engine became idle, or ran OUT IRQ */
#define VERAQD_EV_VCTL 2       /* the engine set the video output mode (q->vctl_we) */

/* Power-on: the firmware (4096 words; NULL keeps pm as it is), the engine starts at time `now`.
 * nodesk = 1 makes VERS read bit 15 (no desktop: the tests that compare whole VRAMs). */
void     VERAQD_Init(VERAQD_t *q, const VEBRA_BLT_mem_t *mem, const uint16_t *fw, uint64_t now, int nodesk);

/* Let the engine and the blitter work up to time `until`; returns VERAQD_EV_* flags. */
unsigned VERAQD_Run(VERAQD_t *q, uint64_t until);

/* The registers $0D-$1D as the CPU sees them.  The caller runs VERAQD_Run to the time of the access
 * first.  no_side_effects: a debugger read pops nothing. */
void     VERAQD_Write(VERAQD_t *q, unsigned reg, uint8_t value);
uint8_t  VERAQD_Read(VERAQD_t *q, unsigned reg, int no_side_effects);

/* QD_STATUS bit 7 */
int      VERAQD_Busy(const VERAQD_t *q);

#endif /* VERAQD_H_ */

/*
 * vebra_blit.c - the 1 bpp blitter and the power-on desktop of the VEBRA
 *                (VERA bitstream blit-0.1), as a clocked state machine
 *
 * A port of fpga-vera/blit-0.1/src/blitter.v and boot_desktop.v.  The case of
 * VEBRA_BLT_Step() is the case of the HDL state machine: the same states, in the
 * same order, doing the same reads and writes of the RAM.  The clocks are
 * counted as the HDL spends them with a RAM that always answers at once
 * (strobe in one clock, ack in the next): a state takes one clock, a state that
 * waits for the RAM takes two.  Nothing here knows of the contention with the
 * video and the CPU, which on the real board adds a few percent.
 *
 * See vebra_blit.h.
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

#include "vebra_blit.h"

#include <string.h>

enum {
    S_IDLE = 0, S_SU0, S_SU1, S_SU2, S_SU3, S_ROW, S_PATW, S_BYTE,
    S_SRCW, S_DEC, S_DSTW, S_WRI, S_WRW, S_RE0, S_RE1, S_RE2,
    S_FUN, S_LS0, S_LA, S_LB, S_LC, S_LD, S_LF0, S_LF1, S_LF2, S_LNX
};

#define A17 0x1FFFFu            /* the RAM addresses are 17 bits */

/* ---------------------------------------------------------------------- */
/* registers                                                               */
/* ---------------------------------------------------------------------- */

/* A write to the blitter register idx, from the CPU window or from a list */
static void reg_write(VEBRA_BLT_t *b, unsigned idx, uint8_t v)
{
    switch (idx) {
    case 0x00: b->dst = (b->dst & 0x1FF00u) | v; break;
    case 0x01: b->dst = (b->dst & 0x100FFu) | ((uint32_t)v << 8); break;
    case 0x02: b->dst = (b->dst & 0x0FFFFu) | ((uint32_t)(v & 1) << 16); break;
    case 0x03: b->dbit = v & 7; break;
    case 0x04: b->src = (b->src & 0x1FF00u) | v; break;
    case 0x05: b->src = (b->src & 0x100FFu) | ((uint32_t)v << 8); break;
    case 0x06: b->src = (b->src & 0x0FFFFu) | ((uint32_t)(v & 1) << 16); break;
    case 0x07: b->sbit = v & 7; break;
    case 0x08: b->dpitch = (uint16_t)((b->dpitch & 0xFF00u) | v); break;
    case 0x09: b->dpitch = (uint16_t)((b->dpitch & 0x00FFu) | (v << 8)); break;
    case 0x0A: b->spitch = (uint16_t)((b->spitch & 0xFF00u) | v); break;
    case 0x0B: b->spitch = (uint16_t)((b->spitch & 0x00FFu) | (v << 8)); break;
    case 0x0C: b->wm1 = (uint16_t)((b->wm1 & 0xF00u) | v); break;
    case 0x0D: b->wm1 = (uint16_t)((b->wm1 & 0x0FFu) | ((v & 15) << 8)); break;
    case 0x0E: b->hm1 = (uint16_t)((b->hm1 & 0xF00u) | v); break;
    case 0x0F: b->hm1 = (uint16_t)((b->hm1 & 0x0FFu) | ((v & 15) << 8)); break;
    case 0x10: b->rop = v & 15; break;
    case 0x11:
        b->smode = v & 3;
        b->rev   = (v >> 2) & 1;
        b->line  = (v >> 3) & 1;
        b->ymaj  = (v >> 4) & 1;
        break;
    case 0x12: b->k = v; break;
    case 0x13: b->pat = (b->pat & 0x3FE0u) | (v >> 3); break;
    case 0x14: b->pat = (b->pat & 0x201Fu) | ((uint32_t)v << 5); break;
    case 0x15: b->pat = (b->pat & 0x1FFFu) | ((uint32_t)(v & 1) << 13); break;
    case 0x16: b->phase = v & 7; break;
    default: break;             /* an index above 22 writes nothing */
    }
}

static uint8_t reg_read(const VEBRA_BLT_t *b, unsigned idx)
{
    switch (idx) {
    case 0x00: return (uint8_t)b->dst;
    case 0x01: return (uint8_t)(b->dst >> 8);
    case 0x02: return (uint8_t)(b->dst >> 16);
    case 0x03: return b->dbit;
    case 0x04: return (uint8_t)b->src;
    case 0x05: return (uint8_t)(b->src >> 8);
    case 0x06: return (uint8_t)(b->src >> 16);
    case 0x07: return b->sbit;
    case 0x08: return (uint8_t)b->dpitch;
    case 0x09: return (uint8_t)(b->dpitch >> 8);
    case 0x0A: return (uint8_t)b->spitch;
    case 0x0B: return (uint8_t)(b->spitch >> 8);
    case 0x0C: return (uint8_t)b->wm1;
    case 0x0D: return (uint8_t)(b->wm1 >> 8);
    case 0x0E: return (uint8_t)b->hm1;
    case 0x0F: return (uint8_t)(b->hm1 >> 8);
    case 0x10: return b->rop;
    case 0x11: return (uint8_t)((b->ymaj << 4) | (b->line << 3) | (b->rev << 2) | b->smode);
    case 0x12: return b->k;
    case 0x13: return (uint8_t)((b->pat & 0x1F) << 3);
    case 0x14: return (uint8_t)(b->pat >> 5);
    case 0x15: return (uint8_t)(b->pat >> 13);
    case 0x16: return b->phase;
    default:   return 0;
    }
}

/* ---------------------------------------------------------------------- */
/* the access of the state machine to the RAM                              */
/* ---------------------------------------------------------------------- */

static void bus_read(VEBRA_BLT_t *b, uint32_t addr)
{
    b->baddr  = addr & A17;
    b->rdword = b->mem.read32(b->mem.ctx, b->baddr >> 2);
}

static uint8_t rd_lane(const VEBRA_BLT_t *b)
{
    return (uint8_t)(b->rdword >> (8 * (b->baddr & 3)));
}

static uint8_t rop8(unsigned tt, uint8_t s, uint8_t d)
{
    unsigned i, r = 0;
    for (i = 0; i < 8; i++)
        r |= ((tt >> ((((s >> i) & 1) << 1) | ((d >> i) & 1))) & 1) << i;
    return (uint8_t)r;
}

/* ---------------------------------------------------------------------- */
/* derived values (the wires of blitter.v)                                 */
/* ---------------------------------------------------------------------- */

static int is_copy(const VEBRA_BLT_t *b) { return (b->smode & 2) && !b->line; }
static unsigned dbx(const VEBRA_BLT_t *b) { return b->line ? b->lb : b->dbit; }
static unsigned nbm1(const VEBRA_BLT_t *b) { return (b->tot >> 3) & 0x3FF; }
static int extra(const VEBRA_BLT_t *b) { return is_copy(b) && b->shamt != 0; }
static int dst_indep(const VEBRA_BLT_t *b)
{
    return ((b->rop & 1) == ((b->rop >> 1) & 1)) && (((b->rop >> 2) & 1) == ((b->rop >> 3) & 1));
}
static uint32_t sx16(uint16_t v) { return (uint32_t)(int32_t)(int16_t)v & A17; }

/* write mask of the byte at (cnt, first) */
static uint8_t m_comb(const VEBRA_BLT_t *b)
{
    int is_last = (b->cnt == 0);
    int pos_left = b->rev ? is_last : b->first;
    int pos_right = b->rev ? b->first : is_last;
    return (uint8_t)((pos_left ? b->lmask : 0xFF) & (pos_right ? b->rmask : 0xFF));
}

static int fast_comb(const VEBRA_BLT_t *b)
{
    int aligned = b->rev ? ((b->da & 3) == 3) : ((b->da & 3) == 0);
    return !is_copy(b) && dst_indep(b) && m_comb(b) == 0xFF && aligned && (b->cnt >> 2) != 0;
}

/* ---------------------------------------------------------------------- */
/* issue_*: the tasks of blitter.v                                         */
/* ---------------------------------------------------------------------- */

static void issue_src(VEBRA_BLT_t *b)
{
    bus_read(b, b->sa);
    b->sa = (b->sa + (b->rev ? A17 : 1u)) & A17;
}

static void issue_dst(VEBRA_BLT_t *b)
{
    bus_read(b, b->da);
}

static void issue_pat(VEBRA_BLT_t *b)
{
    bus_read(b, (b->pat << 3) | b->prow);
    b->prow = (b->prow + 1) & 7;
}

static void issue_wr(VEBRA_BLT_t *b, uint8_t d)
{
    int is_last = (b->cnt == 0);
    uint8_t m = b->m_cur;

    b->wdata = (uint8_t)((d & ~m) | (rop8(b->rop, b->fun, d) & m));
    b->baddr = b->da;
    b->mem.write(b->mem.ctx, b->baddr >> 2, b->fast ? 0xFu : (1u << (b->da & 3)), b->wdata);
    if (!b->line)
        b->da = (b->da + (b->rev ? (b->fast ? 0x1FFFCu : A17) : (b->fast ? 4u : 1u))) & A17;
    b->cnt = (uint16_t)((b->cnt - (b->fast ? 4 : 1)) & 0x3FF);
    b->rowdone = (uint8_t)is_last;
    b->first = 0;
}

/* ---------------------------------------------------------------------- */
/* one state of the machine; returns the clocks it takes                   */
/* ---------------------------------------------------------------------- */

static int step(VEBRA_BLT_t *b)
{
    switch (b->state) {

    /* ---- setup: width, shift, masks, first addresses */
    case S_SU0:
        b->tot   = (uint16_t)((b->wm1 + dbx(b)) & 0x1FFF);
        b->shamt = (uint8_t)((b->sbit - b->dbit) & 7);
        b->neg   = b->sbit < b->dbit;
        if (!b->line) b->rows = b->hm1;
        b->prow  = b->phase;
        b->state = S_SU1;
        return 1;
    case S_SU1:
        b->lmask = (uint8_t)(0xFFu >> dbx(b));
        b->rmask = (uint8_t)(0xFFu << (7 - (b->tot & 7)));
        b->nrm1  = (uint16_t)((nbm1(b) + extra(b)) & 0x7FF);
        if (!b->line) b->da = b->dst;
        b->sa    = b->src;
        b->state = S_SU2;
        return 1;
    case S_SU2:
        if (b->rev) {
            b->da = (b->da + nbm1(b)) & A17;
            b->sa = (b->sa + nbm1(b)) & A17;
        } else if (b->neg && is_copy(b)) {
            b->sa = (b->sa + A17) & A17;
        }
        b->state = S_SU3;
        return 1;
    case S_SU3:
        if (b->rev && extra(b) && !b->neg) b->sa = (b->sa + 1) & A17;
        b->state = S_ROW;
        return 1;

    /* ---- start of a row */
    case S_ROW:
        b->cnt   = (uint16_t)nbm1(b);
        b->first = 1;
        if (is_copy(b)) {
            b->prime = (uint8_t)extra(b);
            issue_src(b);
            b->state = S_SRCW;
        } else if ((b->smode & 1) && !b->line) {
            issue_pat(b);
            b->state = S_PATW;
        } else {
            b->fun   = b->k;
            b->state = S_BYTE;
        }
        return 1;

    case S_PATW:
        b->fun   = rd_lane(b);
        b->state = S_BYTE;
        return 2;

    /* ---- fills: flags of the byte, then read / write */
    case S_BYTE:
        b->m_cur    = m_comb(b);
        b->need_dst = !(dst_indep(b) && b->m_cur == 0xFF);
        b->fast     = (uint8_t)fast_comb(b);
        b->state    = S_DEC;
        return 1;

    /* ---- copy: wait for the source byte (the flags are computed meanwhile) */
    case S_SRCW:
        b->m_cur    = m_comb(b);
        b->need_dst = !(dst_indep(b) && b->m_cur == 0xFF);
        b->fast     = 0;
        b->nbyte    = rd_lane(b);
        if (b->prime) {
            b->held  = rd_lane(b);
            b->prime = 0;
            issue_src(b);
        } else if (extra(b)) {
            b->state = S_FUN;
        } else {
            b->fun = rd_lane(b);
            if (b->need_dst) {
                issue_dst(b);
                b->state = S_DSTW;
            } else {
                b->state = S_WRI;
            }
        }
        return 2;

    /* the funnel works on registered bytes: shifted copies only */
    case S_FUN: {
        uint16_t fpair = b->rev ? (uint16_t)((b->nbyte << 8) | b->held)
                                : (uint16_t)((b->held << 8) | b->nbyte);
        uint16_t fshifted = (uint16_t)(fpair << b->shamt);

        b->fun  = (uint8_t)(fshifted >> 8);
        b->held = b->nbyte;
        if (b->need_dst) {
            issue_dst(b);
            b->state = S_DSTW;
        } else {
            b->state = S_WRI;
        }
        return 1;
    }

    case S_DEC:
        if (b->need_dst) {
            issue_dst(b);
            b->state = S_DSTW;
        } else {
            b->state = S_WRI;
        }
        return 1;

    case S_DSTW:
        issue_wr(b, rd_lane(b));
        b->state = S_WRW;
        return 2;

    case S_WRI:
        issue_wr(b, 0x00);
        b->state = S_WRW;
        return 1;

    case S_WRW:
        if (b->rowdone) {
            b->state = S_RE0;
        } else if (is_copy(b)) {
            issue_src(b);
            b->state = S_SRCW;
        } else {
            b->state = S_BYTE;
        }
        return 2;

    /* ---- end of a row: next row addresses */
    case S_RE0:
        if (b->rows == 0) {
            if (b->lact) {
                b->state = S_LNX;                   /* a list goes on */
            } else {
                b->done_pulse = 1;
                b->state = S_IDLE;
            }
        } else if (b->line) {
            b->rows  = (uint16_t)(b->rows - 1);     /* the major steps left */
            b->state = S_LA;
        } else {
            b->rows  = (uint16_t)(b->rows - 1);
            b->da    = (b->da + sx16(b->dpitch)) & A17;
            b->sa    = (b->sa + sx16(b->spitch)) & A17;
            b->state = S_RE1;
        }
        return 1;
    case S_RE1:
        b->da = (b->da + (b->rev ? nbm1(b) : (~nbm1(b) & A17))) & A17;
        b->sa = (b->sa + (b->rev ? b->nrm1 : (~(uint32_t)b->nrm1 & A17))) & A17;
        b->state = S_RE2;
        return 1;
    case S_RE2:
        if (b->rev) {
            b->da = (b->da + 1) & A17;
            b->sa = (b->sa + 1) & A17;
        }
        b->state = S_ROW;
        return 1;

    /* ---- line: first pixel setup, then Bresenham steps between the 1-pixel blits */
    case S_LS0:                                     /* every GO passes here */
        b->lb    = b->dbit;
        b->rows  = b->hm1;
        b->err   = (uint16_t)((b->hm1 >> 1) & 0x1FF);
        b->da    = b->dst;
        b->state = S_SU0;
        return 1;
    case S_LA:                                      /* err += M */
        b->err   = (uint16_t)((b->err + (b->spitch & 0x3FF)) & 0x7FF);
        b->state = S_LB;
        return 1;
    case S_LB: {                                    /* err >= L: err -= L, and the minor axis steps */
        uint32_t lsum = (b->err + (~(uint32_t)(b->hm1 & 0x3FF) & 0xFFFu) + 1u) & 0xFFFu;

        b->minor = !((lsum >> 11) & 1);
        if (b->minor) b->err = (uint16_t)(lsum & 0x7FF);
        b->state = S_LC;
        return 1;
    }
    case S_LC:                                      /* x step: the bit, and the byte when the bit wraps */
        if (b->ymaj ? b->minor : 1) {
            if (b->rev ? (b->lb == 0) : (b->lb == 7))
                b->da = (b->da + (b->rev ? A17 : 1u)) & A17;
            b->lb = (uint8_t)((b->lb + (b->rev ? 7 : 1)) & 7);
        }
        b->state = S_LD;
        return 1;
    case S_LD:                                      /* y step: the next row */
        if (b->ymaj ? 1 : b->minor) b->da = (b->da + sx16(b->dpitch)) & A17;
        b->state = S_SU0;
        return 1;

    /* ---- command list: read an entry (4 bytes, one bus read), write the register, GO, END */
    case S_LF0:
        bus_read(b, (uint32_t)b->lp << 2);
        b->lp    = (uint16_t)((b->lp + 1) & 0x7FFF);
        b->state = S_LF1;
        return 1;
    case S_LF1:
        b->idx   = (uint8_t)(b->rdword & 63);       /* the index of the entry loads at once */
        b->lgo   = (uint8_t)((b->rdword >> 7) & 1);
        b->lend  = (uint8_t)((b->rdword >> 6) & 1);
        b->nbyte = (uint8_t)(b->rdword >> 8);
        b->state = S_LF2;
        return 2;
    case S_LF2:
        reg_write(b, b->idx, b->nbyte);
        b->state = b->lgo ? S_LS0 : S_LNX;
        return 1;
    case S_LNX:
        if (b->lend) {
            b->lact       = 0;
            b->done_pulse = 1;
            b->state      = S_IDLE;
        } else {
            b->state = S_LF0;
        }
        return 1;

    default:
        b->state = S_IDLE;
        return 1;
    }
}

/* ---------------------------------------------------------------------- */
/* the window of the CPU, and the one of the desktop                       */
/* ---------------------------------------------------------------------- */

static int busy(const VEBRA_BLT_t *b) { return b->state != S_IDLE; }

/* the writes of the CPU window; the desktop makes the same ones */
static void win_write(VEBRA_BLT_t *b, unsigned reg, uint8_t v)
{
    switch (reg) {
    case 0x1B:
        if (!busy(b)) b->idx = v & 63;
        break;
    case 0x1C:
        if (!busy(b)) {
            reg_write(b, b->idx, v);
            b->idx = (b->idx + 1) & 63;
        }
        break;
    case 0x1D:
        if (v & 2) {                                /* ABORT, also when BUSY */
            b->state = S_IDLE;
            b->lact  = 0;
        } else if (!busy(b)) {
            if (v & 1) {
                b->state = S_LS0;
            } else if (v & 4) {
                b->lact  = 1;
                b->lp    = (uint16_t)((b->dst >> 2) & 0x7FFF);
                b->state = S_LF0;
            }
        }
        break;
    default:
        break;
    }
}

void VEBRA_BLT_Write(VEBRA_BLT_t *b, unsigned reg, uint8_t value)
{
    if (b->boot) return;                            /* BUSY until the desktop is painted: the CPU is ignored */
    win_write(b, reg, value);
}

uint8_t VEBRA_BLT_Read(VEBRA_BLT_t *b, unsigned reg)
{
    switch (reg) {
    case 0x1B:
        return b->idx;
    case 0x1C: {
        uint8_t v = reg_read(b, b->idx);
        if (!b->boot) b->idx = (b->idx + 1) & 63;   /* every read steps the index, BUSY or not */
        return v;
    }
    case 0x1D:
        return VEBRA_BLT_Busy(b) ? 0x80 : 0x00;
    default:
        return 0;
    }
}

int VEBRA_BLT_Busy(const VEBRA_BLT_t *b)
{
    return busy(b) || b->boot != 0;
}

/* ---------------------------------------------------------------------- */
/* power-on desktop (boot_desktop.v)                                       */
/* ---------------------------------------------------------------------- */

/* the 19 values of blitter registers 00-12 of the first blit */
static uint8_t boot_regval(unsigned i)
{
    switch (i) {
    case 8:  return 0xA0;                           /* DPITCH = 160: every second row */
    case 12: return 0x7F;                           /* WM1 = 639 */
    case 13: return 0x02;
    case 14: return 0xEF;                           /* HM1 = 239: 240 rows */
    case 16: return 0x0C;                           /* ROP = copy */
    case 18: return 0xAA;                           /* K */
    default: return 0x00;
    }
}

/* One phase of the desktop, with the blitter idle: the writes the module makes through the
 * window (a write every 2 clocks), then GO; and at the end of the second blit it is done. */
static unsigned boot_phase(VEBRA_BLT_t *b)
{
    unsigned i;

    switch (b->boot) {
    case 1:
        win_write(b, 0x1B, 0x00);
        for (i = 0; i < 19; i++) win_write(b, 0x1C, boot_regval(i));
        win_write(b, 0x1D, 0x01);
        b->now += 2 * 21;
        b->boot = 2;
        break;
    case 2:
        b->boot = 3;
        break;
    case 3:
        win_write(b, 0x1B, 0x00);
        win_write(b, 0x1C, 0x50);                   /* DST = 80: row 1 */
        win_write(b, 0x1B, 0x12);
        win_write(b, 0x1C, 0x55);                   /* K */
        win_write(b, 0x1D, 0x01);
        b->now += 2 * 5;
        b->boot = 4;
        break;
    default:
        b->boot = 0;
        return VEBRA_BLT_EV_BOOT;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */

void VEBRA_BLT_Init(VEBRA_BLT_t *b, const VEBRA_BLT_mem_t *mem, uint64_t now)
{
    memset(b, 0, sizeof *b);
    b->mem  = *mem;
    b->now  = now;
    b->rop  = 0x0C;
    b->boot = 1;
}

unsigned VEBRA_BLT_Run(VEBRA_BLT_t *b, uint64_t until)
{
    unsigned ev = 0;

    for (;;) {
        if (b->state != S_IDLE) {
            if (b->now >= until) break;
            b->now += (uint64_t)step(b);
            if (b->done_pulse) {
                b->done_pulse = 0;
                if (!b->boot) ev |= VEBRA_BLT_EV_DONE;   /* no interrupt for the desktop */
            }
        } else if (b->boot) {
            if (b->now >= until) break;
            ev |= boot_phase(b);
        } else {
            if (b->now < until) b->now = until;
            break;
        }
    }
    return ev;
}

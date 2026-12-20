/*
 * veraqd.c - the QuickDraw engine of the VERAQD (VERA bitstream qd-0.1), as a clocked machine.
 * See veraqd.h.  This is qde_core.v + qde_sys.v (test/qde_iss.h of VERA_ATARI_PBI is the specification of
 * the instructions) with the clock cost of every instruction and of every wait of the I/O unit.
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

#include <string.h>

#include "veraqd.h"

/* clocks of the I/O unit (qde_sys.v), counted from the D clock of the instruction: D, X (the request,
 * S_IDLE), the states of the unit, ACK */
#define IO_CLOCKS      3                /* a port that answers at once: D, X, ACK */
#define IO_GETB_CLOCKS 4                /* S_IDLE, S_G0, ACK */
#define IO_GETW_CLOCKS 7                /* S_IDLE, S_G0, S_G1, S_G3, S_G2, ACK */
#define IO_PUTW_CLOCKS 4                /* S_IDLE, S_P2, ACK */
#define IO_BDATW_CLOCKS 5               /* S_IDLE, S_B2 x 2, ACK */
#define IO_GO_CLOCKS   6                /* S_IDLE, S_BW until BUSY shows (a few clocks), ACK */
#define IO_GO_START    2                /* the blitter has the GO this many clocks into the instruction */

static unsigned cmd_count(const VERAQD_t *q) { return (q->cmd_wr - q->cmd_rd) & 1023u; }
static unsigned res_count(const VERAQD_t *q) { return (q->res_wr - q->res_rd) & 1023u; }

static void flags_nz(VERAQD_t *q, uint16_t x)
{
    q->z = (x == 0);
    q->n = (x >> 15) & 1;
}

static int cond(const VERAQD_t *q, int cc)
{
    switch (cc) {
    case 0: return 1;
    case 1: return q->z;
    case 2: return !q->z;
    case 3: return q->c;
    case 4: return !q->c;
    case 5: return q->n;
    case 6: return !q->n;
    case 7: return q->v;
    case 8: return !q->v;
    case 9: return q->c && !q->z;
    case 10: return !q->c || q->z;
    case 11: return q->n == q->v;
    case 12: return q->n != q->v;
    case 13: return !q->z && q->n == q->v;
    case 14: return q->z || q->n != q->v;
    default: return 0;
    }
}

static void add(VERAQD_t *q, uint16_t a, uint16_t b, int cin, uint16_t *res)
{
    uint32_t s = (uint32_t)a + b + (uint32_t)cin;

    *res = (uint16_t)s;
    q->c = (int)(s >> 16);
    q->v = (int)(((~(a ^ b) & (a ^ s)) >> 15) & 1);
    flags_nz(q, *res);
}

static void sub(VERAQD_t *q, uint16_t a, uint16_t b, int cin, uint16_t *res)    /* a + ~b + cin */
{
    uint16_t nb = (uint16_t)~b;
    uint32_t s = (uint32_t)a + nb + (uint32_t)cin;

    *res = (uint16_t)s;
    q->c = (int)(s >> 16);
    q->v = (int)(((~(a ^ nb) & (a ^ s)) >> 15) & 1);
    flags_nz(q, *res);
}

/* ---------------------------------------------------------------------- */
/* the blitter and the RAM                                                  */
/* ---------------------------------------------------------------------- */

/* the blitter up to the time of the engine */
static void blt_sync(VERAQD_t *q)
{
    VEBRA_BLT_Run(&q->blt, q->now);
}

/* Wait (clock by clock) until the blitter is free; 0 when `until` came first. */
static int blt_wait_free(VERAQD_t *q, uint64_t until)
{
    blt_sync(q);
    while (VEBRA_BLT_Busy(&q->blt)) {
        if (q->now >= until)
            return 0;
        q->now++;
        VEBRA_BLT_Run(&q->blt, q->now);
    }
    return 1;
}

static uint8_t ram_read(VERAQD_t *q, uint32_t a)
{
    a &= 0x1FFFFu;
    return (uint8_t)(q->mem.read32(q->mem.ctx, a >> 2) >> (8u * (a & 3u)));
}

static void ram_write(VERAQD_t *q, uint32_t a, uint8_t v)
{
    a &= 0x1FFFFu;
    q->mem.write(q->mem.ctx, a >> 2, 1u << (a & 3u), v);
}

/* the blitter window the engine writes through (eb_wr): a write of $1B / $1C / $1D */
static void win_write(VERAQD_t *q, unsigned reg, uint8_t v)
{
    VEBRA_BLT_Write(&q->blt, reg, v);
}

/* ---------------------------------------------------------------------- */
/* power-on, restart                                                        */
/* ---------------------------------------------------------------------- */

static void core_reset(VERAQD_t *q)
{
    q->pc = 0;
    q->sp = 0;
    q->c = q->v = 0;
    q->z = q->n = 0;                    /* zres = 1 */
    q->mh = 0;
    q->asleep = 0;
    q->idle = 0;
    q->sn = 0;                          /* a restart ends a list and a record */
    q->rec = 0; q->rov = 0; q->rlim = 0;
}

void VERAQD_Init(VERAQD_t *q, const VEBRA_BLT_mem_t *mem, const uint16_t *fw, uint64_t now, int nodesk)
{
    uint16_t keep[VERAQD_PM_SIZE];

    if (fw == NULL)
        memcpy(keep, q->pm, sizeof keep);
    memset(q, 0, sizeof *q);
    if (fw != NULL)
        memcpy(q->pm, fw, sizeof q->pm);
    else
        memcpy(q->pm, keep, sizeof q->pm);
    q->mem = *mem;
    q->now = now;
    q->nodesk = nodesk;
    VEBRA_BLT_Init(&q->blt, mem, now);
    q->blt.boot = 0;                    /* the desktop is painted by the firmware, not by boot_desktop.v */
    core_reset(q);
    q->col0 = 0xFFFu;
    q->col1 = 0x000u;
}

/* ---------------------------------------------------------------------- */
/* one instruction                                                          */
/* ---------------------------------------------------------------------- */

/* Executes the instruction at pc if it can complete before `until`.  Returns 0: done (q->now has
 * moved); 1: it cannot complete yet (the engine waits for the CPU or for the blitter: q->asleep or
 * q->now == until), no side effect has happened. */
static int step(VERAQD_t *q, uint64_t until, unsigned *ev)
{
    uint16_t ir = q->pm[q->pc & (VERAQD_PM_SIZE - 1)];
    int op = ir >> 12, rd = (ir >> 8) & 15, ra = (ir >> 4) & 15, fn = ir & 15, i8 = ir & 255;
    uint16_t a = q->r[rd], b = q->r[ra], res = 0;
    uint16_t npc = (uint16_t)((q->pc + 1) & (VERAQD_PM_SIZE - 1));
    int wr = 0, clocks = 2;

    switch (op) {
    case 0:
        switch (fn) {
        case 0: res = b; wr = 1; break;
        case 1: add(q, a, b, 0, &res); wr = 1; break;
        case 2: add(q, a, b, q->c, &res); wr = 1; break;
        case 3: sub(q, a, b, 1, &res); wr = 1; break;
        case 4: sub(q, a, b, q->c, &res); wr = 1; break;
        case 5: res = a & b; flags_nz(q, res); wr = 1; break;
        case 6: res = a | b; flags_nz(q, res); wr = 1; break;
        case 7: res = a ^ b; flags_nz(q, res); wr = 1; break;
        case 8: sub(q, a, b, 1, &res); break;
        case 9: res = a & b; flags_nz(q, res); break;
        case 10: res = (int16_t)a < (int16_t)b ? a : b; flags_nz(q, res); wr = 1; break;
        case 11: res = (int16_t)a > (int16_t)b ? a : b; flags_nz(q, res); wr = 1; break;
        case 12: { uint32_t p = (uint32_t)a * b; res = (uint16_t)p; q->mh = (uint16_t)(p >> 16); wr = 1; clocks = 3; break; }
        case 13: res = q->mh; wr = 1; break;
        case 14: sub(q, 0, b, 1, &res); wr = 1; break;
        case 15: res = (uint16_t)~b; flags_nz(q, res); wr = 1; break;
        }
        break;
    case 1: {
        int cnt = ra;               /* the register forms use the low 4 bits of the register */

        switch (fn) {
        case 0: case 1: case 2:
            cnt = b & 15;
            res = a;
            if (cnt) {
                if (fn == 0) { q->c = (a >> (16 - cnt)) & 1; res = (uint16_t)(a << cnt); }
                else if (fn == 1) { q->c = (a >> (cnt - 1)) & 1; res = (uint16_t)(a >> cnt); }
                else { q->c = (a >> (cnt - 1)) & 1; res = (uint16_t)((int16_t)a >> cnt); }
            }
            flags_nz(q, res); wr = 1; break;
        case 4: case 5: case 6:
            res = a;
            if (cnt) {
                if (fn == 4) { q->c = (a >> (16 - cnt)) & 1; res = (uint16_t)(a << cnt); }
                else if (fn == 5) { q->c = (a >> (cnt - 1)) & 1; res = (uint16_t)(a >> cnt); }
                else { q->c = (a >> (cnt - 1)) & 1; res = (uint16_t)((int16_t)a >> cnt); }
            }
            flags_nz(q, res); wr = 1; break;
        case 7: res = (uint16_t)((a << 8) | (a >> 8)); wr = 1; break;
        case 8: res = (uint16_t)(int16_t)(int8_t)(a & 255); flags_nz(q, res); wr = 1; break;
        case 9: res = a & 255; flags_nz(q, res); wr = 1; break;
        case 10: res = (uint16_t)((a >> 1) | (q->c << 15)); q->c = a & 1; flags_nz(q, res); wr = 1; break;
        case 11: res = (uint16_t)((a << 1) | q->c); q->c = a >> 15; flags_nz(q, res); wr = 1; break;
        default: break;
        }
        break;
    }
    case 2: res = (uint16_t)i8; wr = 1; break;
    case 3: res = (uint16_t)((i8 << 8) | (a & 255)); wr = 1; break;
    case 4: add(q, a, (uint16_t)(int16_t)(int8_t)i8, 0, &res); wr = 1; break;
    case 5: sub(q, a, (uint16_t)(int16_t)(int8_t)i8, 1, &res); break;
    case 6: res = a & (uint16_t)i8; flags_nz(q, res); wr = 1; break;
    case 7: res = q->dm[(b + fn) & (VERAQD_DM_SIZE - 1)]; wr = 1; clocks = 3; break;
    case 8: q->dm[(b + fn) & (VERAQD_DM_SIZE - 1)] = a; break;
    case 9: if (cond(q, rd)) npc = (uint16_t)((q->pc + 1 + (int8_t)i8) & (VERAQD_PM_SIZE - 1)); break;
    case 10: npc = ir & 0xFFF; break;
    case 11: q->stk[q->sp & 7] = npc; q->sp = (q->sp + 1) & 7; npc = ir & 0xFFF; break;
    case 12: {
        int out = (ir >> 7) & 1, wide = (ir >> 6) & 1, port = ir & 63;

        if (!out) {
            clocks = IO_CLOCKS;
            switch (port) {
            case 0: case 1: {
                unsigned need = wide ? 2u : 1u;

                if (q->sn) {                            /* a list: the byte comes from the VRAM (EXEC_LIST) */
                    if (!blt_wait_free(q, until))
                        return 1;
                    q->idle = 0;
                    res = ram_read(q, q->sa);
                    q->sa = (q->sa + 1u) & 0x1FFFFu;
                    if (q->sn) q->sn--;
                    clocks = IO_CLOCKS + VERAQD_VRAM_CLOCKS;
                    if (wide) {
                        res |= (uint16_t)(ram_read(q, q->sa) << 8);
                        q->sa = (q->sa + 1u) & 0x1FFFFu;
                        if (q->sn) q->sn--;
                        clocks += VERAQD_VRAM_CLOCKS + 2;
                    }
                    wr = 1;
                    break;
                }
                if (cmd_count(q) < need) {
                    if (port == 1 && !wide) {           /* the command loop: idle when the blitter is free */
                        if (!blt_wait_free(q, until))
                            return 1;
                        if (!q->idle) {
                            q->idle = 1;
                            *ev |= VERAQD_EV_IRQ;       /* idle_rise */
                        }
                    }
                    q->asleep = 1;
                    return 1;
                }
                if (q->rec && !blt_wait_free(q, until))   /* the record writes the VRAM: the blitter must be free */
                    return 1;
                q->idle = 0;
                res = q->cmd[q->cmd_rd & (VERAQD_FIFO - 1)];
                q->cmd_rd = (q->cmd_rd + 1) & 1023u;
                if (wide) {
                    res |= (uint16_t)(q->cmd[q->cmd_rd & (VERAQD_FIFO - 1)] << 8);
                    q->cmd_rd = (q->cmd_rd + 1) & 1023u;
                }
                clocks = wide ? IO_GETW_CLOCKS : IO_GETB_CLOCKS;
                if (q->rec) {
                    if (q->rn >= q->rlim) { q->rec = 0; q->rov = 1; }       /* it does not fit: the record stops, the byte is not written */
                    else {
                        ram_write(q, q->ra, (uint8_t)res);
                        q->ra = (q->ra + 1u) & 0x1FFFFu; q->rn++;
                        clocks += VERAQD_VRAM_CLOCKS + 1;
                    }
                }
                if (q->rec && wide) {
                    if (q->rn >= q->rlim) { q->rec = 0; q->rov = 1; }
                    else {
                        ram_write(q, q->ra, (uint8_t)(res >> 8));
                        q->ra = (q->ra + 1u) & 0x1FFFFu; q->rn++;
                        clocks += VERAQD_VRAM_CLOCKS + 1;
                    }
                }
                wr = 1;
                break;
            }
            case 2: res = (uint16_t)cmd_count(q); wr = 1; break;
            case 3:
                if (!blt_wait_free(q, until))
                    return 1;
                res = ram_read(q, q->va);
                q->va = (q->va + (uint32_t)q->vinc) & 0x1FFFFu;
                clocks = IO_CLOCKS + VERAQD_VRAM_CLOCKS;
                wr = 1;
                break;
            case 4:
                blt_sync(q);
                res = VEBRA_BLT_Busy(&q->blt) ? 0x80 : 0x00;
                wr = 1;
                break;
            case 5: res = q->scan & 0x1FFu; wr = 1; break;
            case 6: res = (uint16_t)((q->nodesk ? 0x8000u : 0u) | 1u); wr = 1; break;
            case 7: res = q->rov ? 1u : q->rn; wr = 1; break;
            default: res = 0; wr = 1; break;
            }
        } else {
            clocks = IO_CLOCKS;
            switch (port) {
            case 0: {
                unsigned need = wide ? 2u : 1u;

                if (res_count(q) + need > VERAQD_FIFO) {    /* the answer FIFO is full: the CPU has to read */
                    q->asleep = 1;
                    return 1;
                }
                q->res[q->res_wr & (VERAQD_FIFO - 1)] = (uint8_t)a;
                q->res_wr = (q->res_wr + 1) & 1023u;
                if (wide) {
                    q->res[q->res_wr & (VERAQD_FIFO - 1)] = (uint8_t)(a >> 8);
                    q->res_wr = (q->res_wr + 1) & 1023u;
                    clocks = IO_PUTW_CLOCKS;
                }
                break;
            }
            case 1: q->va = (q->va & 0x10000u) | a; break;
            case 16: q->sa = (q->sa & 0x10000u) | a; break;
            case 17: q->sa = (q->sa & 0xFFFFu) | ((uint32_t)(a & 1u) << 16); break;
            case 18: q->sn = (uint16_t)a; break;
            case 19: q->ra = (q->ra & 0x10000u) | a; q->rn = 0; q->rov = 0; break;
            case 20: q->ra = (q->ra & 0xFFFFu) | ((uint32_t)(a & 1u) << 16); q->rec = (a >> 1) & 1; break;
            case 21: q->rlim = a; break;
            case 2: {
                static const int step_of[4] = { 0, 1, -1, 2 };

                q->va = (q->va & 0xFFFFu) | ((uint32_t)(a & 1u) << 16);
                q->vinc = step_of[(a >> 1) & 3];
                break;
            }
            case 3:
                if (!blt_wait_free(q, until))
                    return 1;
                ram_write(q, q->va, (uint8_t)a);
                q->va = (q->va + (uint32_t)q->vinc) & 0x1FFFFu;
                clocks = IO_CLOCKS + VERAQD_VRAM_CLOCKS;
                break;
            case 4:
                if (!blt_wait_free(q, until))
                    return 1;
                win_write(q, 0x1B, (uint8_t)(a & 63));
                break;
            case 5:
                if (!blt_wait_free(q, until))
                    return 1;
                win_write(q, 0x1C, (uint8_t)a);
                if (wide) {
                    win_write(q, 0x1C, (uint8_t)(a >> 8));
                    clocks = IO_BDATW_CLOCKS;
                }
                break;
            case 6:
                if (!blt_wait_free(q, until))
                    return 1;
                win_write(q, 0x1D, (uint8_t)(a & 1));
                if (a & 1) {
                    q->blt.now = q->now + IO_GO_START;     /* the blitter has the GO a little into the instruction */
                    clocks = IO_GO_CLOCKS;
                }
                break;
            case 7: *ev |= VERAQD_EV_IRQ; break;
            case 8: q->cur_x = a & 0x7FFu; break;
            case 9: q->cur_y = a & 0x7FFu; break;
            case 10: q->cur_ptr = a & 0x7FFFu; break;
            case 11: q->cur_en = a & 1; break;
            case 12: q->col0 = a & 0xFFFu; break;
            case 13: q->col1 = a & 0xFFFu; break;
            case 14: q->vctl = a & 3; q->vctl_we = 1; *ev |= VERAQD_EV_VCTL; break;
            case 15: q->fb_base = a & 0x7FFFu; break;
            default: break;
            }
        }
        break;
    }
    case 13:
        switch (fn) {
        case 0: q->sp = (q->sp - 1) & 7; npc = q->stk[q->sp]; clocks = 3; break;
        case 1: npc = b & 0xFFF; break;
        case 2: res = q->pm[b & (VERAQD_PM_SIZE - 1)]; wr = 1; clocks = 3; break;
        case 3: q->stk[q->sp & 7] = npc; q->sp = (q->sp + 1) & 7; npc = b & 0xFFF; break;
        default: break;
        }
        break;
    case 14: res = q->dm[i8]; wr = 1; clocks = 3; break;
    case 15: q->dm[i8] = a; break;
    }
    if (wr)
        q->r[rd] = res;
    q->pc = npc;
    q->now += (uint64_t)clocks;
    return 0;
}

/* ---------------------------------------------------------------------- */

unsigned VERAQD_Run(VERAQD_t *q, uint64_t until)
{
    unsigned ev = 0;

    while (q->now < until) {
        if (q->halt || q->asleep)
            break;
        if (step(q, until, &ev))
            break;
    }
    if (q->now < until && (q->halt || q->asleep))
        q->now = until;                 /* the engine sleeps: the time goes on */
    VEBRA_BLT_Run(&q->blt, until);
    return ev;
}

int VERAQD_Busy(const VERAQD_t *q)
{
    return !q->idle && !q->halt;
}

/* ---------------------------------------------------------------------- */
/* the registers $0D-$1D                                                    */
/* ---------------------------------------------------------------------- */

void VERAQD_Write(VERAQD_t *q, unsigned reg, uint8_t v)
{
    switch (reg) {
    case 0x0D:                          /* QD_FIFO: a byte of the command stream (lost when the FIFO is full) */
        if (cmd_count(q) < VERAQD_FIFO) {
            q->cmd[q->cmd_wr & (VERAQD_FIFO - 1)] = v;
            q->cmd_wr = (q->cmd_wr + 1) & 1023u;
        }
        q->idle = 0;
        q->asleep = 0;
        break;
    case 0x0E:                          /* QD_CTRL */
        q->halt = v & 1;
        if (v & 2) {                    /* RESTART: the engine starts at 0, both FIFOs are emptied */
            q->cmd_wr = q->cmd_rd = 0;
            q->res_wr = q->res_rd = 0;
            core_reset(q);
        }
        if (v & 4)                      /* CLEAR_RESULT */
            q->res_wr = q->res_rd = 0;
        q->asleep = 0;
        break;
    case 0x11: q->fw_addr = (q->fw_addr & 0xF00u) | v; break;
    case 0x12: q->fw_addr = (q->fw_addr & 0x0FFu) | ((unsigned)(v & 15) << 8); break;
    case 0x13: q->fw_lo = v; break;
    case 0x14:
        q->pm[q->fw_addr & (VERAQD_PM_SIZE - 1)] = (uint16_t)(q->fw_lo | (unsigned)v << 8);
        q->fw_addr = (q->fw_addr + 1) & 0xFFFu;
        break;
    case 0x15: q->cur_en = v & 1; break;
    case 0x16: q->cur_x = (q->cur_x & 0x700) | v; break;
    case 0x17: q->cur_x = (q->cur_x & 0x0FF) | ((unsigned)(v & 7) << 8); break;
    case 0x18: q->cur_y = (q->cur_y & 0x700) | v; break;
    case 0x19: q->cur_y = (q->cur_y & 0x0FF) | ((unsigned)(v & 7) << 8); break;
    case 0x1B: case 0x1C: case 0x1D:    /* the blitter window: the CPU's while the engine is halted */
        if (q->halt) {
            blt_sync(q);
            VEBRA_BLT_Write(&q->blt, reg, v);
        }
        break;
    default:
        break;
    }
}

uint8_t VERAQD_Read(VERAQD_t *q, unsigned reg, int no_side_effects)
{
    unsigned n;

    switch (reg) {
    case 0x0D:                          /* the next byte of the answer */
        if (res_count(q) == 0)
            return 0;
        {
            uint8_t v = q->res[q->res_rd & (VERAQD_FIFO - 1)];

            if (!no_side_effects) {
                q->res_rd = (q->res_rd + 1) & 1023u;
                q->asleep = 0;          /* room for an answer */
            }
            return v;
        }
    case 0x0E: {                        /* QD_STATUS */
        unsigned cmd = cmd_count(q), rc = res_count(q);

        blt_sync(q);
        return (uint8_t)((VERAQD_Busy(q) ? 0x80u : 0u) | (q->halt ? 0x40u : 0u) | (rc ? 0x20u : 0u) |
                         (cmd >= VERAQD_FIFO ? 0x10u : 0u) | (cmd == 0 ? 0x08u : 0u) |
                         (rc >= VERAQD_FIFO ? 0x04u : 0u) | (VEBRA_BLT_Busy(&q->blt) ? 0x02u : 0u));
    }
    case 0x0F:                          /* QD_FREE */
        n = VERAQD_FIFO - 1u - (cmd_count(q) & 511u);
        if (cmd_count(q) >= VERAQD_FIFO) return 0;
        return (uint8_t)(n > 255u ? 255u : n);
    case 0x10:                          /* QD_RCOUNT */
        n = res_count(q);
        return (uint8_t)(n > 255u ? 255u : n);
    case 0x11: return (uint8_t)q->fw_addr;
    case 0x12: return (uint8_t)(q->fw_addr >> 8);
    case 0x15: return (uint8_t)q->cur_en;
    case 0x16: return (uint8_t)q->cur_x;
    case 0x17: return (uint8_t)(q->cur_x >> 8);
    case 0x18: return (uint8_t)q->cur_y;
    case 0x19: return (uint8_t)(q->cur_y >> 8);
    case 0x1B: case 0x1C: case 0x1D: {
        uint8_t saved = q->blt.idx, v;

        blt_sync(q);
        v = VEBRA_BLT_Read(&q->blt, reg);
        if (no_side_effects || !q->halt)    /* only the CPU's own reads (engine halted) step the index */
            q->blt.idx = saved;
        return v;
    }
    default:
        return 0;
    }
}

// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * analog_core.h — Core safety guards, firmware pin, mode arbitration,
 * input-guard cooldown, status/command framing, and SHM3 reader for the
 * experimental optional OpenG3 analog module.
 *
 * Fork-only experimental RX-only integration. Untested on device hardware.
 * Default OFF; fails closed on wrong or unknown firmware.
 *
 * Upstream provenance & notices:
 *   - SHM3 shared-memory layout and input-guard cooldown semantics adapted
 *     from AnalG3N (https://codeberg.org/yi5/AnalG3N, commit a6c86166d28973ad95a734866a540ecffa6721be),
 *     licensed under GPL-3.0-or-later, containing MIT-licensed code
 *     Copyright (c) 2026 LAP87 / OpenDJI contributors.
 */

#ifndef OPENG3_ANALOG_CORE_H
#define OPENG3_ANALOG_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Firmware pin: DJI Goggles 3 (e3t_zv902) firmware 01.00.1600 ─────────── */
#define OG_ANALOG_PIN_PRODUCT     "e3t_zv902"
#define OG_ANALOG_PIN_FW          "01.00.1600"
#define OG_ANALOG_PIN_DJI_BUILD   "10.00.67.17"
#define OG_ANALOG_PIN_INCREMENTAL "38460"

/* ── Runtime paths (OpenG3 owns persistence & flags; never a second boot hook) */
#define OG_ANALOG_ENABLE_FLAG     "/data/openg3/analog_enable"
#define OG_ANALOG_DISABLE_FLAG    "/data/openg3/no_analog"
#define OG_OPENG3_KILL_FLAG       "/data/.openg3_disabled"
#define OG_SIM_ACTIVE_FLAG        "/tmp/openg3_sim_on"
#define OG_ANALOG_CMD_PATH        "/data/local/tmp/odji/analog.cmd"
#define OG_ANALOG_STATUS_PATH     "/data/local/tmp/odji/analog.status"
#define OG_ANALOG_SHM3_PATH       "/tmp/odji-sdr-shm.bin"

/* ── Safety timers ──────────────────────────────────────────────────────── */
#define OG_ANALOG_TRIAL_MS        15000LL /* 15 s confirmation trial before auto-revert */
#define OG_ANALOG_COOLDOWN_MS     250LL   /* post-close input suppression cooldown */
#define OG_ANALOG_STALL_MS        3000LL  /* backend frame stall revert threshold */

/* ── Policy / firmware gate ─────────────────────────────────────────────── */
typedef enum {
    OG_ANALOG_GATE_OK = 0,
    OG_ANALOG_GATE_OPT_IN_OFF = 1,
    OG_ANALOG_GATE_OPENG3_DISABLED = 2,
    OG_ANALOG_GATE_NO_ANALOG_FLAG = 3,
    OG_ANALOG_GATE_FW_MISMATCH = 4
} og_analog_gate_t;

/* Fail-closed firmware pin check: requires product == "e3t_zv902" AND
 * build_or_fw in {"01.00.1600", "10.00.67.17"} AND (incremental == NULL ||
 * incremental == "38460"). Any NULL/empty/mismatched product or build fails. */
int og_analog_fw_check(const char *product, const char *build_or_fw,
                       const char *incremental);

/* Evaluate opt-in flag, kill-switches, and firmware gate. Default OFF. */
og_analog_gate_t og_analog_policy_check(int opt_in_enabled,
                                        int openg3_disabled,
                                        int no_analog_flag,
                                        int fw_ok);

/* ── Digital / Analog mode arbitration state machine ────────────────────── */
typedef enum {
    OG_ANALOG_MODE_DIGITAL = 0,
    OG_ANALOG_MODE_TRIAL   = 1,
    OG_ANALOG_MODE_ANALOG  = 2
} og_analog_mode_t;

typedef enum {
    OG_ANALOG_ACT_NONE = 0,
    OG_ANALOG_ACT_ENTER_ANALOG = 1,   /* emit RX-only set-mode analog */
    OG_ANALOG_ACT_REVERT_DIGITAL = 2  /* emit set-mode digital */
} og_analog_action_t;

typedef enum {
    OG_ANALOG_ERR_OK = 0,
    OG_ANALOG_ERR_POLICY_DENIED = -1,
    OG_ANALOG_ERR_ARMED_INTERLOCK = -2,
    OG_ANALOG_ERR_SIM_CONFLICT = -3,
    OG_ANALOG_ERR_INVALID_FREQ = -4,
    OG_ANALOG_ERR_INVALID_STATE = -5
} og_analog_err_t;

typedef struct {
    og_analog_mode_t mode;
    int              policy_ok;
    int              armed;
    int              sim_active;
    char             band;           /* e.g. 'R', 'A', 'B', 'E', 'F' */
    uint8_t          channel;        /* 1..8 */
    uint16_t         freq_mhz;       /* 5300..6000 MHz RX-only */
    int64_t          trial_start_ms;
    int64_t          last_frame_ms;
    uint32_t         reverts;
    uint32_t         enter_count;
} og_analog_arbiter_t;

void og_analog_arbiter_init(og_analog_arbiter_t *arb, int policy_ok);

/* Request switching from DIGITAL into 15 s ANALOG trial.
 * Refuses if !policy_ok, armed != 0, sim_active != 0, or freq out of RX range. */
og_analog_err_t og_analog_request_enter(og_analog_arbiter_t *arb,
                                        char band, uint8_t channel,
                                        uint16_t freq_mhz, int64_t now_ms,
                                        og_analog_action_t *out_action);

/* Confirm an active TRIAL, transitioning to steady ANALOG mode. */
og_analog_err_t og_analog_confirm_trial(og_analog_arbiter_t *arb, int64_t now_ms);

/* Explicit user cancel or teardown: always returns to DIGITAL. */
og_analog_action_t og_analog_revert_digital(og_analog_arbiter_t *arb);

/* Periodic tick: enforces kill-switch, sim_receiver preemption, 15 s trial
 * timeout, and backend frame stall timeout. */
og_analog_action_t og_analog_tick(og_analog_arbiter_t *arb,
                                  int policy_ok, int sim_active,
                                  int64_t now_ms, int64_t latest_frame_ms);

/* ── Input-guard cooldown (adapted from AnalG3N input-guard, GPL-3.0/MIT) ─ */
int og_analog_input_should_suppress(int analog_active, int64_t now_ms,
                                    int64_t *suppress_until_ms,
                                    int64_t cooldown_ms);

/* ── RX-only analog.status parser & analog.cmd formatter ────────────────── */
typedef struct {
    int      armed;       /* sticky-safe: never cleared on truncated/empty parse */
    int      link;
    int      signal_db;
    uint32_t freq_mhz;
    uint32_t mode;        /* 0=digital, 1=analog, 2=scanning */
    uint32_t frames;
    int      valid_fields;
} og_analog_status_t;

/* Merge key=value lines from analog.status into *st.
 * Preserves existing st->armed if the buffer does not contain a valid armed= line. */
int og_analog_status_merge(og_analog_status_t *st, const char *buf, size_t len);

/* Format an RX-only command line for analog.cmd. Rejects invalid freq/band/ch. */
int og_analog_fmt_cmd_enter(char *out, size_t cap, char band,
                            uint8_t channel, uint16_t freq_mhz);
int og_analog_fmt_cmd_digital(char *out, size_t cap);

/* ── SHM3 wire format (adapted from AnalG3N sdr_shm3.h, GPL-3.0/MIT) ────── */
#define OG_SHM3_MAGIC      0x53484d33u /* "3MHS" */
#define OG_SHM3_VERSION    1u
#define OG_SHM3_MAX_W      640u
#define OG_SHM3_MAX_H      576u
#define OG_SHM3_NSLOTS     3u
#define OG_SHM3_OVL_W      640u
#define OG_SHM3_OVL_H      16u

#define OG_SHM3_FMT_FIELD   1u
#define OG_SHM3_FMT_PARITY  2u
#define OG_SHM3_FMT_NEAREST 4u
#define OG_SHM3_FMT_UI      8u

typedef struct {
    volatile uint32_t gen;
    uint32_t          w, h, stride;
    uint32_t          frame_h;
    uint32_t          fmt;
    volatile uint32_t rows_ready;
    uint32_t          reserved0;
    uint64_t          ts_us;
    uint32_t          reserved[6];
} og_shm3_slot_t;

typedef struct {
    /* 0x000 */ uint32_t          magic, version, hdr_size, nslots;
    /* 0x010 */ uint32_t          max_w, max_h, ovl_w, ovl_h;
    /* 0x020 */ volatile uint32_t pub_seq;
                volatile uint32_t commit_seq;
                volatile uint32_t active_slot;
                volatile uint32_t build_slot;
    /* 0x030 */ uint32_t          mode;
                uint32_t          freq_mhz;
                int32_t           signal_db;
                uint32_t          ant_sel;
    /* 0x040 */ uint32_t          hsync_score;
                uint32_t          flags;
                uint32_t          hud_meta;
                uint32_t          present_mode;
    /* 0x050 */ uint32_t          scaler_mode;
                volatile uint32_t ovl_gen;
                uint64_t          frame_ts_us;
    /* 0x060 */ uint32_t          reserved[8];
    /* 0x080 */ og_shm3_slot_t    slot[OG_SHM3_NSLOTS];
    /* 0x140 */ uint32_t          reserved2[48];
    /* 0x200 */ uint32_t          ovl[OG_SHM3_OVL_W * OG_SHM3_OVL_H];
    /* 0xa200 */ uint32_t         pixels[OG_SHM3_NSLOTS][OG_SHM3_MAX_W * OG_SHM3_MAX_H];
} og_shm3_t;

_Static_assert(sizeof(og_shm3_slot_t) == 64, "og_shm3_slot_t != 64 B");
_Static_assert(__builtin_offsetof(og_shm3_t, slot) == 0x80, "og_shm3_t.slot offset");
_Static_assert(__builtin_offsetof(og_shm3_t, ovl) == 0x200, "og_shm3_t.ovl offset");
_Static_assert(__builtin_offsetof(og_shm3_t, pixels) == 0xa200, "og_shm3_t.pixels offset");

typedef struct {
    uint32_t slot_idx;
    uint32_t gen;
    uint32_t w;
    uint32_t h;
    uint32_t stride;
    uint32_t frame_h;
    uint32_t fmt;
    uint32_t renderable_rows;
    uint64_t ts_us;
} og_shm3_frame_info_t;

/* Validate SHM3 header fields and byte size. Returns 0 on valid, <0 on error. */
int og_shm3_validate_header(const og_shm3_t *shm, size_t mapped_bytes);

/* Compute renderable frame rows from stored rows_ready (handles FIELD/PARITY). */
uint32_t og_shm3_frame_rows_ready(uint32_t fmt, uint32_t h, uint32_t rows_ready);

/* Snapshot active slot metadata with seqlock consistency check and bounds check.
 * Returns 0 on consistent valid frame, <0 on invalid/torn/empty slot. */
int og_shm3_inspect_active(const og_shm3_t *shm, size_t mapped_bytes,
                           og_shm3_frame_info_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OPENG3_ANALOG_CORE_H */

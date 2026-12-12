// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * analog_core.c — Pure C implementation of OpenG3's optional analog module
 * safety guards, firmware pin, mode arbitration, input cooldown, status/cmd
 * helpers, and SHM3 validator.
 *
 * Upstream provenance & notices:
 *   - SHM3 seqlock/row calculation and input-guard cooldown adapted from
 *     AnalG3N (https://codeberg.org/yi5/AnalG3N, commit a6c86166d28973ad95a734866a540ecffa6721be),
 *     GPL-3.0-or-later; contains MIT code Copyright (c) 2026 LAP87 / OpenDJI contributors.
 */

#include "analog_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int str_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    return strcmp(a, b) == 0;
}

int og_analog_fw_check(const char *product, const char *build_or_fw,
                       const char *incremental) {
    if (!str_eq(product, OG_ANALOG_PIN_PRODUCT)) return 0;
    if (!str_eq(build_or_fw, OG_ANALOG_PIN_FW) &&
        !str_eq(build_or_fw, OG_ANALOG_PIN_DJI_BUILD)) {
        return 0;
    }
    if (incremental != NULL && !str_eq(incremental, OG_ANALOG_PIN_INCREMENTAL)) {
        return 0;
    }
    return 1;
}

og_analog_gate_t og_analog_policy_check(int opt_in_enabled,
                                        int openg3_disabled,
                                        int no_analog_flag,
                                        int fw_ok) {
    if (openg3_disabled) return OG_ANALOG_GATE_OPENG3_DISABLED;
    if (no_analog_flag)  return OG_ANALOG_GATE_NO_ANALOG_FLAG;
    if (!fw_ok)          return OG_ANALOG_GATE_FW_MISMATCH;
    if (!opt_in_enabled) return OG_ANALOG_GATE_OPT_IN_OFF;
    return OG_ANALOG_GATE_OK;
}

static int valid_rx_band(char band) {
    switch (band) {
        case 'A': case 'B': case 'E': case 'F': case 'R':
        case 'L': case 'U': case 'O': case 'X':
            return 1;
        default:
            return 0;
    }
}

static int valid_rx_freq(uint16_t freq_mhz) {
    /* 5.8 GHz FPV receive-only range */
    return freq_mhz >= 5300u && freq_mhz <= 6000u;
}

void og_analog_arbiter_init(og_analog_arbiter_t *arb, int policy_ok) {
    if (!arb) return;
    memset(arb, 0, sizeof(*arb));
    arb->mode = OG_ANALOG_MODE_DIGITAL;
    arb->policy_ok = policy_ok ? 1 : 0;
    arb->band = 'R';
    arb->channel = 1;
    arb->freq_mhz = 5658;
}

og_analog_err_t og_analog_request_enter(og_analog_arbiter_t *arb,
                                        char band, uint8_t channel,
                                        uint16_t freq_mhz, int64_t now_ms,
                                        og_analog_action_t *out_action) {
    if (out_action) *out_action = OG_ANALOG_ACT_NONE;
    if (!arb) return OG_ANALOG_ERR_INVALID_STATE;
    if (!arb->policy_ok) return OG_ANALOG_ERR_POLICY_DENIED;
    if (arb->armed) return OG_ANALOG_ERR_ARMED_INTERLOCK;
    if (arb->sim_active) return OG_ANALOG_ERR_SIM_CONFLICT;
    if (!valid_rx_band(band) || channel < 1u || channel > 8u || !valid_rx_freq(freq_mhz)) {
        return OG_ANALOG_ERR_INVALID_FREQ;
    }
    if (arb->mode != OG_ANALOG_MODE_DIGITAL) {
        return OG_ANALOG_ERR_INVALID_STATE;
    }

    arb->mode = OG_ANALOG_MODE_TRIAL;
    arb->band = band;
    arb->channel = channel;
    arb->freq_mhz = freq_mhz;
    arb->trial_start_ms = now_ms;
    arb->last_frame_ms = now_ms;
    arb->enter_count++;
    if (out_action) *out_action = OG_ANALOG_ACT_ENTER_ANALOG;
    return OG_ANALOG_ERR_OK;
}

og_analog_err_t og_analog_confirm_trial(og_analog_arbiter_t *arb, int64_t now_ms) {
    if (!arb || arb->mode != OG_ANALOG_MODE_TRIAL) {
        return OG_ANALOG_ERR_INVALID_STATE;
    }
    if (!arb->policy_ok) return OG_ANALOG_ERR_POLICY_DENIED;
    if (arb->sim_active) return OG_ANALOG_ERR_SIM_CONFLICT;
    arb->mode = OG_ANALOG_MODE_ANALOG;
    arb->last_frame_ms = now_ms;
    return OG_ANALOG_ERR_OK;
}

og_analog_action_t og_analog_revert_digital(og_analog_arbiter_t *arb) {
    if (!arb) return OG_ANALOG_ACT_NONE;
    if (arb->mode == OG_ANALOG_MODE_DIGITAL) return OG_ANALOG_ACT_NONE;
    arb->mode = OG_ANALOG_MODE_DIGITAL;
    arb->trial_start_ms = 0;
    arb->reverts++;
    return OG_ANALOG_ACT_REVERT_DIGITAL;
}

og_analog_action_t og_analog_tick(og_analog_arbiter_t *arb,
                                  int policy_ok, int sim_active,
                                  int64_t now_ms, int64_t latest_frame_ms) {
    if (!arb) return OG_ANALOG_ACT_NONE;
    arb->policy_ok = policy_ok ? 1 : 0;
    arb->sim_active = sim_active ? 1 : 0;

    if (arb->mode == OG_ANALOG_MODE_DIGITAL) {
        return OG_ANALOG_ACT_NONE;
    }

    if (latest_frame_ms > arb->last_frame_ms) {
        arb->last_frame_ms = latest_frame_ms;
    }

    /* Immediate fail-safe revert on kill-switch / policy revocation / sim preemption */
    if (!arb->policy_ok || arb->sim_active) {
        return og_analog_revert_digital(arb);
    }

    /* 15 s trial timeout auto-revert */
    if (arb->mode == OG_ANALOG_MODE_TRIAL &&
        now_ms > arb->trial_start_ms &&
        (now_ms - arb->trial_start_ms) >= OG_ANALOG_TRIAL_MS) {
        return og_analog_revert_digital(arb);
    }

    /* Backend frame stall auto-revert in steady ANALOG mode */
    if (arb->mode == OG_ANALOG_MODE_ANALOG &&
        arb->last_frame_ms > 0 &&
        now_ms > arb->last_frame_ms &&
        (now_ms - arb->last_frame_ms) >= OG_ANALOG_STALL_MS) {
        return og_analog_revert_digital(arb);
    }

    return OG_ANALOG_ACT_NONE;
}

int og_analog_input_should_suppress(int analog_active, int64_t now_ms,
                                    int64_t *suppress_until_ms,
                                    int64_t cooldown_ms) {
    if (!suppress_until_ms) return analog_active ? 1 : 0;
    if (analog_active) {
        if (now_ms > 0) *suppress_until_ms = now_ms + cooldown_ms;
        return 1;
    }
    int64_t until = *suppress_until_ms;
    if (until > 0 && now_ms > 0 && now_ms <= until) {
        return 1;
    }
    return 0;
}

static int parse_int_strict(const char *s, size_t len, long *out) {
    if (!s || len == 0 || len >= 32) return 0;
    char tmp[32];
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    char *end = NULL;
    long v = strtol(tmp, &end, 10);
    if (!end || *end != '\0') return 0;
    *out = v;
    return 1;
}

int og_analog_status_merge(og_analog_status_t *st, const char *buf, size_t len) {
    if (!st || !buf || len == 0) return 0;
    int parsed = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r') pos++;
        size_t line_len = pos - start;
        while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) pos++;

        if (line_len == 0) continue;
        const char *line = buf + start;
        const char *eq = (const char *)memchr(line, '=', line_len);
        if (!eq) continue;

        size_t klen = (size_t)(eq - line);
        const char *val = eq + 1;
        size_t vlen = line_len - klen - 1;
        long iv = 0;
        if (!parse_int_strict(val, vlen, &iv)) continue;

        if (klen == 5 && memcmp(line, "armed", 5) == 0) {
            st->armed = (iv != 0) ? 1 : 0;
            parsed++;
        } else if (klen == 4 && memcmp(line, "link", 4) == 0) {
            st->link = (int)iv;
            parsed++;
        } else if (klen == 9 && memcmp(line, "signal_db", 9) == 0) {
            st->signal_db = (int)iv;
            parsed++;
        } else if (klen == 8 && memcmp(line, "freq_mhz", 8) == 0 && iv >= 0) {
            st->freq_mhz = (uint32_t)iv;
            parsed++;
        } else if (klen == 4 && memcmp(line, "mode", 4) == 0 && iv >= 0) {
            st->mode = (uint32_t)iv;
            parsed++;
        } else if (klen == 6 && memcmp(line, "frames", 6) == 0 && iv >= 0) {
            st->frames = (uint32_t)iv;
            parsed++;
        }
    }
    st->valid_fields += parsed;
    return parsed;
}

int og_analog_fmt_cmd_enter(char *out, size_t cap, char band,
                            uint8_t channel, uint16_t freq_mhz) {
    if (!out || cap == 0) return -1;
    if (!valid_rx_band(band) || channel < 1u || channel > 8u || !valid_rx_freq(freq_mhz)) {
        out[0] = '\0';
        return -1;
    }
    int n = snprintf(out, cap, "set-mode analog band %c ch %u freq %u\n",
                     band, (unsigned)channel, (unsigned)freq_mhz);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return n;
}

int og_analog_fmt_cmd_digital(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    int n = snprintf(out, cap, "set-mode digital\n");
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return n;
}

int og_shm3_validate_header(const og_shm3_t *shm, size_t mapped_bytes) {
    if (!shm || mapped_bytes < sizeof(og_shm3_t)) return -1;
    if (shm->magic != OG_SHM3_MAGIC) return -2;
    if (shm->version != OG_SHM3_VERSION) return -3;
    if (shm->nslots != OG_SHM3_NSLOTS) return -4;
    if (shm->max_w != OG_SHM3_MAX_W || shm->max_h != OG_SHM3_MAX_H) return -5;
    return 0;
}

uint32_t og_shm3_frame_rows_ready(uint32_t fmt, uint32_t h, uint32_t rows_ready) {
    if (rows_ready >= h) return (fmt & OG_SHM3_FMT_FIELD) ? 2u * h : h;
    if (!(fmt & OG_SHM3_FMT_FIELD)) return rows_ready;
    if (rows_ready < 2u) return 0u;
    uint32_t par = (fmt & OG_SHM3_FMT_PARITY) ? 1u : 0u;
    return 2u * (rows_ready - 1u) + par;
}

int og_shm3_inspect_active(const og_shm3_t *shm, size_t mapped_bytes,
                           og_shm3_frame_info_t *out) {
    if (!out) return -1;
    int hdr = og_shm3_validate_header(shm, mapped_bytes);
    if (hdr < 0) return hdr;

    uint32_t idx = __atomic_load_n(&shm->active_slot, __ATOMIC_ACQUIRE);
    if (idx >= OG_SHM3_NSLOTS) return -6;

    const og_shm3_slot_t *s = &shm->slot[idx];
    uint32_t gen_before = __atomic_load_n(&s->gen, __ATOMIC_ACQUIRE);
    if (gen_before == 0u) return -7;

    uint32_t w = s->w;
    uint32_t h = s->h;
    uint32_t stride = s->stride;
    uint32_t frame_h = s->frame_h;
    uint32_t fmt = s->fmt;
    uint32_t rows_ready = __atomic_load_n(&s->rows_ready, __ATOMIC_ACQUIRE);
    uint64_t ts_us = s->ts_us;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t gen_after = __atomic_load_n(&s->gen, __ATOMIC_RELAXED);
    if (gen_after != gen_before) return -8; /* torn / recycled slot */

    if (w == 0u || w > OG_SHM3_MAX_W) return -9;
    if (h == 0u || h > OG_SHM3_MAX_H) return -10;
    if (stride < w || stride > OG_SHM3_MAX_W) return -11;
    if (frame_h == 0u || frame_h > OG_SHM3_MAX_H) return -12;

    out->slot_idx = idx;
    out->gen = gen_before;
    out->w = w;
    out->h = h;
    out->stride = stride;
    out->frame_h = frame_h;
    out->fmt = fmt;
    out->renderable_rows = og_shm3_frame_rows_ready(fmt, h, rows_ready);
    out->ts_us = ts_us;
    return 0;
}

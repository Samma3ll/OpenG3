// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * mod_analog.so — Experimental optional RX-only analog integration module
 * for OpenG3 on DJI Goggles 3 (e3t_zv902, firmware 01.00.1600).
 *
 * Fork-only experimental vertical slice. Untested on device hardware.
 * Default OFF: requires /data/openg3/analog_enable AND exact firmware pin
 * match (e3t_zv902 + 01.00.1600/10.00.67.17 + incremental 38460).
 * Fails closed on any mismatch, missing property, or kill-switch.
 *
 * Early LD_PRELOAD safety:
 *   - No __attribute__((constructor)) — driven solely by openg3_loader.so via
 *     openg3_mod_init() and openg3_mod_register().
 *   - No pthread_create, fopen, or heap allocation inside openg3_mod_init().
 *   - Interposed hot paths (display push, EW key/touch) are pure lock-free
 *     pass-throughs via RTLD_NEXT whenever analog mode is inactive.
 *
 * Upstream provenance & notices:
 *   - PLT interposition targets (duss_hal_display_push_frame,
 *     EwBspKeyEventProcess, EwBspTouchEventProcess) and 250 ms input cooldown
 *     adapted from AnalG3N (https://codeberg.org/yi5/AnalG3N,
 *     commit a6c86166d28973ad95a734866a540ecffa6721be), GPL-3.0-or-later;
 *     contains MIT code Copyright (c) 2026 LAP87 / OpenDJI contributors.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "analog_core.h"
#include "odji_adapter.h"

#define OG_LOG_PATH "/data/local/tmp/openg3.log"

typedef void *(*og_dlsym_fn)(void *, const char *);
typedef int   (*og_push_fn)(void *, int, void *);
typedef void  (*og_ew_key_fn)(void *, void *, void *, void *);
typedef void  (*og_ew_touch_fn)(void *, void *, void *, void *, void *);

static og_dlsym_fn         g_dlsym;
static og_analog_gate_t    g_gate = OG_ANALOG_GATE_OPT_IN_OFF;
static og_analog_arbiter_t g_arb;
static og_odji_adapter_t   g_adapter;
static volatile int        g_initialized;
static volatile int        g_registered;
static int64_t             g_suppress_until_ms;

static og_push_fn          g_real_push;
static og_ew_key_fn        g_real_key;
static og_ew_touch_fn      g_real_touch;

/* Static menu entry owned by this module (openg3_loader stores its pointer). */
static og_analog_menu_entry_t g_menu_entry;

static void analog_log(const char *msg) {
#ifdef OPENG3_ANALOG_HOST_TEST
    (void)msg;
#else
    int fd = open(OG_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    (void)!write(fd, "[analog] ", 9);
    (void)!write(fd, msg, strlen(msg));
    (void)!write(fd, "\n", 1);
    close(fd);
#endif
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int file_exists(const char *path) {
    return path && access(path, F_OK) == 0;
}

static void write_cmd_line(const char *line) {
#ifdef OPENG3_ANALOG_HOST_TEST
    (void)line;
#else
    if (!line || !line[0]) return;
    int fd = open(OG_ANALOG_CMD_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    (void)!write(fd, line, strlen(line));
    close(fd);
#endif
}

static int read_device_fw_pin(void) {
#if defined(__ANDROID__) && !defined(OPENG3_ANALOG_HOST_TEST)
    char product[96] = {0};
    char build[96]   = {0};
    char incr[96]    = {0};
    __system_property_get("ro.product.device", product);
    if (!product[0]) __system_property_get("ro.product.name", product);
    __system_property_get("ro.build.display.id", build);
    if (!build[0]) __system_property_get("ro.dji.version", build);
    __system_property_get("ro.build.version.incremental", incr);
    return og_analog_fw_check(product, build, incr[0] ? incr : NULL);
#elif defined(OPENG3_ANALOG_HOST_TEST)
    const char *product = getenv("OPENG3_TEST_PRODUCT");
    const char *build   = getenv("OPENG3_TEST_FW");
    const char *incr    = getenv("OPENG3_TEST_INCR");
    return og_analog_fw_check(product, build, incr);
#else
    /* Non-Android non-test build: fail closed. */
    return 0;
#endif
}

static og_analog_gate_t evaluate_runtime_gate(void) {
#ifdef OPENG3_ANALOG_HOST_TEST
    const char *en = getenv("OPENG3_TEST_ENABLE");
    const char *dis = getenv("OPENG3_TEST_OPENG3_DISABLED");
    const char *noa = getenv("OPENG3_TEST_NO_ANALOG");
    int opt_in = (en && en[0] == '1');
    int og_dis = (dis && dis[0] == '1');
    int no_an  = (noa && noa[0] == '1');
#else
    int opt_in = file_exists(OG_ANALOG_ENABLE_FLAG);
    int og_dis = file_exists(OG_OPENG3_KILL_FLAG);
    int no_an  = file_exists(OG_ANALOG_DISABLE_FLAG);
#endif
    int fw_ok = read_device_fw_pin();
    return og_analog_policy_check(opt_in, og_dis, no_an, fw_ok);
}

static void on_analog_menu_action(void) {
    og_analog_gate_t gate = evaluate_runtime_gate();
    int policy_ok = (gate == OG_ANALOG_GATE_OK);
    g_arb.policy_ok = policy_ok;
    g_arb.sim_active = file_exists(OG_SIM_ACTIVE_FLAG);

    char cmd[96];
    if (g_arb.mode == OG_ANALOG_MODE_DIGITAL) {
        og_analog_action_t act = OG_ANALOG_ACT_NONE;
        og_analog_err_t rc = og_analog_request_enter(
            &g_arb, g_arb.band, g_arb.channel, g_arb.freq_mhz,
            monotonic_ms(), &act);
        if (rc == OG_ANALOG_ERR_OK && act == OG_ANALOG_ACT_ENTER_ANALOG) {
            if (og_analog_fmt_cmd_enter(cmd, sizeof(cmd), g_arb.band,
                                        g_arb.channel, g_arb.freq_mhz) > 0) {
                write_cmd_line(cmd);
            }
            analog_log("entered 15s analog trial (RX-only)");
        } else {
            analog_log("analog enter refused by safety guard");
        }
    } else {
        if (og_analog_revert_digital(&g_arb) == OG_ANALOG_ACT_REVERT_DIGITAL) {
            if (og_analog_fmt_cmd_digital(cmd, sizeof(cmd)) > 0) {
                write_cmd_line(cmd);
            }
            analog_log("reverted to digital mode");
        }
    }
}

__attribute__((visibility("default")))
void openg3_analog_teardown(void) {
    if (og_analog_revert_digital(&g_arb) == OG_ANALOG_ACT_REVERT_DIGITAL) {
        char cmd[64];
        if (og_analog_fmt_cmd_digital(cmd, sizeof(cmd)) > 0) {
            write_cmd_line(cmd);
        }
        analog_log("teardown: reverted to digital mode");
    }
    og_odji_adapter_teardown(&g_adapter);
    g_suppress_until_ms = 0;
}

__attribute__((visibility("default")))
int openg3_analog_current_mode(void) {
    return (int)g_arb.mode;
}

__attribute__((visibility("default")))
int openg3_analog_gate_status(void) {
    return (int)g_gate;
}

int openg3_mod_register(void *(*loader_dlsym)(void *, const char *));

/* Re-evaluate opt-in / kill-switch / firmware gate live (called by mod_control
 * when the user toggles Settings > Mods > Analog or from the companion app). */
__attribute__((visibility("default")))
int openg3_analog_sync(void) {
    g_gate = evaluate_runtime_gate();
    g_arb.policy_ok = (g_gate == OG_ANALOG_GATE_OK);
    if (!g_arb.policy_ok) {
        openg3_analog_teardown();
        analog_log("sync: analog disabled/reverted to digital");
        return (int)g_gate;
    }
    if (!g_registered) {
        openg3_mod_register(g_dlsym);
    }
    analog_log("sync: analog enabled (G3 01.00.1600 verified)");
    return (int)g_gate;
}

/* ── OpenG3 loader entry points ─────────────────────────────────────────── */

__attribute__((visibility("default")))
int openg3_mod_init(void *(*loader_dlsym)(void *, const char *)) {
    g_dlsym = loader_dlsym;
    og_odji_adapter_reset(&g_adapter);
    g_gate = evaluate_runtime_gate();
    og_analog_arbiter_init(&g_arb, g_gate == OG_ANALOG_GATE_OK);
    g_suppress_until_ms = 0;
    g_initialized = 1;

    switch (g_gate) {
        case OG_ANALOG_GATE_OK:
            analog_log("init: enabled (G3 01.00.1600 verified, default DIGITAL)");
            break;
        case OG_ANALOG_GATE_OPT_IN_OFF:
            analog_log("init: dormant (default OFF; opt-in flag absent)");
            break;
        case OG_ANALOG_GATE_FW_MISMATCH:
            analog_log("init: fail-closed (firmware/device pin mismatch)");
            break;
        case OG_ANALOG_GATE_OPENG3_DISABLED:
        case OG_ANALOG_GATE_NO_ANALOG_FLAG:
            analog_log("init: stand-down (kill-switch present)");
            break;
    }
    return 0;
}

__attribute__((visibility("default")))
int openg3_mod_register(void *(*loader_dlsym)(void *, const char *)) {
    if (!g_dlsym) g_dlsym = loader_dlsym;
    if (!g_initialized) {
        openg3_mod_init(g_dlsym);
    }
    if (g_gate != OG_ANALOG_GATE_OK) {
        return 0; /* fail-closed / default OFF: register nothing */
    }
    if (!g_registered) {
        atexit(openg3_analog_teardown);
        if (g_dlsym) {
            og_analog_menu_register_fn reg =
                (og_analog_menu_register_fn)g_dlsym(NULL, "openg3_menu_register");
            if (reg) {
                g_menu_entry.id        = "analog";
                g_menu_entry.name      = "Analog (Experimental)";
                g_menu_entry.subtitle  = "RX-only 5.8 GHz (untested)";
                g_menu_entry.icon_path = NULL;
                g_menu_entry.command   = NULL;
                g_menu_entry.on_action = on_analog_menu_action;
                g_menu_entry.priority  = 90;
                reg(&g_menu_entry);
            }
        }
        g_registered = 1;
    }
    return 0;
}

/* ── Pass-through display & input interposers ───────────────────────────── */

static int analog_is_active(void) {
    return g_gate == OG_ANALOG_GATE_OK && g_arb.mode != OG_ANALOG_MODE_DIGITAL;
}

__attribute__((visibility("default")))
int duss_hal_display_push_frame(void *display_handle, int plane_id, void *frame_buf) {
    if (!g_real_push) {
        g_real_push = (og_push_fn)dlsym(RTLD_NEXT, "duss_hal_display_push_frame");
    }
    if (analog_is_active()) {
        odji_health_signal();
    }
    /* Never suppress a display frame: always forward to the stock HAL. */
    return g_real_push ? g_real_push(display_handle, plane_id, frame_buf) : 0;
}

__attribute__((visibility("default")))
void EwBspKeyEventProcess(void *a, void *b, void *c, void *d) {
    if (og_analog_input_should_suppress(analog_is_active(), monotonic_ms(),
                                        &g_suppress_until_ms,
                                        OG_ANALOG_COOLDOWN_MS)) {
        return;
    }
    if (!g_real_key) {
        g_real_key = (og_ew_key_fn)dlsym(RTLD_NEXT, "EwBspKeyEventProcess");
    }
    if (g_real_key) g_real_key(a, b, c, d);
}

__attribute__((visibility("default")))
void EwBspTouchEventProcess(void *a, void *b, void *c, void *d, void *e) {
    if (og_analog_input_should_suppress(analog_is_active(), monotonic_ms(),
                                        &g_suppress_until_ms,
                                        OG_ANALOG_COOLDOWN_MS)) {
        return;
    }
    if (!g_real_touch) {
        g_real_touch = (og_ew_touch_fn)dlsym(RTLD_NEXT, "EwBspTouchEventProcess");
    }
    if (g_real_touch) g_real_touch(a, b, c, d, e);
}

// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * test_analog.c — Host unit and integration tests for OpenG3's optional
 * experimental analog module (analog_core, odji_adapter, and mod_analog.so).
 */

#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "analog_core.h"
#include "odji_adapter.h"

/* ── Test 1: Firmware pin guard (fail-closed on G3 01.00.1600) ──────────── */
static void test_fw_pin(void) {
    /* Valid Goggles 3 01.00.1600 combinations */
    assert(og_analog_fw_check("e3t_zv902", "01.00.1600", "38460") == 1);
    assert(og_analog_fw_check("e3t_zv902", "10.00.67.17", "38460") == 1);
    assert(og_analog_fw_check("e3t_zv902", "01.00.1600", NULL) == 1);

    /* Fail closed on wrong device / firmware / incremental / NULL / empty */
    assert(og_analog_fw_check("e3t_zv300", "01.00.0900", "38460") == 0); /* N3 */
    assert(og_analog_fw_check("e3t_zv902", "01.00.1400", "32055") == 0); /* older G3 */
    assert(og_analog_fw_check("e3t_zv902", "01.00.1600", "32055") == 0); /* wrong incr */
    assert(og_analog_fw_check("e3t_zv902", "01.00.1700", "38460") == 0); /* newer G3 */
    assert(og_analog_fw_check(NULL, "01.00.1600", "38460") == 0);
    assert(og_analog_fw_check("e3t_zv902", NULL, "38460") == 0);
    assert(og_analog_fw_check("", "", "") == 0);
    puts("[PASS] test_fw_pin");
}

/* ── Test 2: Default-OFF & kill-switch policy ───────────────────────────── */
static void test_policy_gate(void) {
    /* Default OFF even when firmware matches */
    assert(og_analog_policy_check(0, 0, 0, 1) == OG_ANALOG_GATE_OPT_IN_OFF);
    /* Kill-switches win over opt-in and fw match */
    assert(og_analog_policy_check(1, 1, 0, 1) == OG_ANALOG_GATE_OPENG3_DISABLED);
    assert(og_analog_policy_check(1, 0, 1, 1) == OG_ANALOG_GATE_NO_ANALOG_FLAG);
    /* Wrong firmware fails closed even when opt-in is set */
    assert(og_analog_policy_check(1, 0, 0, 0) == OG_ANALOG_GATE_FW_MISMATCH);
    /* Only explicit opt-in + no kill-switches + verified G3 01.00.1600 passes */
    assert(og_analog_policy_check(1, 0, 0, 1) == OG_ANALOG_GATE_OK);
    puts("[PASS] test_policy_gate");
}

/* ── Test 3: Digital/Analog mode arbitration & safety interlocks ────────── */
static void test_mode_arbitration(void) {
    og_analog_arbiter_t arb;
    og_analog_action_t act = OG_ANALOG_ACT_NONE;

    /* Policy denied blocks entry */
    og_analog_arbiter_init(&arb, 0);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);
    assert(og_analog_request_enter(&arb, 'R', 5, 5806, 1000, &act) == OG_ANALOG_ERR_POLICY_DENIED);
    assert(act == OG_ANALOG_ACT_NONE);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);

    /* Armed interlock blocks entry */
    og_analog_arbiter_init(&arb, 1);
    arb.armed = 1;
    assert(og_analog_request_enter(&arb, 'R', 5, 5806, 1000, &act) == OG_ANALOG_ERR_ARMED_INTERLOCK);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);
    arb.armed = 0;

    /* sim_receiver conflict blocks entry */
    arb.sim_active = 1;
    assert(og_analog_request_enter(&arb, 'R', 5, 5806, 1000, &act) == OG_ANALOG_ERR_SIM_CONFLICT);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);
    arb.sim_active = 0;

    /* Out-of-band frequency / bad channel / bad band rejected */
    assert(og_analog_request_enter(&arb, 'R', 5, 2400, 1000, &act) == OG_ANALOG_ERR_INVALID_FREQ);
    assert(og_analog_request_enter(&arb, 'R', 9, 5806, 1000, &act) == OG_ANALOG_ERR_INVALID_FREQ);
    assert(og_analog_request_enter(&arb, 'Z', 5, 5806, 1000, &act) == OG_ANALOG_ERR_INVALID_FREQ);

    /* Valid entry starts 15 s TRIAL */
    assert(og_analog_request_enter(&arb, 'R', 5, 5806, 1000, &act) == OG_ANALOG_ERR_OK);
    assert(act == OG_ANALOG_ACT_ENTER_ANALOG);
    assert(arb.mode == OG_ANALOG_MODE_TRIAL);

    /* Before 15 s: stays in TRIAL */
    assert(og_analog_tick(&arb, 1, 0, 15999, 15900) == OG_ANALOG_ACT_NONE);
    assert(arb.mode == OG_ANALOG_MODE_TRIAL);

    /* At 15 s unconfirmed: auto-reverts to DIGITAL */
    assert(og_analog_tick(&arb, 1, 0, 16000, 15950) == OG_ANALOG_ACT_REVERT_DIGITAL);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);
    assert(arb.reverts == 1);

    /* Re-enter + confirm -> steady ANALOG */
    assert(og_analog_request_enter(&arb, 'R', 1, 5658, 20000, &act) == OG_ANALOG_ERR_OK);
    assert(og_analog_confirm_trial(&arb, 22000) == OG_ANALOG_ERR_OK);
    assert(arb.mode == OG_ANALOG_MODE_ANALOG);

    /* Fresh frames keep ANALOG alive */
    assert(og_analog_tick(&arb, 1, 0, 24000, 23900) == OG_ANALOG_ACT_NONE);
    assert(arb.mode == OG_ANALOG_MODE_ANALOG);

    /* Backend frame stall (>= 3000 ms) auto-reverts to DIGITAL */
    assert(og_analog_tick(&arb, 1, 0, 27000, 23900) == OG_ANALOG_ACT_REVERT_DIGITAL);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);

    /* Mid-ANALOG preemption by sim_receiver immediately reverts */
    assert(og_analog_request_enter(&arb, 'R', 1, 5658, 30000, &act) == OG_ANALOG_ERR_OK);
    assert(og_analog_confirm_trial(&arb, 30500) == OG_ANALOG_ERR_OK);
    assert(og_analog_tick(&arb, 1, 1, 31000, 31000) == OG_ANALOG_ACT_REVERT_DIGITAL);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);

    /* Mid-ANALOG kill-switch (policy_ok=0) immediately reverts */
    arb.sim_active = 0;
    assert(og_analog_request_enter(&arb, 'R', 1, 5658, 40000, &act) == OG_ANALOG_ERR_OK);
    assert(og_analog_tick(&arb, 0, 0, 40100, 40100) == OG_ANALOG_ACT_REVERT_DIGITAL);
    assert(arb.mode == OG_ANALOG_MODE_DIGITAL);

    puts("[PASS] test_mode_arbitration");
}

/* ── Test 4: Input-guard suppression & 250 ms post-close cooldown ───────── */
static void test_input_cooldown(void) {
    int64_t until = 0;
    /* Inactive with no prior suppression -> pass through */
    assert(og_analog_input_should_suppress(0, 1000, &until, 250) == 0);
    /* Active -> suppress and arm cooldown */
    assert(og_analog_input_should_suppress(1, 1000, &until, 250) == 1);
    assert(until == 1250);
    /* Closed at t=1100 -> still suppressed during cooldown */
    assert(og_analog_input_should_suppress(0, 1100, &until, 250) == 1);
    assert(og_analog_input_should_suppress(0, 1250, &until, 250) == 1);
    /* After cooldown -> pass through to stock DJI UI */
    assert(og_analog_input_should_suppress(0, 1251, &until, 250) == 0);
    puts("[PASS] test_input_cooldown");
}

/* ── Test 5: analog.status merge safety & RX-only command formatting ────── */
static void test_status_and_cmd(void) {
    og_analog_status_t st;
    memset(&st, 0, sizeof(st));
    st.armed = 1;

    /* Partial/truncated read without armed= MUST NOT clear armed */
    const char *partial = "link=1\nsignal_db=-62\nfreq_mhz=5806\narmed=\n";
    assert(og_analog_status_merge(&st, partial, strlen(partial)) == 3);
    assert(st.armed == 1);
    assert(st.link == 1);
    assert(st.signal_db == -62);
    assert(st.freq_mhz == 5806);

    /* Explicit armed=0 clears armed */
    const char *disarmed = "armed=0\nframes=1234\nmode=1\n";
    assert(og_analog_status_merge(&st, disarmed, strlen(disarmed)) == 3);
    assert(st.armed == 0);
    assert(st.frames == 1234);
    assert(st.mode == 1);

    /* Command formatting */
    char cmd[96];
    assert(og_analog_fmt_cmd_enter(cmd, sizeof(cmd), 'R', 5, 5806) > 0);
    assert(strcmp(cmd, "set-mode analog band R ch 5 freq 5806\n") == 0);
    assert(og_analog_fmt_cmd_enter(cmd, sizeof(cmd), 'R', 5, 2400) < 0);
    assert(og_analog_fmt_cmd_digital(cmd, sizeof(cmd)) > 0);
    assert(strcmp(cmd, "set-mode digital\n") == 0);

    puts("[PASS] test_status_and_cmd");
}

/* ── Test 6: SHM3 header/slot validation & row calculation ──────────────── */
static void test_shm3_validator(void) {
    og_shm3_t *shm = (og_shm3_t *)calloc(1, sizeof(og_shm3_t));
    assert(shm != NULL);

    og_shm3_frame_info_t info;
    /* Invalid magic / truncated mapping fails */
    assert(og_shm3_validate_header(shm, sizeof(og_shm3_t)) < 0);
    assert(og_shm3_validate_header(shm, sizeof(og_shm3_t) - 1) < 0);

    /* Populate valid header */
    shm->magic = OG_SHM3_MAGIC;
    shm->version = OG_SHM3_VERSION;
    shm->hdr_size = (uint32_t)sizeof(og_shm3_t);
    shm->nslots = OG_SHM3_NSLOTS;
    shm->max_w = OG_SHM3_MAX_W;
    shm->max_h = OG_SHM3_MAX_H;
    shm->ovl_w = OG_SHM3_OVL_W;
    shm->ovl_h = OG_SHM3_OVL_H;
    assert(og_shm3_validate_header(shm, sizeof(og_shm3_t)) == 0);

    /* Empty slot (gen == 0) rejected */
    shm->active_slot = 1;
    assert(og_shm3_inspect_active(shm, sizeof(og_shm3_t), &info) < 0);

    /* Out-of-bounds active_slot rejected */
    shm->active_slot = OG_SHM3_NSLOTS;
    assert(og_shm3_inspect_active(shm, sizeof(og_shm3_t), &info) < 0);

    /* Valid NTSC progressive slot */
    shm->active_slot = 1;
    shm->slot[1].gen = 42;
    shm->slot[1].w = 640;
    shm->slot[1].h = 480;
    shm->slot[1].stride = 640;
    shm->slot[1].frame_h = 480;
    shm->slot[1].fmt = 0;
    shm->slot[1].rows_ready = 480;
    shm->slot[1].ts_us = 123456789ULL;
    assert(og_shm3_inspect_active(shm, sizeof(og_shm3_t), &info) == 0);
    assert(info.slot_idx == 1);
    assert(info.gen == 42);
    assert(info.renderable_rows == 480);

    /* Interlaced FIELD parity row math */
    assert(og_shm3_frame_rows_ready(OG_SHM3_FMT_FIELD, 240, 0) == 0);
    assert(og_shm3_frame_rows_ready(OG_SHM3_FMT_FIELD, 240, 1) == 0);
    assert(og_shm3_frame_rows_ready(OG_SHM3_FMT_FIELD, 240, 10) == 18);
    assert(og_shm3_frame_rows_ready(OG_SHM3_FMT_FIELD | OG_SHM3_FMT_PARITY, 240, 10) == 19);
    assert(og_shm3_frame_rows_ready(OG_SHM3_FMT_FIELD, 240, 240) == 480);

    /* Overflow width/stride rejected */
    shm->slot[1].w = 641;
    assert(og_shm3_inspect_active(shm, sizeof(og_shm3_t), &info) < 0);

    free(shm);
    puts("[PASS] test_shm3_validator");
}

/* ── Test 7: Narrow odji_mod_t -> OpenG3 adapter ────────────────────────── */
static int g_mock_init_calls = 0;
static int g_mock_exit_calls = 0;
static int g_mock_init_rc = 0;
static int g_mock_menu_reg_calls = 0;
static const og_analog_menu_entry_t *g_last_menu_entry = NULL;

static int mock_odji_init(void) {
    g_mock_init_calls++;
    odji_health_signal();
    return g_mock_init_rc;
}
static void mock_odji_exit(void) {
    g_mock_exit_calls++;
}
static const og_odji_mod_t g_valid_mod = {
    .name = "sdr-view",
    .version = "0.10.0",
    .api_version = OG_ODJI_API_VERSION,
    .init = mock_odji_init,
    .exit = mock_odji_exit,
    .register_menu = NULL
};
static const og_odji_mod_t g_bad_ver_mod = {
    .name = "bad-ver",
    .version = "0.1.0",
    .api_version = 99u,
    .init = mock_odji_init,
    .exit = mock_odji_exit,
    .register_menu = NULL
};
static const og_odji_mod_t *entry_valid(void)   { return &g_valid_mod; }
static const og_odji_mod_t *entry_bad_ver(void) { return &g_bad_ver_mod; }
static const og_odji_mod_t *entry_null(void)    { return NULL; }

static int mock_menu_register(const og_analog_menu_entry_t *entry) {
    g_mock_menu_reg_calls++;
    g_last_menu_entry = entry;
    return 0;
}
static void dummy_action(void) {}

static void test_odji_adapter(void) {
    og_odji_adapter_t ad;
    og_odji_health_reset();
    g_mock_init_calls = 0;
    g_mock_exit_calls = 0;
    g_mock_init_rc = 0;
    g_mock_menu_reg_calls = 0;

    /* Bad descriptors fail cleanly */
    assert(og_odji_adapter_bind(&ad, NULL) < 0);
    assert(og_odji_adapter_bind(&ad, entry_null) < 0);
    assert(og_odji_adapter_bind(&ad, entry_bad_ver) < 0);
    assert(ad.state == OG_ADAPTER_FAILED);

    /* Valid descriptor binds, refuses init when policy_ok==0 */
    assert(og_odji_adapter_bind(&ad, entry_valid) == 0);
    assert(ad.state == OG_ADAPTER_BOUND);
    assert(og_odji_adapter_init(&ad, 0) < 0);
    assert(g_mock_init_calls == 0);

    /* Init succeeds once and is idempotent; odji_health_signal increments counter */
    assert(og_odji_adapter_init(&ad, 1) == 0);
    assert(og_odji_adapter_init(&ad, 1) == 0);
    assert(g_mock_init_calls == 1);
    assert(og_odji_health_frames() == 1);

    /* Menu registration bridges into OpenG3 ABI */
    assert(og_odji_adapter_register_menu(&ad, mock_menu_register, "RX-only", dummy_action, 90) == 0);
    assert(g_mock_menu_reg_calls == 1);
    assert(g_last_menu_entry != NULL);
    assert(strcmp(g_last_menu_entry->id, "sdr-view") == 0);

    /* Teardown calls exit() exactly once */
    og_odji_adapter_teardown(&ad);
    og_odji_adapter_teardown(&ad);
    assert(g_mock_exit_calls == 1);
    assert(ad.state == OG_ADAPTER_STOPPED);

    /* Failing init marks FAILED and does not call exit() */
    g_mock_init_rc = -7;
    assert(og_odji_adapter_bind(&ad, entry_valid) == 0);
    assert(og_odji_adapter_init(&ad, 1) == -7);
    assert(ad.state == OG_ADAPTER_FAILED);
    og_odji_adapter_teardown(&ad);
    assert(g_mock_exit_calls == 1);

    puts("[PASS] test_odji_adapter");
}

/* ── Test 8: End-to-end host dlopen test of mod_analog.so ───────────────── */
static int g_loader_menu_calls = 0;
static const og_analog_menu_entry_t *g_loader_menu_entry = NULL;

static int fake_openg3_menu_register(const og_analog_menu_entry_t *entry) {
    g_loader_menu_calls++;
    g_loader_menu_entry = entry;
    return 0;
}

static void *fake_loader_dlsym(void *handle, const char *sym) {
    (void)handle;
    if (sym && strcmp(sym, "openg3_menu_register") == 0) {
        return (void *)(uintptr_t)fake_openg3_menu_register;
    }
    return NULL;
}

static void test_mod_so_lifecycle(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    assert(h != NULL);

    typedef int (*mod_fn)(void *(*)(void *, const char *));
    typedef int (*int_fn)(void);
    typedef void (*void_fn)(void);

    mod_fn  mod_init     = (mod_fn)dlsym(h, "openg3_mod_init");
    mod_fn  mod_register = (mod_fn)dlsym(h, "openg3_mod_register");
    int_fn  get_mode     = (int_fn)dlsym(h, "openg3_analog_current_mode");
    int_fn  get_gate     = (int_fn)dlsym(h, "openg3_analog_gate_status");
    int_fn  sync_fn      = (int_fn)dlsym(h, "openg3_analog_sync");
    void_fn teardown     = (void_fn)dlsym(h, "openg3_analog_teardown");

    assert(mod_init && mod_register && get_mode && get_gate && sync_fn && teardown);

    /* Case A: Wrong firmware -> fail-closed, registers nothing */
    setenv("OPENG3_TEST_PRODUCT", "e3t_zv902", 1);
    setenv("OPENG3_TEST_FW", "01.00.1400", 1);
    setenv("OPENG3_TEST_INCR", "32055", 1);
    setenv("OPENG3_TEST_ENABLE", "1", 1);
    unsetenv("OPENG3_TEST_OPENG3_DISABLED");
    unsetenv("OPENG3_TEST_NO_ANALOG");
    g_loader_menu_calls = 0;
    assert(mod_init(fake_loader_dlsym) == 0);
    assert(mod_register(fake_loader_dlsym) == 0);
    assert(get_gate() == OG_ANALOG_GATE_FW_MISMATCH);
    assert(get_mode() == OG_ANALOG_MODE_DIGITAL);
    assert(g_loader_menu_calls == 0);

    /* Case B: Correct G3 01.00.1600, default OFF -> dormant, registers nothing */
    setenv("OPENG3_TEST_FW", "01.00.1600", 1);
    setenv("OPENG3_TEST_INCR", "38460", 1);
    setenv("OPENG3_TEST_ENABLE", "0", 1);
    assert(mod_init(fake_loader_dlsym) == 0);
    assert(mod_register(fake_loader_dlsym) == 0);
    assert(get_gate() == OG_ANALOG_GATE_OPT_IN_OFF);
    assert(g_loader_menu_calls == 0);

    /* Case C: Correct G3 01.00.1600 + explicit opt-in -> registers menu, starts DIGITAL */
    setenv("OPENG3_TEST_ENABLE", "1", 1);
    assert(mod_init(fake_loader_dlsym) == 0);
    assert(mod_register(fake_loader_dlsym) == 0);
    assert(get_gate() == OG_ANALOG_GATE_OK);
    assert(get_mode() == OG_ANALOG_MODE_DIGITAL);
    assert(g_loader_menu_calls == 1);
    assert(g_loader_menu_entry != NULL);
    assert(strcmp(g_loader_menu_entry->id, "analog") == 0);
    assert(g_loader_menu_entry->on_action != NULL);

    /* Trigger menu action -> enters TRIAL; live sync with enable=0 reverts to DIGITAL */
    g_loader_menu_entry->on_action();
    assert(get_mode() == OG_ANALOG_MODE_TRIAL);
    setenv("OPENG3_TEST_ENABLE", "0", 1);
    assert(sync_fn() == OG_ANALOG_GATE_OPT_IN_OFF);
    assert(get_gate() == OG_ANALOG_GATE_OPT_IN_OFF);
    assert(get_mode() == OG_ANALOG_MODE_DIGITAL);

    /* Re-enable live via sync -> gate OK again, stays safe DIGITAL until entered */
    setenv("OPENG3_TEST_ENABLE", "1", 1);
    assert(sync_fn() == OG_ANALOG_GATE_OK);
    assert(get_gate() == OG_ANALOG_GATE_OK);
    assert(get_mode() == OG_ANALOG_MODE_DIGITAL);
    teardown();
    assert(get_mode() == OG_ANALOG_MODE_DIGITAL);

    dlclose(h);
    puts("[PASS] test_mod_so_lifecycle");
}

int main(int argc, char **argv) {
    test_fw_pin();
    test_policy_gate();
    test_mode_arbitration();
    test_input_cooldown();
    test_status_and_cmd();
    test_shm3_validator();
    test_odji_adapter();
    if (argc >= 2 && argv[1][0]) {
        test_mod_so_lifecycle(argv[1]);
    }
    puts("ALL ANALOG HOST TESTS PASSED");
    return 0;
}

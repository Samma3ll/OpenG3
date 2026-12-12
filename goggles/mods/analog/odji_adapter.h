// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * odji_adapter.h — Narrow ABI adapter bridging AnalG3N's `odji_mod_t`
 * descriptor (`odji_mod_entry()`) into OpenG3's `openg3_loader.so` lifecycle
 * (`openg3_mod_init` / `openg3_mod_register` / `openg3_menu_register`).
 *
 * Allows OpenG3 to remain the sole LD_PRELOAD loader and boot supervisor
 * (no second gps.default.so hook, no libodji_loader.so).
 *
 * Upstream ABI compatibility & notices:
 *   - `og_odji_mod_t` matches `odji_mod_t` (api_version == 1) from
 *     AnalG3N mods/api.h (https://codeberg.org/yi5/AnalG3N,
 *     commit a6c86166d28973ad95a734866a540ecffa6721be), MIT License,
 *     Copyright (c) 2026 OpenDJI contributors / LAP87.
 */

#ifndef OPENG3_ODJI_ADAPTER_H
#define OPENG3_ODJI_ADAPTER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OG_ODJI_API_VERSION 1u

typedef void (*og_odji_menu_cb)(void *user_data);

/* ABI-identical mirror of AnalG3N's `struct odji_mod` (mods/api.h). */
typedef struct og_odji_mod {
    const char *name;
    const char *version;
    uint32_t    api_version;
    int       (*init)(void);
    void      (*exit)(void);
    int       (*register_menu)(const char *label, og_odji_menu_cb cb, void *user_data);
} og_odji_mod_t;

typedef const og_odji_mod_t *(*og_odji_entry_fn)(void);

/* Mirror of OpenG3's loader menu entry ABI (goggles/mods/include/openg3_common.h)
 * kept standalone so host builds do not pull aarch64 inline-asm syscalls. */
typedef struct {
    const char *id;
    const char *name;
    const char *subtitle;
    const char *icon_path;
    const char *command;
    void      (*on_action)(void);
    int         priority;
} og_analog_menu_entry_t;

typedef int (*og_analog_menu_register_fn)(const og_analog_menu_entry_t *entry);

typedef enum {
    OG_ADAPTER_UNBOUND     = 0,
    OG_ADAPTER_BOUND       = 1,
    OG_ADAPTER_INITIALIZED = 2,
    OG_ADAPTER_STOPPED     = 3,
    OG_ADAPTER_FAILED      = 4
} og_adapter_state_t;

typedef struct {
    og_adapter_state_t      state;
    const og_odji_mod_t    *desc;
    int                     last_init_rc;
    og_analog_menu_entry_t  menu_entry;
    int                     menu_registered;
} og_odji_adapter_t;

void og_odji_adapter_reset(og_odji_adapter_t *ad);

/* Validate and bind an `odji_mod_entry` descriptor.
 * Rejects NULL entry, NULL descriptor, empty name, wrong api_version, or NULL init. */
int og_odji_adapter_bind(og_odji_adapter_t *ad, og_odji_entry_fn entry_fn);

/* Invoke the bound mod's init() exactly once. Fails closed if policy_ok == 0. */
int og_odji_adapter_init(og_odji_adapter_t *ad, int policy_ok);

/* Bridge a menu item into OpenG3's `openg3_menu_register` ABI. */
int og_odji_adapter_register_menu(og_odji_adapter_t *ad,
                                  og_analog_menu_register_fn reg_fn,
                                  const char *subtitle,
                                  void (*on_action)(void),
                                  int priority);

/* Invoke exit() cleanly if initialized; idempotent across repeated calls. */
void og_odji_adapter_teardown(og_odji_adapter_t *ad);

/* Render-health shim replacing libodji_loader.so's `odji_health_signal`. */
void odji_health_signal(void);
uint64_t og_odji_health_frames(void);
void og_odji_health_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENG3_ODJI_ADAPTER_H */

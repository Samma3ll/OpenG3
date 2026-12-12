// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 OpenG3 contributors
/*
 * odji_adapter.c — Implementation of the narrow `odji_mod_t` -> OpenG3 adapter.
 */

#include "odji_adapter.h"

#include <stddef.h>
#include <string.h>

static volatile uint64_t g_odji_health_frames = 0;

__attribute__((visibility("default")))
void odji_health_signal(void) {
    __atomic_add_fetch(&g_odji_health_frames, 1u, __ATOMIC_RELAXED);
}

uint64_t og_odji_health_frames(void) {
    return __atomic_load_n(&g_odji_health_frames, __ATOMIC_ACQUIRE);
}

void og_odji_health_reset(void) {
    __atomic_store_n(&g_odji_health_frames, 0u, __ATOMIC_RELEASE);
}

void og_odji_adapter_reset(og_odji_adapter_t *ad) {
    if (!ad) return;
    memset(ad, 0, sizeof(*ad));
    ad->state = OG_ADAPTER_UNBOUND;
}

int og_odji_adapter_bind(og_odji_adapter_t *ad, og_odji_entry_fn entry_fn) {
    if (!ad || !entry_fn) return -1;
    og_odji_adapter_reset(ad);

    const og_odji_mod_t *desc = entry_fn();
    if (!desc) {
        ad->state = OG_ADAPTER_FAILED;
        return -2;
    }
    if (!desc->name || desc->name[0] == '\0') {
        ad->state = OG_ADAPTER_FAILED;
        return -3;
    }
    if (desc->api_version != OG_ODJI_API_VERSION) {
        ad->state = OG_ADAPTER_FAILED;
        return -4;
    }
    if (!desc->init) {
        ad->state = OG_ADAPTER_FAILED;
        return -5;
    }

    ad->desc = desc;
    ad->state = OG_ADAPTER_BOUND;
    return 0;
}

int og_odji_adapter_init(og_odji_adapter_t *ad, int policy_ok) {
    if (!ad || !ad->desc) return -1;
    if (!policy_ok) return -2;
    if (ad->state == OG_ADAPTER_INITIALIZED) return 0; /* idempotent */
    if (ad->state != OG_ADAPTER_BOUND) return -3;

    int rc = ad->desc->init();
    ad->last_init_rc = rc;
    if (rc != 0) {
        ad->state = OG_ADAPTER_FAILED;
        return rc;
    }
    ad->state = OG_ADAPTER_INITIALIZED;
    return 0;
}

int og_odji_adapter_register_menu(og_odji_adapter_t *ad,
                                  og_analog_menu_register_fn reg_fn,
                                  const char *subtitle,
                                  void (*on_action)(void),
                                  int priority) {
    if (!ad || !ad->desc || !reg_fn) return -1;
    if (ad->state != OG_ADAPTER_INITIALIZED) return -2;
    if (ad->menu_registered) return 0;

    ad->menu_entry.id = ad->desc->name;
    ad->menu_entry.name = "Analog (Experimental)";
    ad->menu_entry.subtitle = subtitle;
    ad->menu_entry.icon_path = NULL;
    ad->menu_entry.command = NULL;
    ad->menu_entry.on_action = on_action;
    ad->menu_entry.priority = priority;

    int rc = reg_fn(&ad->menu_entry);
    if (rc == 0) {
        ad->menu_registered = 1;
    }
    return rc;
}

void og_odji_adapter_teardown(og_odji_adapter_t *ad) {
    if (!ad) return;
    if (ad->state == OG_ADAPTER_INITIALIZED && ad->desc && ad->desc->exit) {
        ad->desc->exit();
    }
    if (ad->state == OG_ADAPTER_INITIALIZED || ad->state == OG_ADAPTER_BOUND) {
        ad->state = OG_ADAPTER_STOPPED;
    }
    ad->menu_registered = 0;
}

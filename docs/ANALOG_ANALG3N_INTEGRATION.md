# Experimental AnalG3N Analog Module Integration (Fork-Only)

> [!WARNING]
> **Fork-only experimental RX-only work — hardware untested, NOT operational, NOT flight-ready.**
>
> Upstream OpenG3's scope boundaries in [SAFETY.md](SAFETY.md) and [ANALOG.md](ANALOG.md) remain
> unchanged: upstream OpenG3 is a display / overlay / streaming suite and does not accept radio
> firmware or RF subsystem modifications. This document and `goggles/mods/analog/` exist solely as
> a **fork-only experimental, default-OFF, receive-only** integration slice under OpenG3 loader
> ownership. Do not rely on it in flight or on unverified hardware.

## Provenance & Licensing

| Repository | Role | Pinned Commit | License |
|---|---|---|---|
| `Samma3ll/OpenG3` (fork of `LeZed97/OpenG3`) | Host loader, persistence ownership, experimental module | `d2660cd` (`v0.1.0` base) | AGPL-3.0-or-later |
| `https://codeberg.org/yi5/AnalG3N` (fork of `LAP87/OpenDJI`) | Upstream analog architecture, SHM3 wire layout, `input-guard` cooldown, `odji_mod_t` ABI | `a6c86166d28973ad95a734866a540ecffa6721be` | GPL-3.0-or-later (`mods/` & `mods/api.h`: MIT, Copyright (c) 2026 LAP87 / OpenDJI contributors) |

- **License compatibility:** GPL-3.0-or-later is compatible with AGPL-3.0-or-later under GPLv3
  Section 13; MIT is permissive and compatible with AGPL-3.0-or-later. All upstream notices are
  recorded in [NOTICE](../NOTICE) and file headers.
- **No DJI property:** Zero DJI firmware images, extracted libraries (including `gps.default.so`),
  or proprietary blobs are committed or redistributed.

## Architecture Comparison & Ownership

Both OpenG3 and AnalG3N use `LD_PRELOAD` inside `dji_glasses` and patch `/vendor/lib64/gps.default.so`
for boot persistence. **Installing both boot hooks or both supervisors on the same goggles is
explicitly unsupported and unsafe.**

| Concern | OpenG3 (Sole Owner Here) | AnalG3N Upstream | Integration Decision |
|---|---|---|---|
| Boot hook (`gps.default.so`) | `goggles/gpshook/` → `openg3_boot.sh` | `sdr/odji_boot.c` → `odji_boot.sh` | **Keep OpenG3 only.** Never install or bundle AnalG3N's `odji_boot` or `libodji_boot.so`. |
| UI supervisor & watchdog | `openg3_boot.sh` / `openg3_inject.sh` (5-boot fail counter, 5-crash fallback) | `odji_boot.sh` / `libodji_loader.so` | **Keep OpenG3 only.** |
| Mod loader ABI | `openg3_loader.so` invokes `openg3_mod_init(dlsym)` then `openg3_mod_register(dlsym)` | `libodji_loader.so` invokes `odji_mod_entry()` (`odji_mod_t`, `api_version == 1`) | **Native OpenG3 module (`mod_analog.so`) + narrow adapter (`odji_adapter.c`)** that hosts `odji_mod_t` descriptors and provides `odji_health_signal()`. |
| Menu ABI | `openg3_menu_register(const openg3_menu_entry *)` (max 8 items) + `mod_control.so` EW VMT hooks | `analog-menu` dmabuf compositor | Register optional `"analog"` entry via `openg3_menu_register` when opt-in & firmware gate pass. |
| Early-loader libc safety | `openg3_loader.c` runs inside `__attribute__((constructor))`; `mod_control` avoids libc | `input-guard` avoids `fopen`/`pthread_create` in constructors | `mod_analog.so` defines **no `__attribute__((constructor))`** and performs no thread creation, `fopen`, or heap allocation in `openg3_mod_init()`. |
| Firmware pin | DJI Goggles 3 (`e3t_zv902`), `01.00.1600` | Goggles 3 `01.00.1600` (`10.00.67.17` / incr `38460`) for host UI; `s2_ap_hook.c` also has N3 `01.00.0900` & G3 `01.00.1400` targets | **Strict fail-closed pin** on `e3t_zv902` + `01.00.1600` (`10.00.67.17`) + `38460`. Any mismatch disables the module completely. |

## Implemented Vertical Slice (`goggles/mods/analog/`)

- [`analog_core.h`](../goggles/mods/analog/analog_core.h) / [`analog_core.c`](../goggles/mods/analog/analog_core.c):
  - **Firmware pin guard (`og_analog_fw_check`):** fails closed on wrong/unknown device, build, or
    incremental version.
  - **Default-OFF policy & kill-switches (`og_analog_policy_check`):** dormant unless
    `/data/openg3/analog_enable` exists; immediately overridden by `/data/.openg3_disabled` or
    `/data/openg3/no_analog`.
  - **Digital/Analog mode arbitration (`og_analog_arbiter_t`):**
    - Boots in `DIGITAL`.
    - Refuses entry when `armed=1` (armed/link interlock), when OpenG3's `sim_receiver` is active
      (`/tmp/openg3_sim_on`), or when band/channel/frequency is outside 5.8 GHz RX-only bounds
      (`5300..6000 MHz`).
    - Enters a **15-second trial (`TRIAL`)** that auto-reverts to `DIGITAL` unless explicitly
      confirmed.
    - Auto-reverts to `DIGITAL` on kill-switch activation, `sim_receiver` preemption, or backend
      frame stall (`>= 3000 ms`).
  - **Input-guard suppression (`og_analog_input_should_suppress`):** suppresses stock EW key/touch
    events only while analog is active, plus a 250 ms post-close cooldown to prevent BACK key-up
    replay into the stock DJI UI.
  - **Status/command framing:** sticky-safe `analog.status` merge (a partial/truncated read never
    clears `armed=1`) and strict RX-only `analog.cmd` formatting (`set-mode analog ...` /
    `set-mode digital`).
  - **SHM3 validator (`og_shm3_validate_header`, `og_shm3_inspect_active`):** validates AnalG3N's
    3-slot seqlock shared-memory frame buffer (`"3MHS"`, version 1, bounds & torn-read detection,
    progressive/interlaced `rows_ready` calculation).
- [`odji_adapter.h`](../goggles/mods/analog/odji_adapter.h) / [`odji_adapter.c`](../goggles/mods/analog/odji_adapter.c):
  - Validates `odji_mod_t` (`api_version == 1`), manages idempotent `init()`/`exit()` lifecycle,
    bridges menu registration into `openg3_menu_register`, and exports `odji_health_signal()`.
- [`mod.c`](../goggles/mods/analog/mod.c):
  - OpenG3 `LD_PRELOAD` module (`mod_analog.so`) exporting `openg3_mod_init`, `openg3_mod_register`,
    `openg3_analog_teardown`, and zero-overhead pass-through interposers for
    `duss_hal_display_push_frame` (never suppresses frames), `EwBspKeyEventProcess`, and
    `EwBspTouchEventProcess`.
- [`goggles/mods/control/mod.c`](../goggles/mods/control/mod.c):
  - Adds an `"Analog (Exp)"` (`Off` / `On`) row (`ID_ANALOG 0x7B14`) to the goggles' native
    `Settings > Mods` page backed by `/data/openg3/analog_enable`, calling `openg3_analog_sync()`
    live on change and on companion-app command `'a'` via `/tmp/openg3_vst_cmd`.
- [`desktop/openg3/build.rs`](../desktop/openg3/build.rs), [`desktop/openg3/src/install.rs`](../desktop/openg3/src/install.rs), [`desktop/openg3-core/src/mods.rs`](../desktop/openg3-core/src/mods.rs), [`desktop/openg3-core/src/ui.rs`](../desktop/openg3-core/src/ui.rs):
  - Embeds and deploys `mod_analog.so` in both session and persistent installs (default OFF at
    runtime), and exposes an `"Analog (Experimental)"` (`Off` / `On`) toggle under **Features**
    in the companion app UI.
- [`goggles/build.sh`](../goggles/build.sh) & [`goggles/scripts/openg3_inject.sh`](../goggles/scripts/openg3_inject.sh):
  - Builds `mod_analog.so` alongside the other goggles mods so `scripts/build-release.sh` produces
    a complete self-contained installer package; runtime remains default OFF until opted in.
- [`test_analog.c`](../goggles/mods/analog/test_analog.c) / [`test_host.sh`](../goggles/mods/analog/test_host.sh):
  - Host C unit tests + `dlopen` shared-library lifecycle & live-sync tests.

## Supported vs. Unsupported / Deferred Paths

**Implemented and host-tested in this branch:**
- Firmware pin fail-closed gate, default-OFF opt-in & kill-switches.
- Digital/Analog mode arbitration, armed interlock, `sim_receiver` conflict guard, 15 s trial
  auto-revert, stall auto-revert, clean teardown.
- Input-guard cooldown logic, sticky-safe `analog.status` parser, RX-only `analog.cmd` formatter.
- SHM3 header/slot/seqlock validator and `odji_mod_t` → OpenG3 loader adapter.
- Host-compiled `mod_analog_host.so` lifecycle & symbol-visibility verification.

**Explicitly NOT implemented / NOT ported in this slice (blockers & scope boundaries):**
1. **On-device dmabuf blitter & scaler:** `mod.c` currently forwards `duss_hal_display_push_frame`
   and bumps render health; porting AnalG3N's 1920×1080 dmabuf surface mapper, EW render gate
   (`GfxBeginUpdate`/`GfxEndUpdate`), and SHM3 scaler (`sdr_scale.h`) requires NDK cross-compilation
   and bench verification alongside `mod_theme`'s `CoreRoot__DoesNeedUpdate` overlay hook.
2. **Sparrow2 volatile Cortex-M7 hook (`s2_ap_hook.c`) and `s2_sdr_daemon` (`sdr/cvbs/`):**
   Not bundled here. That backend touches the Sparrow2 radio die (volatile RAM hook, RX-only,
   hard-blocking `TXDFE`), which sits outside upstream OpenG3's display-only scope and requires
   separate ARM Cortex-M7 + Android NDK toolchains and bench RF validation.
3. **NDK & Rust release build verification:** `desktop/` and `goggles/` are wired end-to-end for
   `scripts/build-release.sh`, but `cargo`/`rustc` and Android NDK r27c are not installed on this
   host, so `sh scripts/check.sh` and `NDK=... sh scripts/build-release.sh` must be run on a build
   machine with Rust + Android NDK r27c+ to produce `openg3.exe` / `mod_analog.so`.
4. **Hardware validation:** Zero ADB commands or on-device tests have been run.

## Teardown, Recovery & Coexistence Risks

- **OpenG3 kill-switch:** creating `/data/openg3/no_analog` disables only the analog module;
  creating `/data/.openg3_disabled` disables all OpenG3 mods on next boot.
- **Process exit teardown:** `mod_analog.so` installs an `atexit(openg3_analog_teardown)` handler
  that emits `set-mode digital`, clears input suppression, and runs adapted `exit()`.
- **Existing third-party persistent stacks:** If the goggles already carry another persistent boot
  stack (for example, AnalG3N's `libodji_boot.so` / patched `gps.default.so`), **do not assume
  OpenG3's uninstall or kill-switch alone restores a stock boot.** Uninstall the other stack first
  and confirm recovery via DJI Assistant 2 (reflash to stock `01.00.1600`) before any persistence
  experiment.

## Gated Future Bench-Test Checklist (DO NOT Execute Automatically)

All items below are **unexecuted** and gated on manual user review, NDK build availability, and
user-owned hardware:

- [ ] Confirm Android NDK r27c+ and Rust (`aarch64-unknown-linux-musl`) are installed, run
      `NDK=/path/to/android-ndk-r27c sh scripts/check.sh`, and build the release package with
      `NDK=/path/to/android-ndk-r27c sh scripts/build-release.sh`.
- [ ] Confirm `aarch64` ELF symbol visibility (`readelf -Ws --dyn-syms goggles/build/mod_analog.so`)
      and absence of unexpected constructors.
- [ ] Confirm goggles are stock DJI Goggles 3 (`e3t_zv902`) on exact firmware `01.00.1600`
      (`10.00.67.17` / `38460`) with NO competing `gps.default.so` boot hook installed.
- [ ] Confirm DJI Assistant 2 stock recovery works on the bench unit before any test.
- [ ] Test **RAM-only session** (no persistence changes) with `mod_analog.so` in `LD_PRELOAD` and
      `/data/openg3/analog_enable` **absent**: verify zero impact on stock UI, `mod_control`,
      `mod_theme`, and `sim_receiver`.
- [ ] Test fail-closed behavior with `/data/openg3/no_analog` present.
- [ ] Test opt-in mode (`analog_enable` present) on bench: verify `openg3_menu_register` entry
      appears, `sim_receiver` conflict blocks analog entry, and 15 s unconfirmed trial reverts to
      `DIGITAL` with stock input restored after 250 ms cooldown.
- [ ] Verify RX-only antenna setup (LHCP or linear bench VTX antenna) before any future backend
      daemon testing; confirm zero RF transmission capability.

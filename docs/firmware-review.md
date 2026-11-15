# Firmware review, 2026-11-13

This document records a source review of the firmware at commit `dbdfd95` plus the uncommitted UI
changes in the working tree. Use it as the work list for future changes. It covers the shared core,
the light family (`status`, `jetpack_v2`), the experimental power family (`pwr`), the UI data layer,
and the build and test tools.

The review changed no code. Each item gives the evidence, the effect, the smallest change, and the
check that proves the change.

Section 9 gives the status of each item after the check of 2026-11-15. Sections 2 to 6 keep the
original text and do not show later fixes.

## 1. Method and limits

- Eight source reviews ran in parallel, one for each area. The findings were then merged. The main
  items were checked again in source, in the linker map files, and in the generated build
  configuration. A last pass removed items with no concrete trigger and reduced each change to the
  smallest one.
- No firmware was built and no device was contacted. No finding has a hardware confirmation.
- Baseline tests on this tree all pass: 18 host suites, the offline tool tests (743 checks), the mock
  tests (49 tests), and the UI unit tests (12 tests).
- Known limits that the project already records are not repeated here. See `docs/DESIGN.md`
  section 11 and `products/pwr/DESIGN.md` section 17 (gaps G1 to G22).
- The project rules stay in force: no authentication, signing, or encryption, and no generic
  abstractions.

Confidence terms:

| Term | Meaning |
|---|---|
| Confirmed | The full path was traced in source or build output. |
| Suspected | The code path exists, but the trigger or the effect depends on a fact that was not verified. The item names that fact. |

Severity terms:

| Term | Meaning |
|---|---|
| High | Wrong output state, crash loop, unrecoverable device, or unsafe relay behavior on a reachable path. |
| Medium | Wrong behavior or lost protection that needs a specific but plausible trigger, or a gap that hides such defects. |
| Low | Small user effect, a contract text error, or hardening. |

## 2. Summary

| ID | Product | Severity | Confidence | Item |
|---|---|---|---|---|
| F-01 | `pwr` | High | Confirmed | Boot guard state does not survive a restart on the ESP32-C2 |
| F-02 | `status` | Medium | Confirmed | The current `status` build has the task watchdog panic off, because a stale `sdkconfig` hides `sdkconfig.defaults` |
| F-03 | All | Medium | Suspected | A deeply nested JSON body can overflow the HTTP server stack |
| F-04 | `pwr` | Medium | Confirmed | Protection timers drop every interval longer than 1.5 s, so an overload with alternate failed meter reads does not trip |
| F-05 | `pwr` | Medium | Confirmed | With the default settings, a meter that never starts leaves the relay on with no protection |
| F-06 | `pwr` | Medium | Suspected | No watchdog covers the owner task that runs protection |
| F-07 | Light | Medium | Confirmed | After a relay takeover, the first printer reports can show a stale error, a stale job name, and a false new job |
| F-08 | `pwr` | Medium | Confirmed | An empty Home Assistant payload cannot disable `limit_w` or `sustained_w`, although the contract says it does |
| F-09 | Light | Medium | Confirmed | The light precedence logic in `pd_light.c` has no host test |
| F-10 | All | Low | Confirmed | One invalid field in the stored settings record resets all settings, including Wi-Fi |
| F-11 | UI | Low | Confirmed | The UI can show old settings after a save, with no error |
| F-12 | UI | Low | Suspected | The UI can show old state as live after the device drops off the network |
| L-01 to L-21 | Various | Low | Various | See section 6 |

## 3. Recommended order

1. Do F-02 first. It is a build script change with one tool test, and every later `status` build
   depends on it.
2. Do F-03 and F-07 before the next `status` or `jetpack_v2` version that goes on a device.
3. Do F-01, F-04, F-05, and F-06 before the first PWR power-on with firmware from this repository.
   They do not replace gap G2.
4. Do F-08 to F-12 in any order.
5. Take the low items in section 6 when a change touches the same file.

## 4. Decisions for the owner

These items need a decision before implementation.

| Item | Decision | Recommendation |
|---|---|---|
| F-01 | Where the guard state lives on a chip without RTC memory: a `.noinit` RAM section, or NVS. | Use `.noinit` with the existing magic value. It adds no flash writes. Use NVS only if a bench check shows that the stock bootloader overwrites the section. |
| F-05 | Behavior when the meter gives no valid sample: keep the alert only, change the default of `meter_fail_off` to true, or hold the boot restore until the first valid sample. | Change the default to true. It uses the existing P8 path and needs no new state. |
| F-08 | Empty-payload support: implement it in the core, or remove it from the contract. | Remove it from the contract and remove the dead code. `POST /api/settings` can still clear the limits. |
| F-10 | Fallback for an invalid stored record: full defaults as today, or keep the `device`, `wifi`, and `ha` sections. | Keep full defaults and correct the contract text. Recovery uses the setup hotspot. The code change only saves a second entry of the Wi-Fi and Home Assistant values. |
| L-14 | Factory reset of a PWR: keep the Panda Touch bind, or erase it. | Keep it and document it. This is the current behavior. |

## 5. Main findings

### F-01 Boot guard state does not survive a restart on the ESP32-C2

- **Product:** `pwr`. The light products are not affected.
- **Evidence:**
  - `components/pd_common/pd_bootguard_esp.c:42` and `:44` declare `s_guard` and `s_hang_mark` with
    `RTC_NOINIT_ATTR`.
  - `products/pwr/sdkconfig` has no `CONFIG_SOC_RTC_FAST_MEM_SUPPORTED` and no
    `CONFIG_SOC_RTC_MEM_SUPPORTED`. `products/status/sdkconfig:24-25` has both.
  - `build/pwr/panda_pwr_open.map` places `s_guard` in `.bss` and `s_hang_mark` in `.sbss`.
    `build/status/panda_status_open.map` places the same objects in `.rtc_noinit`.
  - `pd_bootguard.c:53` starts a new count when the magic value is absent.
  - `products/pwr/DESIGN.md:117` lists `pd_bootguard*` as "Build for C2" with no caveat.
- **Effect:** Startup code clears `.bss` on every boot. The crash count is thus always zero, and
  `pd_guard_step` always returns the normal run action. A PWR build that crashes early restarts
  without limit. It does not enter safe mode, it does not switch to the other slot, and the web hang
  mark is lost. With `relay_boot` set to `on` or `last`, each restart can also restore the relay on.
- **Change:**
  1. Select the attribute at build time: `RTC_NOINIT_ATTR` when the target has RTC memory, and
     `__NOINIT_ATTR` when it has none. Keep the magic check that rejects power-on content.
  2. Correct the boot guard text in `products/pwr/DESIGN.md`.
- **Files:** `components/pd_common/pd_bootguard_esp.c`, `products/pwr/DESIGN.md`.
- **Verify:**
  - Build `pwr` and confirm in the map file that both objects are outside `.bss` and `.sbss`.
  - On a bench PWR with no mains load, force three panics in sequence and confirm safe mode. This
    check also shows whether the stock bootloader keeps the section.

### F-02 The current `status` build has the task watchdog panic off

- **Product:** `status` on this checkout. The cause applies to every product.
- **Evidence:**
  - `products/status/sdkconfig.defaults:30` sets `CONFIG_ESP_TASK_WDT_PANIC=y`.
  - `products/status/sdkconfig:1130` has `# CONFIG_ESP_TASK_WDT_PANIC is not set`. The file is older
    than `sdkconfig.defaults` (2026-11-03 07:47 against 14:29).
  - `build/status/config/sdkconfig.h` (image built 2026-11-05, version 0.7.9) does not define
    `CONFIG_ESP_TASK_WDT_PANIC`. The `jetpack_v2` and `pwr` builds define it.
  - ESP-IDF reads `sdkconfig.defaults` only when `sdkconfig` does not exist. `tools/build.sh:43-45`
    keeps `sdkconfig`, and `fullclean` removes only `build/`. `.gitignore` excludes the file, so the
    stale copy is local and not visible in review.
- **Effect:** In this build, a task watchdog timeout prints a warning and does not restart the chip.
  A hang that starves the idle task is not counted by the boot guard. Any later edit to
  `sdkconfig.defaults` is ignored in the same way. It is not verified that the installed image came
  from this build directory.
- **Change:**
  1. In `tools/build.sh`, delete `products/<slug>/sdkconfig` before each build, so that
     `sdkconfig.defaults` is the only configuration source.
  2. Rebuild `status` and confirm the option in `build/status/config/sdkconfig.h`.
- **Files:** `tools/build.sh`, `test/tools/run.sh`.
- **Verify:** Add a case to `test/tools/run.sh` with a stale `sdkconfig` fixture. Assert that the
  file is absent when the stubbed `idf.py` runs.

### F-03 A deeply nested JSON body can overflow the HTTP server stack

- **Product:** All.
- **Evidence:**
  - `pd_settings.c:555` (`pd_settings_apply_json`) and `pd_web.c:1068` (`command_read`) parse the raw
    request body with `cJSON_ParseWithLength`.
  - The body limits are 4096 bytes for settings and 1024 bytes for a command.
  - cJSON recurses once per nesting level, up to `CJSON_NESTING_LIMIT`, which is 1000. No project
    file lowers it.
  - `pd_web.c:2024` sets the HTTP server stack to 6144 bytes.
- **Not verified:** the stack bytes per nesting level. The crash was not reproduced on a device.
- **Effect:** A body of 1000 `[` characters makes the parser recurse 1000 levels on a 6 KiB stack.
  If the task overflows its stack, the chip restarts. Three such requests in sequence put the device
  in safe mode.
- **Change:** Lower the cJSON limit at build time with the compile definition
  `CJSON_NESTING_LIMIT=16` for all three products. The cJSON header reads the value through
  `#ifndef`. This also covers the Home Assistant parse sites in `pd_light_ha.c`. Confirm in the build
  output that the JSON component receives the definition. Give the host settings suite the same
  definition.
- **Files:** the three `products/<slug>/CMakeLists.txt` files, `test/host/settings/run.sh`.
- **Verify:** Extend `test/host/settings/test_settings.c`: a body nested 20 levels deep returns an
  error and changes no setting. A valid document at the maximum real depth is accepted.

### F-04 Protection timers drop every interval longer than 1.5 s

- **Product:** `pwr`.
- **Evidence:**
  - `products/pwr/main/pwr_protect.c:22-40` (`timer_feed`) adds the interval only when it is at most
    `PWR_SAMPLE_TOLERANCE_US`, and it always moves the reference time forward.
  - `pwr_protect.h:14` sets the tolerance to 1.5 s. The meter poll period is 1 s.
  - `pwr_meter_logic.c` (`pwr_meter_view_take_sample`) gives a sample only when current and power
    were both read in the same cycle.
  - `products/pwr/DESIGN.md:345` states that the check "uses elapsed time, not a sample count".
- **Effect:** If every second poll cycle fails a read, valid samples are about 2 s apart. Each
  interval adds nothing, so the accrued time for P1, P1b, and P2 stays at zero and a continuous
  overload does not trip. P8 does not act, because valid samples still arrive.
- **Change:** Raise `PWR_SAMPLE_TOLERANCE_US` so that missed poll cycles still add time. A value of
  5 s, equal to the P2 delay, covers up to four missed cycles in sequence. Update the host cases that
  fix the 1.5 s behavior. Do not add a current-only P2 path unless a bench run shows that power reads
  fail alone.
- **Files:** `products/pwr/main/pwr_protect.h`, and the related cases in `test/host/pwr_protect/`.
- **Verify:** Add a host trace with one failed cycle between good cycles at 9 A. Expect a P2 trip
  at 5 s of elapsed time. Keep the existing case that a five-sample transient does not trip.

### F-05 A meter that never starts leaves the relay on with no protection

- **Product:** `pwr`.
- **Evidence:**
  - `products/pwr/main/pwr_settings.c:39` sets `meter_fail_off` to false by default. This matches
    `products/pwr/DESIGN.md:634`.
  - `pwr_protect.c:227` trips P8 only when `meter_fail_off` is set. Without it, the only output is
    the `meter_fail` alert after 60 s.
  - `pwr_meter.c` (`init_step`) treats any register readback mismatch as an init failure and tries
    again every 5 s without limit.
  - `pwr_control_logic.c` (`pwr_logic_init`) restores the relay on for `relay_boot` `on` or `last`.
- **Effect:** The meter has never run on hardware. If one readback differs on the real part, no
  sample arrives, P1, P1b, and P2 never run, and the relay still switches on at boot.
- **Change:** See the decision in section 4. The recommended change is the default
  `meter_fail_off: true`.
- **Files:** `products/pwr/main/pwr_settings.c`, `products/pwr/API.md`, `products/pwr/DESIGN.md`,
  `ui/devserver.py`.
- **Verify:** Update the default in `test/host/pwr_settings/`. On the bench, start a PWR with the
  meter UART disconnected and no load, and confirm the trip after `meter_fail_min` minutes.

### F-06 No watchdog covers the owner task

- **Product:** `pwr`.
- **Evidence:**
  - `products/pwr/sdkconfig.defaults` enables the task watchdog for the idle task only.
  - No file in `products/pwr/main/` or `components/pd_common/` calls `esp_task_wdt_add`.
  - `products/pwr/DESIGN.md:339` says that protection "stops while the firmware is hung until the
    watchdog restarts it".
- **Effect:** The watchdog acts only when a task starves the idle task. If the owner task blocks
  while the idle task runs, the relay keeps its state and protection stops. No such block was found.
  Each owner wait is timed, or it takes a mutex with no time limit (`pwr_control.c:855`, `:868`,
  `:942`) that other tasks hold only for a short time.
- **Change:** Add the owner task to the task watchdog at its start, and reset the watchdog at the
  end of each iteration.
- **Files:** `products/pwr/main/pwr_control.c`.
- **Verify:** On the bench with no load, block the owner task in a test build and confirm the
  restart. Confirm also that the longest normal iteration (NVS commit plus one meter transaction)
  stays below the 5 s timeout.

### F-07 Stale merge state after a relay takeover

- **Product:** Light.
- **Evidence:**
  - `components/pd_common/pd_bambu_parse.c:637-690` (`pd_bp_apply_peer`) writes the snapshot, and it
    does not change `gcode_file`, `subtask`, `hms_error`, or `hms_warning` in the merge state.
  - `merge_print` in the same file recomputes `error` and `warning` from those flags on every
    report, and `merge_hms` returns early when a report has no `hms` array.
  - New-job detection compares the incoming file and subtask names with the stored names.
- **Effect:** A device had a printer connection, then followed another device, then takes the
  connection again. Its first partial report restores an error or warning that cleared in the
  meantime. The job name goes back to the old job. The first full report then counts as a new job:
  `job_gen` increases, which ends the finished hold and wakes standby in `pd_light.c`. A restart or
  an update of the other device is a typical trigger.
- **Change:** In `pd_bp_apply_peer`, clear `gcode_file` and `subtask`, set `hms_warning` and
  `hms_error` from the peer snapshot, and set `gcode_running` when the peer phase is preparing or
  printing.
- **Files:** `components/pd_common/pd_bambu_parse.c`.
- **Verify:** Extend `test/host/printer/test_printer.c`: merge `hms_fatal.json`, apply a peer
  snapshot with no error, merge `delta_temps.json`, and assert that `error` is false. Assert also
  that a later full report with a different `gcode_file` does not increase `job_gen`.

### F-08 Empty Home Assistant payload cannot disable a PWR limit

- **Product:** `pwr`.
- **Evidence:**
  - `components/pd_common/pd_ha.c:374` drops every MQTT message with zero length before the queue.
  - `products/pwr/main/pwr_ha.c:382` handles an empty payload on a nullable topic. That branch
    cannot run.
  - `products/pwr/API.md` says that `limit_w` and `sustained_w` accept "empty to disable".
- **Effect:** An empty publish to `<base>/limit_w/set` is ignored with no log line. The limit stays
  set, which is the safe direction, and the contract is wrong.
- **Change:** See the decision in section 4. The recommended change removes the claim from
  `products/pwr/API.md` and removes the dead branch and the `nullable` field.
- **Files:** `products/pwr/main/pwr_ha.c`, `products/pwr/API.md`.
- **Verify:** Build `pwr`. Compare the Home Assistant table in `products/pwr/API.md` with
  `pwr_ha.c`.

### F-09 The light precedence logic has no host test

- **Product:** Light.
- **Evidence:** No suite under `test/host/` builds `pd_light.c`. The functions `resolve_state`,
  `update_hold`, `update_standby`, `choose_plan`, `update_progress`, `limit_strings`, and
  `source_pixel` are pure logic in a file that also calls the LED driver.
- **Effect:** The precedence order in `docs/DESIGN.md` section 7 is the main light behavior. A
  change in the order of `choose_plan` passes every current test. Item L-06 also cannot be tested on
  the host today.
- **Change:** Add a host suite that includes `pd_light.c` directly, with stubs for the LED strip
  driver, the timer, and FreeRTOS. `test/host/settings/test_settings.c` already uses this pattern.
  Do not move code.
- **Files:** a new suite under `test/host/`.
- **Verify:** Table tests for each precedence pair, the finished hold start and cancel, the standby
  wake, and the pixel mapping for 12 and 25 pixels. Change the order of two branches in
  `choose_plan` temporarily and confirm that the suite fails.

### F-10 One invalid stored field resets all settings

- **Product:** All.
- **Evidence:** `components/pd_common/pd_settings.c:479-480` (`pd_settings_init`) loads full
  defaults when the stored patch fails validation. The load uses the strict validators, so one
  effect name that the running build does not know fails the whole record.
- **Effect:** After a downgrade or a `boot_inactive` to an older build, the device loses its Wi-Fi
  network, Home Assistant broker, and printer binding, and it starts the setup hotspot. The next save
  overwrites the old record. `docs/API.md` says that the older firmware "loads default settings",
  and it does not name the lost network settings. On PWR, the same path sets `relay_boot` back to
  `last`.
- **Change:** See the decision in section 4. The recommended change adds to the downgrade text in
  `docs/API.md` and `products/pwr/API.md` that the defaults include the Wi-Fi and Home Assistant
  values, and for PWR the `relay_boot` value.
- **Files:** `docs/API.md`, `products/pwr/API.md`.
- **Verify:** Document review. If the owner selects the code change, extend
  `test_bad_stored_record` in `test/host/settings/test_settings.c`: a record with a valid `wifi`
  section and an invalid light effect keeps the network values.

### F-11 The UI can show old settings after a save

- **Product:** UI, both families.
- **Evidence:** `ui/src/api/http.ts:59-66` (`saveCfg`) ignores a failed reload. Its comment names a
  later reload on the next state update, and no such reload exists. `ui/src/api/live.ts` reloads
  settings only when `reach` changes from false to true.
- **Effect:** A save succeeds and the reload fails. The UI then shows the old values with no error.
  The values correct themselves when the tab is hidden and shown again, when the device becomes
  reachable again, or when the user opens the Lights, Printer lights, or Power page
  (`ui/src/main.tsx:58-75`).
- **Change:** In the `saveCfg` catch, schedule one `refreshCfg()` call after 3 s. Correct the
  comment.
- **Files:** `ui/src/api/http.ts`.
- **Verify:** Add a unit test with a stubbed `fetch` and a fake clock: the reload fails, 3 s pass,
  and `deviceCfg` then holds the new values. No test file exists for `ui/src/api/` today.

### F-12 The UI can show old state as live after the device drops off the network

- **Product:** UI, both families.
- **Evidence:** In `ui/src/api/live.ts` (`startLive`), the silent-socket check calls `ws.close()`
  after 12 s without a message. Polling and the reconnect timer start only in `onclose`.
- **Not verified:** the time that a browser waits for the close handshake.
- **Effect:** When the device loses power or Wi-Fi, no TCP close arrives. `close()` then waits for
  the close handshake, and `onclose` can come much later. Until then the UI does not poll, does not
  reconnect, and marks the device as reachable. The device itself is not affected.
- **Change:** In the silent-socket check, save the socket, set `LIVE.ws` to null and `LIVE.up` to
  false, call `pollStart()` and `wsRetry()`, then call `close()` on the saved socket. The `onclose`
  handler already ignores a socket that is not the current one.
- **Files:** `ui/src/api/live.ts`.
- **Verify:** Add a unit test with a fake `WebSocket` whose `close()` never calls `onclose`, and a
  fake clock. Assert that polling starts at the 12 s limit.

## 6. Low findings

Each row is confirmed in source unless the row says "suspected".

### Printer and relay

| ID | Item | Change | Verify |
|---|---|---|---|
| L-01 | `pd_bambu.c:338` builds the MQTT topic from the stored serial with no case change. A lower-case serial from a direct `POST /api/settings` or an edited settings file connects and never receives a report. The setup wizard already converts to upper case. | Convert the serial to upper case in `patch_printer` (`pd_light_settings.c`). | Settings host test: a lower-case serial is stored in upper case. |
| L-02 | `pd_bambu_request_full` (`pd_bambu.c:556`) records the 5-minute `pushall` time before the request is sent. A refresh just before a disconnect, or a failed publish, uses the window with no request sent. | Record the time only after the publish returns a valid message ID. | Hardware check: refresh with the printer link interrupted, then confirm that the next session sends `pushall` immediately. |

### Home Assistant

| ID | Item | Change | Verify |
|---|---|---|---|
| L-03 | `pd_ha_defer_flush` (`pd_ha.c:278`) moves the settings save to 2 s after the latest command. Commands that arrive every second never save, and a power loss then loses all of them. | Set the save time only when no save is pending. | Hardware log of the save lines during a scripted sequence with one command each second. |
| L-04 | `pd_ha.c:609` applies the 500 ms publish limit before the force flag, and the caller has already cleared the flag. A Home Assistant `online` message within 500 ms of a publish gets no refresh for a maximum of 30 s. | Keep the force flag set when the rate limit stops a forced publish. | Broker sequence: state change, then `online` within 500 ms. |
| L-05 | The logo command in `pd_light_ha.c` refuses the whole message for an effect that the logo does not support. `docs/API.md:536` says only that the effect is ignored. | Align the sentence in `docs/API.md` with the code. | Document review. |

### Light engine

| ID | Item | Change | Verify |
|---|---|---|---|
| L-06 | `render_logo` counts the logo current toward the `jetpack_v2` budget when the logo driver failed at boot. The ring then dims for a logo that is off. | Set the logo output count to zero when the logo strip is absent. | Host test in the suite of F-09. |
| L-07 | `pd_light.c:1211` waits `pdMS_TO_TICKS(PD_LIGHT_FRAME_MS)`, and the constant is 33 ms. At 100 Hz ticks this is 3 ticks, which is 30 ms and about 33 frames each second. `docs/DESIGN.md` says 30. Animation time comes from the timer, so the output is correct. | Correct the number in `docs/DESIGN.md`. | Document review. |

### Core, settings, and web

| ID | Item | Change | Verify |
|---|---|---|---|
| L-08 | `pd_web.c:1902` detects a cleared event log only when the sequence number decreases. If a new event arrives in the 250 ms before the next push, a second open browser tab keeps the old events. The tab that clears the log is correct. | Send the full, empty log to all clients from the `log_clear` command handler (`pd_web.c:1206`). | Two tabs on the mock or a device: clear in one tab during Wi-Fi events, and confirm that the other tab is empty. |
| L-09 | Suspected. Only the scan-done event clears `s_scan_busy` in `pd_net.c`. If the driver drops that event when a join stops a scan, the network list shows a scan until restart. Driver behavior was not read. | Clear `s_scan_busy` after 15 s. | Hardware check during setup. |
| L-10 | `handle_settings_post` in `pd_web.c` replies `400` when the settings commit fails with a flash error or with no memory. | Reply `500` for those two causes. Update the sentence in `docs/API.md`. | Document review, and the existing `test_persist_flags` case for the unchanged state. |
| L-11 | `docs/API.md:35` says that an absent `wifi.password` keeps the stored value. `patch_wifi` clears it when `wifi.ssid` changes. The UI depends on the code behavior. | Add that sentence to `docs/API.md`. | Document review. |
| L-12 | The free stack of the HTTP server task is not measured. The settings path holds several copies of `pd_settings_t` (784 bytes each) on a 6144-byte stack. | In a test build, log the stack high-water mark after a settings save. Do this with the F-03 check. | Save a maximum-size settings document on a `status` unit and read the log. |

### PWR

| ID | Item | Change | Verify |
|---|---|---|---|
| L-13 | In the owner iteration of `pwr_control.c`, a trip switches the relay off immediately, and the lockout record is written after the meter step. This lengthens the window of gap G21 by one meter transaction. | Write the lockout record directly after the trip. | `test/host/pwr_control/`. |
| L-14 | `pd_settings_factory_reset` erases only the settings key in a power build, so the `touch_peer` record stays. `products/pwr/API.md:365` lists only three records that stay. | See section 4. Add `touch_peer` to the sentence. | Document review. |
| L-15 | The relay has no minimum time between changes. Eight queued commands in one 400 ms window each switch the mains relay. A defective Home Assistant automation is the trigger. | Refuse an on command within 1 s of the last change. Never delay an off command or a trip. | `test/host/pwr_control/`. |
| L-16 | `pwr_logic_command` runs a pending trip first, then the command overwrites the log effect. The trip log line can be lost. The outputs and the stored records are correct. | Keep the trip effect and the command effect separate, and apply both. | `test/host/pwr_control/`. |
| L-17 | When the stored Touch peer fails to install at boot, the link stays in its error state until a restart or a new bind. `s_touch_tried` (`pwr_control.c:753`) allows one attempt. | Document the recovery in `products/pwr/API.md`. | Document review. |
| L-18 | Suspected. The power build has three HTTP sockets (`pd_web.c:50`) and allows three WebSocket clients. With three UI tabs open, a command request depends on the server closing the oldest socket. That path was not traced. | Allow two WebSocket clients in the power build. | Bench check with three WebSocket clients and one `POST /api/command`. |

### UI and mock

| ID | Item | Change | Verify |
|---|---|---|---|
| L-19 | `api()` in `ui/src/api/http.ts` returns `null` for a 2xx reply that is not JSON. A caller that reads a field then throws an unrelated error. A captive portal page is the trigger. | Throw the HTTP error when the body of a 2xx reply is not a JSON object. | Unit test with an HTML body. |
| L-20 | `pollState` in `live.ts` has no guard for a request in progress. A slow poll reply can replace newer WebSocket state for a maximum of 5 s. | Ignore a poll reply while the socket is up. | The unit test of F-12. |
| L-21 | The light mock in `ui/devserver.py` differs from `docs/API.md` in three places. The error texts for a product without a microphone are different. Light fields have no range checks. `features.diagnostics` is true on the `jetpack` mock, which has no diagnostics routes. | Align the mock with the contract. | Extend `ui/test_devserver.py`. |

## 7. Areas checked with no finding

- Relay packet codec: every length is checked, and the largest packet is 182 bytes in a 256-byte buffer.
- DDP parser: length, offset, and pixel limits hold for untrusted packets.
- Effect engine: no division by zero and no array overrun for 1 to 100 pixels, the ring, and the logo.
- Settings locks: writers are serialized, and `pd_settings_changed()` runs after both locks are released.
- Stored record size: the 2048-byte limit and a failed flash write leave memory and flash unchanged.
- WebSocket push: the three-client limit, the drop of a failed client, and the 250 ms gap match `docs/API.md`.
- OTA: header checks, wrong-project refusal, one upload at a time, and image verification before the boot slot changes.
- Boot guard rules in `pd_bootguard.c` match the table in `docs/DESIGN.md`. F-01 is about storage only.
- PWR output pins: the level is set before the pin becomes an output, before `pd_start`. Safe mode does not start the owner task.
- PWR commands from all four sources go through the owner task, the OTA gate, and the trip check. The sources are HTTP, Home Assistant, the button, and the Panda Touch.
- PWR persistence: the lockout is written before the relay state, and an off change is written before the command result. Corrupt records fail to the safe side.
- ESP-NOW receive callback: length check, copy, and queue only. The frame codec checks length and CRC before each read.
- PWR settings ranges, the state document, and command status codes match `products/pwr/API.md`.
- Build and install scripts: product metadata parsing, wrong-product refusal, the version check after upload, the slot size check, and the UI size gate.

## 8. Open measurements and areas not reviewed

A later review can start here.

Measurements and test gaps with no observed defect:

- Idle report interval of the printer. If an idle printer sends no report for more than 60 s, the
  link goes stale between 5-minute `pushall` requests, and the relay role can move between devices.
  Read the event log of an idle `status` unit for 10 minutes before any change to `pd_printer.c`.
- `pd_bambu.c` has no host test for fragment reassembly, the 5-minute `pushall` rule, and the
  reconnect delay.
- `pd_ddp.c` has no host test for the 2.5 s stream timeout.
- A full list of pure-logic modules without a host test was not made. F-09 and the two gaps above
  are the ones that the area reviews found.

Areas not reviewed:

- The Touch channel policy in `pd_net.c`: hotspot channel, reconnect, and channel change during a
  bind. This is the part of gap G15 that is code.
- The ESP32-C2 RAM budget against `products/pwr/DESIGN.md` section 10.
- `docs/API.md` from the Home Assistant section onward was compared for Home Assistant only. The UDP
  sharing section was compared for the relay roles only.
- The bodies of the host tests. The review used their names and build lists to find gaps, and it
  did not examine each assertion.
- The stock tool scripts of `status` and `jetpack_v2`, and `products/pwr/tools/image_check.py`.
- UI screens and components. Only the API client, the live update layer, and the helper libraries
  were read.
- Behavior inside ESP-IDF, esp-mqtt, lwIP, and the Wi-Fi driver.

## 9. Status, 2026-11-15

Each item was checked again against the source after commit `9211e01`. No device check ran for the
changes of this date. The three products build, and all host, tool, mock, and UI unit tests pass.

Decisions of section 4: commit `de1ca5b` uses `.noinit` for F-01 and the default `true` for F-05. For
F-08, F-10, and L-14 this check applied the recommendation. The owner did not confirm these three.

### Fixed before this check (commit `de1ca5b`)

| ID | Result |
|---|---|
| F-01 | The guard state uses `.noinit` on the ESP32-C2. Three panics started safe mode on the owner's PWR (`products/pwr/DESIGN.md`, gap G23). |
| F-04 | `PWR_SAMPLE_TOLERANCE_US` is 5 s. `test_p2_alternate_failed_polls_trip` covers the trace. |
| F-05 | `meter_fail_off` is `true` by default in the firmware, the contract, and the mock. The bench check with the meter disconnected is not run. |
| F-06 | The task watchdog watches the owner task. The longest iteration is not measured. |

### Fixed on 2026-11-15

| ID | Result | Check |
|---|---|---|
| F-02 | `tools/build.sh` deletes `products/<slug>/sdkconfig` before each build. | Tool test with a stale file. The new `status` build defines `CONFIG_ESP_TASK_WDT_PANIC`. |
| F-03 | Each product sets `CJSON_NESTING_LIMIT=16` as a build compile option. | `test_nesting_limit`. `cJSON.c` has the definition in `build/pwr/compile_commands.json`. |
| F-07 | `pd_bp_apply_peer` clears the stored job names and sets the HMS flags from the peer. `hms_error` is set only when the peer has an error and `print_error` is 0. `gcode_running` is not changed. | `test_peer_takeover_state`. |
| F-08 | The empty-payload claim and its dead code are removed. | Build of `pwr`. |
| F-09 | New suite `test/host/light/` includes `pd_light.c` directly. It covers nine adjacent precedence pairs, the finished hold, standby, the pixel mapping, and the current limit. Pairs (7,8), (8,9), and (9,10) cannot be active together with valid settings. | The suite fails with two `choose_plan` branches in the opposite order. |
| F-10 | `docs/API.md` and `products/pwr/API.md` name the lost network values, and for PWR the `relay_boot` value. No code change. | Document review. |
| F-11 | `saveCfg` schedules one settings reload 3 s after a failed reload. | `ui/src/lib/http.test.ts`. |
| F-12 | The silent-socket check starts polling and the reconnect before it closes the socket. | `ui/src/lib/live.test.ts`. |
| L-01 | `patch_printer` stores the serial in upper case. | `test_serial_upper_case`. |
| L-03 | A pending settings save keeps its time. | Source review. No host suite builds `pd_ha.c`. |
| L-04 | A forced state publish that the 500 ms limit stops stays requested. This also applies to the publish after a reconnect. | Source review. |
| L-05 | `docs/API.md` says that the whole logo message is ignored. | Document review. |
| L-06 | A logo strip that failed at boot does not count toward the current limit. | Test in `test/host/light/`. |
| L-08 | `log_clear` sends the cleared log to all clients and moves the push cursor to the sequence number that it sent. The UI replaces its log when a log message has a lower `seq`. The server change alone had no effect, because the UI appended the empty message. | `ui/src/lib/live.test.ts` for the UI rule. The server part is not run with two tabs. |
| L-10 | A settings save that fails with no memory or a flash error answers `500`. | Source review. |
| L-11 | `docs/API.md` has the `wifi.ssid` exception. | Document review. |
| L-14 | `products/pwr/API.md` lists `touch_peer`. | Document review. |
| L-17 | `products/pwr/API.md` names a restart as the recovery. A new bind does not recover a failed link start. | Document review. |
| L-19 | `api()` throws the HTTP error for a 2xx reply that is not a JSON object. | `ui/src/lib/http.test.ts`. |
| L-20 | A poll reply is ignored while the socket is up. | `ui/src/lib/live.test.ts`. |
| L-21 | The light mock uses the firmware refusals for a product without a microphone and checks the documented light ranges. The `features.diagnostics` part of the finding was wrong: `true` matches the firmware and `docs/API.md` for `jetpack_v2`. The mock has no diagnostics routes. | `test_light_ranges` in `ui/test_devserver.py` for the ranges. The microphone change has no test: the mock refused the three cases before the change, and a test must not assert the error text. |

### Not included

| ID | Reason |
|---|---|
| L-02 | The fix moves the time record into the client task at three call sites, and no host suite builds `pd_bambu.c`. The effect is one refresh without a `pushall` in 5 minutes. |
| L-07 | `docs/DESIGN.md` is not in the tree after commit `9211e01`. The output is correct. `AGENTS.md` and `products/status/README.md` say 30 fps, and the real rate is about 33. |
| L-09 | Suspected only. The driver behavior is not known. Do the change if a device shows a scan that does not end. |
| L-12 | A measurement on a device. No device check ran. Do it with the next `status` install. |
| L-13 | A trip on a new sample is already written in the same iteration. Only a trip without a sample waits for one meter transaction, and gap G21 stays open with or without the change. |
| L-15 | Open decision. A 1 s refusal of an on command also stops a Home Assistant power cycle that sends off and then on, and it changes the command contract. |
| L-16 | Not reachable. After a trip, the admission rule refuses an on command and an off command finds the relay off, so no command writes a second log effect. |
| L-18 | Suspected only. The HTTP server closes the least recently used socket (`lru_purge_enable`). The check with three WebSocket clients on a PWR is not run (`products/pwr/DESIGN.md`). |

### Open after this check

- `docs/DESIGN.md` was deleted in commit `9211e01`. `AGENTS.md`, `README.md`, `docs/API.md`, and source
  comments still refer to it. The precedence order of the light engine now exists only in
  `pd_light.c` and in `test/host/light/test_light.c`.
- Device checks that this review asked for and that are not run: F-05 (meter disconnected), F-06
  (longest owner iteration), L-08 (two tabs), L-12 (stack high-water mark).

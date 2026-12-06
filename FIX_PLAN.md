# NetworkTray / NMDaemonClient: fix plan

Date: 2026-12-05. The problem IDs (C*, S*, W*, N*, M*) refer to `PROBLEMS.md` in this directory. The D* IDs refer to `/usr/home/peter/Programming/nmdaemon/PROBLEMS.md`.

## 0. What changed since the analysis (re-check of 2026-12-05)

### nmdaemon (commits `4cadd96`..`51bd150`), checked against the source
| ID | State | What it means for the client |
|----|-------|------------------------------|
| D1 | Client side fixed (`92bd1df`). Daemon now parses several JSON values from one `read()` ("Problem 1"). A request split across two `read()` calls ("Problem 2") is still not handled. | Client requests must stay well below 8 KB and be sent with one `write()` (they are). On a timeout the client must reconnect, because a dropped request can still desynchronise replies (see C2). |
| D2 | Fixed. A failed scan wait now returns the previous scan results instead of `ERROR`. | `WIFI_SCAN` errors from the daemon are now rare. N1 is still needed for transport errors. |
| D3 | Fixed. `WPA_CONNECT` by SSID to the already-connected network returns `SUCCESS` immediately. | — |
| D4a/b | Fixed. Exact SSID/BSSID/id matching; an enabled duplicate is preferred over a disabled one. | Fewer false `ERROR`s. Duplicates created by the client (W5) are still a problem when all of them are disabled. |
| D4c | Fixed. `WPA_CONNECT` now returns `SUCCESS`, `ERROR` (could not even try), `TIMEOUT` (never reached `COMPLETED`: wrong key, out of range, driver) or `NETID MISMATCH` (`COMPLETED` on another network). All except plain `ERROR` include the last status as `DATA`. | W1 must be reworked around these values. The client's copy of `nmjsonconst.h` has no `TIMEOUT` / `NETID MISMATCH` (M7). |
| D5 | Fixed. | — |
| D6, D7 | Documented in `doc/commands.md`. | Confirms the S3 fix (use the `UP` flag) and the W5 fix (connect by network ID after `WPA_ADD`). |
| D8 | Fixed (exact BSSID match; receiver sleep removed; dispatcher uses a condition variable). | Replies come ~0.5–0.7 s faster. |

Not changed in nmdaemon, worth knowing:
- `AUTHENTICATION FAILED`, `NOT AVAILABLE` and `DRIVER REQUEST FAILED` are returned only by `WPA_SELECT` (`nmworkerwpa.cpp:1085-1108`), never by `WPA_CONNECT`. The tray's handling of these three in `slotWifiConnectError` is therefore dead code for the commands it actually sends.
- `nmjsonconst.h` is now installed to `${PREFIX}/include/nmdaemon/` by nmdaemon's CMake. It is not installed on this machine yet.

### pc-networkmanager
- **C1 fixed** in `92bd1df` (`AsyncSendRequest` writes only the real request bytes). `PROBLEMS.md` doesn't record this yet.
- Every other problem in `PROBLEMS.md` is still present. The source is unchanged apart from C1. Line numbers in `nmdaemonclient.cpp` after line 135 have moved by +8.
- New, minor:
  - **C1b:** a request longer than 8191 bytes is silently cut off by `strlcpy` (`nmdaemonclient.cpp:131`), and the daemon then receives invalid JSON. It should be refused with an error instead.
  - **X1:** in `wificonfig/wificonfigwidgetbase.cpp:1203`, `QString(netid)` builds a one-character string from the int; it should be `QString::number(netid)`. `slotStartRescan` (`:336`) adds a new connection on every rescan, the same pattern as W2. This is outside NetworkTray, but it shares the client layer and is touched by phase 2.

### Other subprojects that share `src/NMDaemonClient`
NetworkTray, wificonfig, ethernetconfig and NetworkManager all compile `NMDaemonClient.pri`. Rules for every phase:
- Don't change or remove existing signals or public methods. Add new ones next to them.
- `wificonfig` uses the old string-based connects on `successWifiConnect(int)`, `errorWifiConnect(int,QString)`, `successWifiNetAdd`, `wifiNetStatusUpdated`, `UpdatedWpaNetworkList` and `dataError`.
- `ethernetconfig` uses `ifStatusUpdated` and `dataError`.
- Every phase ends with a full build of `src/src.pro`, so all four programs are compiled.

---

## Phase 1 — Communication layer (`src/NMDaemonClient/nmdaemonclient.*`)
Goal: no hangs, no "Cannot acquire write lock", automatic recovery after an nmdaemon restart. No public API changes.

1. **C2: timeouts and reconnect**
   - Set the socket read timeout per command. Use `CONNECT_READ_WAIT_TIME_MSEC` for `WPA_CONNECT`, `SCAN_READ_WAIT_TIME_MSEC` for `WIFI_SCAN` / `WPA_SCAN`, and `DEFAULT_READ_WAIT_TIME_MSEC` for everything else. Check the values against the daemon's worst case: the `WPA_CONNECT` reassociate wait plus the interface down/up workaround loop, and the 5 s scan wait plus `execCmdScanResults`. Increase them if needed.
   - On a short write, read error, EOF or timeout: close the socket and set `isConnected = false` (a new `ResetConnection()`), so the next request reconnects. Closing is required: otherwise a late reply would be taken as the reply to the next request.
   - Check that `sockpp::unix_connector::connect()` works on a closed connector object. If not, recreate `nmdUnixSocket`.
2. **C5: lock**
   - Replace the check-then-`acquire()` code (`:97-127`) and the conditional releases (`:80-81`, `:148`, `:159`, `:170-171`) with `tryAcquire(1, timeout)` plus a small RAII guard that releases exactly once.
   - Remove the `processEvents()` call from the pool thread (`:109`).
3. **C1b:** refuse requests of `NM_MAXBUF-1` bytes or more with a logged error and an exception, instead of cutting them off.
4. **C4:** take the `DATA` from the request's own return value everywhere instead of `lastJsonReceived`:
   - `NMDaemonCheckStatus::UpdateStatusWifi` (`nmdaemoncheckstatus.cpp:97, 122, 134`)
   - `IsDhcp4Enabled` (`nmdaemonclient.cpp:866`)
   - `GetRouteDefault4` (`:1095, :1110`)

   `lastJsonReceived` then stays only for logging.
5. **C6:**
   - Every `dataError` emit uses `(source, message)`. Only `slotCheckDataResult` (`:830`, dead code path) needs swapping.
   - Rename `NetworkTray::slotShowError(QString message, QString source)` to `(QString source, QString message)`.
   - wificonfig and ethernetconfig already use this order.
6. **C3 (short-term guard):** in `NMDaemonCheckStatus`, add `updateInProgress` and `updatePending` flags.
   - When `UpdateStatus()` is called while an update is already running, it only sets `updatePending` and returns.
   - At the end, if `updatePending` is set, it schedules one more run with `QTimer::singleShot(0, ...)`.
   - This stops nested refreshes from overwriting each other.

**Test:**
- Run the tray for 30+ minutes, opening the menu often. Check the log has no "Cannot acquire write lock" and no requests without a reply.
- Run `service nmdaemon restart` while the tray is running. The tray must recover by the next refresh, with no restart.
- Stop nmdaemon. There must be no hang, and at most one error message per failed operation.
- Build and briefly run wificonfig and ethernetconfig.

## Phase 2 — Status model (`src/NMDaemonClient/nmdaemoncheckstatus.*`)
Goal: the saved status is always complete and consistent; there is exactly one "status changed" notification per refresh; there are no unneeded scans.

1. **S2:** build `lastIfStatus`, `lastJailStatus`, `lastWifiNetStatus` and `lastWifiIfStatus` in local variables. Assign them only when the request succeeds. On failure, keep the previous values.
2. **S4 / M5: timer handling**
   - `UpdateStatusInterfaces`, `UpdateStatusJails` and `UpdateStatusWifi` no longer touch `timerMonitoring`.
   - `StartMonitoring(bool refreshNow = true)` keeps the current default behaviour for existing callers. NetworkTray passes `false` when it has just refreshed.
3. **New signal `statusUpdated()`**, emitted once at the end of `UpdateStatus()`. The existing `ifStatusUpdated`, `jailStatusUpdated` and `wifiNetStatusUpdated` stay as they are for wificonfig and ethernetconfig.
4. **S3:** add `isUp(ifname)`, which reads the `UP` flag from `IF_LIST`. The Wi-Fi refresh then works as follows:
   - **Interface down:** don't scan, and clear that interface's network list.
   - **Interface up but not associated** (`NO_CARRIER`): scan.
   - `getIfMedia` remains for display only.
5. **N1 / N2: two kinds of scan.**
   - **Periodic refresh:** `WIFI_SCAN_RESULTS`, which is the cached result of the scans wpa_supplicant runs by itself.
   - **New `ScanWifi(ifname)`:** an active `WIFI_SCAN`. It runs when the user chooses "Scan Wifi", when the menu opens and the last active scan is older than about 60 s, and in wificonfig's `slotStartRescan` (switch it from `UpdateStatus()` to `ScanWifi()`, and fix its repeated `connect` from X1).
   - If a scan request fails, keep the previous results for that interface.
6. ~~**Cheap fast status poll**~~ — dropped: polling frequency stays unchanged for now (decision 2).
7. **S5 (strength calculation):** move the `(|noise|-|signal|)*4` formula, repeated at `:180`, `:212` and `:244`, into one helper that limits the result to 0..100. Real data showed values of 248–252%.
8. **S7 (empty BSSID while connected):** in `GetLastIfWifiNetwork()`, treat the interface as connected when `WIFI_STATUS` has a non-empty SSID and `IF_LIST` reports `ASSOCIATED`, even if the BSSID is empty. Match the scan entry by BSSID first, then by SSID (strongest entry).

**Test:**
- Disconnect from Wi-Fi with the interface still up: the network list must still be filled.
- `IF_DISABLE` the wlan: no scans in the nmdaemon log, and the list is emptied.
- `IF_ENABLE` it: scans start again.
- Connect or disconnect from outside the tray (`wpa_cli`): the tray shows the change by the next refresh.
- Repeat full refreshes while connected: the connected network is never reported as disconnected (S7).
- wificonfig "Rescan" still fills its list.

## Phase 3 — NetworkTray status, icon and menu (`src/NetworkTray/*`)
1. **S1:** remove the 2.5 s throttle (`NetworkTray.cpp:449`). Connect only `statusUpdated()` to `UpdateStatus`. Remove the connections to `wifiIfListUpdated` / `wifiIfStatusUpdated`, which are never emitted.
2. **S5: icons**
   - Use `QIcon::fromTheme(name, <icon from qrc>)` for every status icon.
   - Add a separate "no connection" icon. `nm-no-connection.png` exists in `pics/24x24` and `pics/256x256`; add it to `pics.qrc`.
   - **Disconnected:** "no connection" icon.
   - **Connected, strength known:** `nm-signal-NN`.
   - **Connected, strength unknown** (BSSID not in the scan results): keep the last strength. If there is none, use `nm-signal-50` rather than the disconnected icon.
   - Set a tooltip with interface, SSID, strength and IPv4 address.
   - **Wired:** the `StatusAction` icon follows up/down (`:252`).
3. **S6: network entries in the menu**
   - Find entries by `action->data()` (the SSID), not by the first word of the text.
   - Merge networks with the same SSID, keeping the strongest signal.
   - Sort by signal.
   - Call `deleteLater()` on removed entries.
   - Share one function between `programInit` and `UpdateStatus`, so the code that builds the list isn't duplicated.
4. **Menu open (`setActiveScanTimeout`):** the deferred `ScanWifi(IfName, 60 s)` and `StartMonitoring(false)` are already in place (2026-12-06 scan policy). Left for phase 3: drop the remaining `StopMonitoring()`/`UpdateStatus()` (refresh via `statusUpdated()` instead). **Menu close:** go back to the idle interval (already done).
5. **M2:**
   - `main.cpp`: remove `sleep(2)`.
   - Create a tray for a wireless interface even when its `STATUS` is missing or `UNKNOWN`: select it by the `wlan` name prefix or by `MEDIA`, not by `STATUS`.
6. **M3:** remove the unused `dialogEthernetConfig` (`NetworkTray.cpp:50`, `NetworkTray.h:41`).
7. **M4:** `slotQuit()` calls `qApp->quit()` instead of `exit(0)`.
8. **M5:** `checkIfStatus()` does a single `UpdateStatus()`.

**Test:**
- Start the tray connected, disconnected, with the wlan down, and with an icon theme that lacks the `nm-signal-*` icons.
- Check the icon, tooltip and menu in each case.
- A network whose SSID contains spaces appears and keeps its place.
- Several access points with the same SSID show one entry.

## Phase 4 — Wi-Fi connect flow
1. **M7 (needed first):** bring the client's copy of `src/nmdaemon/nmjsonconst.h` up to date with nmdaemon's (at least `TIMEOUT`, `NETID MISMATCH`, `NO DATA`, `REQUEST`, `SOCKET`, `EVENT`). See decision 1.
2. **W1: interpret the result in `NMDaemonClient::CheckConnectSuccess`**

   | Result from nmdaemon | Client treats it as |
   |---|---|
   | `SUCCESS` | success |
   | `NETID MISMATCH` with `DATA.ssid` == requested SSID | success (wpa_supplicant used a duplicate entry) |
   | `NETID MISMATCH` with a different SSID | failure: "could not connect to X, still connected to Y" |
   | `TIMEOUT` | failure, with a hint that the key may be wrong |
   | `ERROR` | failure: generic error, no key dialog |
   | transport error or exception | failure, also signalled with `errorWifiConnect` |

   The existing signals stay: `errorWifiConnect(ssid, result)` gets the daemon's `RESULT` string; `errorWifiConnect(int, QString)` stays for wificonfig. Fix the "Cannot connect" message in wificonfig (X1).
3. **W1 (tray side), `slotWifiConnectError`:**
   - Open the key dialog only for `TIMEOUT`, and only for a secured network. The security type comes from `GetLastNetsWifiDetails`.
   - Show an information box for `NETID MISMATCH` and `ERROR`.
   - Keep the `NOT AVAILABLE` / `AUTHENTICATION FAILED` / `DRIVER REQUEST FAILED` branches only if we decide to use `WPA_SELECT` (see decision 3); otherwise remove them.
4. **W2 / W4:**
   - Connect `successWifiConnect`, `errorWifiConnect`, `successWifiNetAdd` and `errorWifiNetAdd` once in `programInit`, with function-pointer `connect()` (use `QOverload` for the overloaded signals).
   - Remove the string-based connects in `connectWifiNetwork` and `slotWifiConnectError`; this also fixes the 3-vs-4 argument mismatch.
   - Create the netKey dialog connections once per dialog with function pointers.
5. **W3:** remove the retry machinery (`numWifiConnectRetries`, the `DRIVER REQUEST FAILED` retry timer). `WPA_CONNECT` never returns that result, and the counter never worked. Replace the "ignore clicks while busy" behaviour with an explicit `connectInProgress` flag.
6. **W5: duplicates**
   - `slotWifiConnectNetwork(ssid, netid)` connects with `ConnectWifiNetwork(IfName, netid)`.
   - Refresh `WPAConfiguredNetworks` (`UpdateWpaNetworkList`) after add, PSK update and successful connect, and whenever the menu opens and the interface is up. Remove the "only when not `NO_CARRIER`" condition in `programInit` (`:164`).
   - If `WPAConfiguredNetworks` is still null when a network is clicked, load it then instead of returning silently (`:304`).
7. **W6:** for an unconfigured network whose security type is `OPEN` (from the scan details), add it without the key dialog and connect by the returned network ID.
8. **W7 / M6: always restart monitoring**
   - Every operation that calls `StopMonitoring()` restarts it on every path, including exceptions, a `false` return value and unhandled result strings. Use one helper that ends the operation (`finishWifiOperation()`).
   - Check the return values of `ConnectWifiNetwork`, `AddNetwork` and `UpdatePskAndSave`.
   - Connect the netKey dialog's `finished(int)` signal, so closing the window counts as cancel.
9. **W8: several trays**
   - Each tray remembers the SSID and network ID it is currently connecting or adding, and ignores result signals when it has no operation in progress. No signal signatures change.
   - `dataError` is connected once, in `main.cpp`, to one handler, so each error shows a single message box.
10. **M8 (optional, low priority):** recognise WPA3/SAE in `GetWifiNetworkSecurity` from the RSN AKM data in `IES`, if the daemon's `IES` string has it. If it doesn't, leave this as a known limitation.

**Test:**
- Connect to a saved network.
- Connect to a saved network that has a disabled duplicate.
- Wrong key → `TIMEOUT` → key dialog → correct key → connected.
- Add a new WPA2 network.
- Add a new open network.
- Click a network repeatedly while a connect is in progress.
- Network out of range.
- Close the key dialog with the window button.
- With wlan + re0 trays running, each error is shown once.

## Phase 5 — Event-driven updates and a worker-thread client (later, separate design)
1. **M1:**
   - A `QLocalServer` listens on `/var/tmp/nmdcli<pid><random>` (directly in `/var/tmp`, owned by the user, as nmdaemon requires).
   - Send `SUBSCRIBE` for WIFI (`DATA: {"INTERFACE NAME": ...}`) and SYSTEM/INTERFACE events.
   - On `WIFI_STA_ASSOC` / `WIFI_STA_DISASSOC` / `WIFI_SCAN_DONE` / `IF_INFO_CHANGED` / `IF_ADDR_ADDED` / `IF_ADDR_REMOVED`, refresh only the affected part (`WIFI_STATUS`, `WIFI_SCAN_RESULTS`, `IF_GET`).
   - Send `UNSUBSCRIBE` and remove the socket on exit.
   - The fast poll from phase 2.6 then becomes a slow fallback.
2. **C3 (long-term):** move all socket I/O into one worker `QThread` with a request queue, request IDs and result signals. Remove `AsynStep`'s nested `processEvents()` loops. This changes the client API, so wificonfig and ethernetconfig have to be adapted at the same time.

---

## Decisions (made 2026-12-05)
1. **`nmjsonconst.h` (M7): DONE.** The copy in `src/nmdaemon/` was updated by hand from nmdaemon's version, without the nlohmann-dependent `JSON_RESULT_*` constants and with `JSON_PARAM_DHCP` added.
2. **Polling frequency: NOT CHANGED for now**, to keep debugging simple. Phase 2.6 (the fast status poll) is dropped. The existing intervals stay: 60 s with the menu open, 180 s idle.
3. **`WPA_SELECT`: NOT USED.** `SELECT_NETWORK` disables every other network in wpa_supplicant, so automatic fallback is lost, and a later `WPA_SAVE` would make that permanent. A later nmdaemon change could make `WPA_CONNECT` report `AUTHENTICATION FAILED` / `NOT AVAILABLE` the way `WPA_SELECT` already does, which would turn `TIMEOUT` into a precise reason.
4. **Order:** phases 1 → 2 → 3 → 4, each one built and tested before the next. Phase 5 only after 1–4 are stable.

## Progress
- **Phase 1: DONE (2026-12-05).** C1b, C2, C4, C5 and C6 fixed; C3 partly (short-term guard). Tested with a fake nmdaemon and the real one, including `service nmdaemon restart`. See the **Status** lines in `PROBLEMS.md`.
- **Phase 2: DONE (2026-12-05).** S2, S5 (strength cap), S7, N1 and N2 fixed; S3 and S4 in the client layer; new `statusUpdated()` signal and `ScanWifi()`. Tested with a fake nmdaemon (all cases) and the real one (read-only).
  - **Changed vs. the plan:**
    - **N3 / nmdaemon D9:** after an active scan on an associated interface, wpa_supplicant often roams to another access point (unreliable scan results; no background scan on this hardware). The phase 2 commit removed all periodic active scans; that was replaced on 2026-12-06 by the scan policy below.
    - **W7 / M6 minimal part:** moved forward from phase 4. Monitoring is restarted on every connect-error path, because the status updates no longer restart the timer by themselves.
    - **X1 (wificonfig):** "Rescan" uses `ScanWifi()` and no longer adds a connection per click.
- **Scan policy (2026-12-06, after investigating N3; user chose options 1 + 2):**
  - **Periodic refresh:** active scan whenever the interface is up but not associated; while associated, at most every 10 minutes (`SetActiveScanInterval()`, 0 = never), cached results otherwise.
  - **Explicit actions** (`ScanWifi()`): tray "Scan Wifi" always scans; opening the tray menu scans if the last active scan is over 60 s old (deferred until the menu is shown); wificonfig "Rescan" always scans.
  - **Taken from phase 3:** `setActiveScanTimeout` (menu open) now calls `StartMonitoring(false)`, so it does one refresh instead of two.
  - Tested with a fake nmdaemon; see `PROBLEMS.md` N2.
- **Phase 3: DONE (2026-12-06).** S1, S4 (tray side), S5, S6, M2, M3, M4 and M5 fixed.
  - **Structure:** `programInit` builds only the menu skeleton. `UpdateStatus()` (→ `UpdateWifiStatus` / `UpdateWiredStatus` / `UpdateNetworkList`) is the only place that sets the icon, status entry, tooltip and network entries. It runs once at init and then on `statusUpdated()`.
  - **Menu open:** the menu appears at once; the refresh (plus an active scan if the last one is over 60 s old) runs right after and updates the open menu. This replaces the menu-open part of the scan-policy change above (no `StopMonitoring` / `StartMonitoring(false)` there any more).
  - **Tested:** offscreen build of the tray (`QT_QPA_PLATFORM=offscreen`) against a fake nmdaemon, covering connected, AP not in the scan, disconnected, disabled, network gone or re-sorted, and wired with the cable plugged/unplugged. Not yet tested on the real desktop.
  - **New findings:** M9 (no tray when started before nmdaemon) and M10 (hidden networks listed by BSSID), both open.
- **Phase 4: DONE (2026-12-06).** W1–W8, M6, M10, X1 (rest), the rest of S3, and the client part of N4 fixed. M8 is not fixable in the client (nmdaemon reports no AKM suites).
  - **Design change vs. the plan:** instead of connecting the result signals once (W2) and adding the interface name to them (W8), the tray now uses synchronous client calls that return the result. The signals stay for wificonfig.
    - `NMDaemonClient::ConnectWifiNetworkGetResult()`
    - `NMDaemonClient::AddNetworkGetId()`
    - `NMDaemonClient::GetWpaNetworkList()`
    - `NMDaemonCheckStatus::GetLastWifiNetworkSecurity()`

    This removes the whole class of signal-wiring problems (pile-up, wrong slot signature, cross-tray results) instead of patching each.
  - **Connect flow** (`NetworkTray.cpp`):
    - `slotConnect`: fresh configured-network list, then either connect by id, or add (OPEN without a key) and connect by the new id.
    - `connectToNetwork`: on `TIMEOUT` for a secured network, ask for the key once, `WPA_SETPSK` + `WPA_SAVE`, and retry.
    - `reportConnectResult`: a message for every failure.
    - `begin/endWifiOperation` with a scope guard: monitoring always restarts.
    - `connectInProgress`: one operation at a time; no scan, reset or menu-open refresh during it.
  - **Also:**
    - `dataError` is shown once (`main.cpp`).
    - Hidden and mesh/ad-hoc networks are left out of the menu.
    - Unknown strength is shown as `(?)` and sorted last.
    - wificonfig's "Cannot connect" message shows the network id and the reason.
  - **Tested:** offscreen tray against a fake nmdaemon. A helper answers the modal dialogs (types a key, or closes the dialog with the window button) and records message texts. 11 scenarios; see `PROBLEMS.md` W1. Not yet tested on the real desktop.
  - **Known limitation:** while `WPA_CONNECT` runs (up to about 60 s when the connection fails), the tray shows no "connecting…" state; it only stops reacting to further clicks.

## Housekeeping
- After each phase, mark the fixed IDs in `PROBLEMS.md`.
- Testing: `doas service nmdaemon restart` works from the user's account. The real nmdaemon socket is `/var/run/nmd.socket`.
- Back up every file before changing it (`<file>.claude-<timestamp>`).
- The user does the commits; no `git commit` / `git push` from Claude.

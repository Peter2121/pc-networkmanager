# NetworkTray / NMDaemonClient: known problems

Analysis date: 2026-12-03. Fixed so far: C1, C2, C4, C5, C6, S2, S7, N1, N2; partly C3, S3, S4, S5, W7; N3 worked around (see the **Status** line under each problem). The fix plan is in `FIX_PLAN.md`.

Symptoms reported:
- Scan and connect commands show errors.
- The status shown by NetworkTray is often wrong.
- The tray icon doesn't update correctly.

NetworkTray depends entirely on the shared client layer in `src/NMDaemonClient`, so most of the root causes are there.
Problems that belong to nmdaemon itself are listed in `/usr/home/peter/Programming/nmdaemon/PROBLEMS.md`.

Each problem has an ID (C = communication, S = status/icon, W = Wi-Fi connect, N = scan, M = miscellaneous) so it can be referred to in commits and discussions.

---

## C. Communication with nmdaemon (`src/NMDaemonClient`)

### C1. Message size mismatch: a request can be dropped and the client then hangs forever
- `nmdaemonclient.cpp:135` always writes the full 8192-byte `buf` (`write(buf, sizeof(buf))`).
- nmdaemon reads at most 8191 bytes per `read()` (`nmdaemon/src/nmdaemon.cpp:41`). One zero byte is left over in the socket after every request.
- If the next request arrives before nmdaemon reads that leftover byte, nmdaemon reads `"\0{...next request...}"`. `std::string(buf)` of that is empty, so the request is silently ignored.
- The client then blocks in `read_n()` (`nmdaemonclient.cpp:145`), which has no timeout. The lock is never released. Every later request waits 10 s and fails with "Cannot acquire write lock" (see the old log in `error-add-network.txt`).
- **Fix:** write only `strlen(json) + 1` bytes. This matches the existing check `len_sent < len+1`.
- **Status: FIXED** in commit `92bd1df` (2026-12-05). `AsyncSendRequest` writes only the request bytes (`write(buf, len)`, without the terminating zero). On the nmdaemon side, `sock_receiver()` now also accepts several JSON requests arriving in one `read()` (nmdaemon `PROBLEMS.md`, D1). Still not handled by nmdaemon: one request split across two `read()` calls ("Problem 2"). Client requests are small and sent with a single `write()`, so this doesn't occur in practice; requests of 8191 bytes or more are refused by the client (C1b, phase 1).

### C2. No read timeout, and no reconnection after an error
- `read_n()` can block forever (see C1).
- On a write or read error, `AsyncSendRequest` throws but leaves `isConnected == true`. After nmdaemon restarts, or after any I/O error, every later request fails until the tray is restarted.
- The constants `DEFAULT_READ_WAIT_TIME_MSEC`, `SCAN_READ_WAIT_TIME_MSEC` and `CONNECT_READ_WAIT_TIME_MSEC` (`nmdaemonclient.h`) exist but are never used.
- **Fix:**
  - Set a read timeout that depends on the command (scan and connect take longer).
  - On timeout or any I/O error, close the socket and set `isConnected = false`, so the next request reconnects.
  - Closing is required after a timeout: a late reply would otherwise be read as the reply to the next request.
- **Status: FIXED** (phase 1, 2026-12-05).
  - Read timeouts per command: 30 s by default and for scans, 90 s for `WPA_CONNECT` / `WPA_SELECT` / `WPA_REASSOC` and for `WPA_LIST` with `DETAILS`. Write timeout 5 s.
  - On a write error, read error, end of connection, timeout or partial reply, `ResetConnection()` closes the socket; the next request reconnects.
  - Tested against a fake nmdaemon (no reply → reset after 30 s, then reconnect; server closes → immediate reset, then reconnect) and against the real nmdaemon (`service nmdaemon restart` while requests were running: one failed request, the next one reconnected).

### C3. Requests run inside each other, and shared state is accessed from several threads
- `AsynStep::Run()` (`asynstep.hpp`) runs the request on an async++ pool thread. Meanwhile it keeps calling `QCoreApplication::processEvents()` on the main thread.
- During that time, the monitoring timer, the menu's `aboutToShow`, and user clicks all run and start new requests in the middle of the current one.
- `buf`, `lastJsonReceived`, `isConnected` and `nmdUnixSocket` are written from pool threads and read from the main thread without any synchronization.
- `AsyncSendRequest` also calls `processEvents()` from a pool thread (`nmdaemonclient.cpp:109`). That is not valid: it only processes that thread's events.
- **Fix (short term):**
  - Use only the value each request returns (see C4).
  - Add a guard so that `UpdateStatus()` doesn't start while a refresh is already running; skip it or mark it pending.
  - Ignore tray actions while a connect operation is in progress.
- **Fix (long term):** move all socket I/O to one worker `QThread` with a request queue and result signals. Remove the nested event loops.
- **Status: PARTLY FIXED** (phase 1, 2026-12-05).
  - `NMDaemonCheckStatus::UpdateStatus()` no longer runs inside itself: a call made during a refresh sets a pending flag and runs once afterwards. Tested: two extra calls during a slow refresh were merged into one follow-up run.
  - `AsyncSendRequest` no longer calls `processEvents()` and no longer writes `lastJsonReceived`.
  - `isConnected` is atomic, and connect/disconnect/reset are serialized by a mutex.
  - Still open: the nested event loops themselves, and ignoring tray actions while a connect is running (phase 4, W7); the long-term worker thread (phase 5).

### C4. `UpdateStatusWifi` reads the shared `lastJsonReceived` instead of the request's own reply
- `nmdaemoncheckstatus.cpp:97, 122, 134`. `IsDhcp4Enabled` (`nmdaemonclient.cpp:858`) and `GetRouteDefault4` (`:1087, :1102`) do the same.
- Because of C3, `lastJsonReceived` may hold the reply to a different request, so wrong data ends up in the status.
- **Fix:** use the returned `ret_object` everywhere.
- **Status: FIXED** (phase 1, 2026-12-05). All six places use the request's own reply.

### C5. Racy lock acquisition
- `nmdaemonclient.cpp:97-101` checks `if (writeSocket.available() > 0)` and then calls a separate, blocking `acquire()`. Two threads can both pass the check.
- The release at `:162` (`if (available() == 0) release()`) is also a check followed by an action.
- **Fix:** use `writeSocket.tryAcquire(1, timeout)` and release unconditionally exactly once per successful acquire (RAII guard).
- **Status: FIXED** (phase 1, 2026-12-05).
  - `tryAcquire(1, LOCK_WAIT_MSEC)` (100 s, longer than the longest read timeout), with a `QSemaphoreReleaser`. The lock is released exactly once on every path, exceptions included.
  - The stray release in `slotDataReceived` (old, unused read path) is removed.
  - The connection is opened only while holding the lock.
  - Requests of 8191 bytes or more are refused instead of being cut off (C1b).

### C6. Inconsistent argument order for `dataError(QString, QString)`
- Emitted as `dataError(source, message)` (`nmdaemonclient.cpp:308, 338, 495, 541, 673, 920, 1068`).
- Emitted as `dataError(message, source)` in `slotCheckDataResult` (`:822`, dead code path).
- `NetworkTray::slotShowError(QString message, QString source)` (`NetworkTray.cpp:580`) receives them swapped. The box title shows the message and the body shows the source.
- **Fix:** use one order everywhere: `(source, message)`, as `ethernetconfig::slotShowError` already expects.
- **Status: FIXED** (phase 1, 2026-12-05). `slotCheckDataResult` emits `(source, message)`, and `NetworkTray::slotShowError` takes `(source, message)`.

---

## S. Wrong status and tray icon

### S1. The throttle in `NetworkTray::UpdateStatus` throws away the Wi-Fi update
- `NetworkTray.cpp:449` ignores calls that come less than `UPDATE_MSEC/2` (2.5 s) after the previous update.
- `NMDaemonCheckStatus::UpdateStatus()` emits `ifStatusUpdated` first. It emits `wifiNetStatusUpdated` only after the scan, often less than 2.5 s later, so that update is ignored.
- The tray therefore shows Wi-Fi data from the previous cycle. With the 180 s idle interval, that is up to 3–6 minutes out of date.
- `wifiIfListUpdated` and `wifiIfStatusUpdated` are connected (`:261, :264`) but never emitted.
- **Fix:** remove the throttle. Emit one `statusUpdated()` signal at the end of `NMDaemonCheckStatus::UpdateStatus()` and connect the tray only to that.

### S2. Saved status is wiped before each request
- `lastIfStatus = QJsonArray()` (`nmdaemoncheckstatus.cpp:61`)
- `lastJailStatus = QJsonArray()` (`:388`)
- `lastWifiNetStatus.clear()` (`:110`)
- `lastWifiIfStatus.clear()` (`:127`)
- During the request (see C3), or after it fails, readers see empty data:
  - the wired icon flips to disconnected
  - the network list in the menu empties
  - the signal strength becomes 0
- **Fix:** build the new data in local variables and replace the saved copy only when the request succeeds.
- **Status: FIXED** (phase 2, 2026-12-05). `UpdateStatusInterfaces`, `UpdateStatusJails` and `UpdateStatusWifi` assign the saved status only after a successful request. In `UpdateStatusWifi`, an interface whose request fails keeps its previous entry.

### S3. No scan when the interface is up but not associated
- nmdaemon reports `STATUS = NO_CARRIER` for a wlan that is UP but not associated (`nmdaemon/src/tool.cpp:1058`).
- `UpdateStatusWifi` skips `WIFI_SCAN` in that case (`nmdaemoncheckstatus.cpp:113-117`).
- `NetworkTray::programInit` skips `UpdateWpaNetworkList` in that case (`NetworkTray.cpp:154-167`).
- Result: when disconnected, there is no list of networks to connect to. `WPAConfiguredNetworks` stays null, so `slotConnect` silently returns (`:304`).
- **Fix:** decide from the `UP` flag (the interface is enabled), not from the media status. This also covers the requirement "stop scanning after the wifi interface is disabled, and don't start while it is disabled" (`if_disable_problems.txt`).
- **Status: PARTLY FIXED** (phase 2, 2026-12-05).
  - New `NMDaemonCheckStatus::isUp()`. `UpdateStatusWifi` and `ScanWifi` skip a disabled interface, and its network list is dropped. An enabled but unassociated interface gets its list (tested with the fake nmdaemon).
  - Still open: `NetworkTray::programInit` still skips `UpdateWpaNetworkList` when `NO_CARRIER` (phase 4, W5).

### S4. Every refresh is done twice
- The pattern `StopMonitoring(); UpdateStatus(); StartMonitoring();` is used in:
  - `scanWifi` (`:640`)
  - `setActiveScanTimeout` (`:652`, runs on every menu open)
  - `slotWifiConnectSuccess` (`:382`)
  - `resetWpaSupplicant` (`:634`)
  - `checkIfStatus` (`:604`)
- `StartMonitoring()` itself calls `UpdateStatus()` (`nmdaemoncheckstatus.cpp:39`). That means two full refreshes, each with an active `WIFI_SCAN`, which block in nested event loops while the menu opens.
- `UpdateStatusInterfaces`, `UpdateStatusWifi` and `UpdateStatusJails` call `timerMonitoring->start()` unconditionally. This restarts the timer even after `StopMonitoring()`, so the `isMonitoring` flag no longer matches the timer state.
- **Fix:**
  - Use `StartMonitoring(bool refreshNow = false)`.
  - `Update*()` functions must not touch the timer.
  - `StopMonitoring`/`StartMonitoring` are then only needed around long user operations, if at all.
- **Status: PARTLY FIXED** (phase 2, 2026-12-05).
  - Client layer:
    - The `Update*()` functions no longer touch the timer (tested: it stays stopped after `StopMonitoring()`).
    - `StartMonitoring(bool refresh_now = true)` added.
    - `StartMonitoring` now starts the timer even when nmdaemon isn't reachable yet. Before, a tray started before nmdaemon never refreshed.
  - Still open: NetworkTray still uses the Stop/Update/Start pattern (phase 3).
  - Side effect: wificonfig and ethernetconfig never call `StartMonitoring`, but their timers used to be started by the `Update*()` functions, so they refreshed in the background every 60 s. In ethernetconfig, that ran `slotFinishLoad` and reset the dialog fields. This no longer happens.

### S5. Icons
- `loadIcons()` loads the Wi-Fi icons from the resource file, then replaces them with `QIcon::fromTheme("nm-signal-*")` (`NetworkTray.cpp:708-712`). If the current icon theme lacks those names, the icon is null and the tray shows nothing.
  - **Fix:** use `QIcon::fromTheme(name, fallbackFromQrc)`.
- `getWifiIcon()` returns the same `IconWifiDisconnect` (`nm-signal-00`) for "weak signal (<25%)" and for "disconnected" (`:585-597`, `:483`).
  - **Fix:** add a separate no-connection icon (`nm-no-connection`, which is already in `pics/`).
- `GetLastIfWifiNetwork` returns power 0 when connected but the BSSID is not in the last scan. The tray then shows the disconnected icon while connected.
  - **Fix:** keep the last known power, or show a generic "connected" icon.
- Power is computed as `(|noise| - |signal|) * 4` without any cap, so values above 100% are shown (`nmdaemoncheckstatus.cpp:180, 212, 244`).
  - **Fix:** limit the value to 0..100.
  - **Status: FIXED** (phase 2, 2026-12-05). One helper, `GetSignalPercent()`, limits the value to 0..100; real scans had given up to 252%. The other icon items are phase 3.
  - Also fixed in passing: `GetLastNetsWifiDetails` never reset `Security`, so a network without CAPS/IES inherited the security type of the previous network in the list.
- The wired tray's `StatusAction` always uses `IconWiredConnect` (`NetworkTray.cpp:252`).
- No tooltip is set on the tray icon.
  - **Fix:** show the interface, SSID, signal and IP address in the tooltip.

### S6. Menu entries are matched by the first word of their text
- `NetworkTray.cpp:502` and `:535` use `action->text().split(" ").at(0)` as the SSID.
  - SSIDs that contain spaces are never found. They are added in the first loop and removed again in the second, so they never appear in the menu.
- Several access points with the same SSID (2.4 GHz and 5 GHz, mesh networks) give duplicate entries. The single menu entry then flickers between their values.
- Removed entries are never deleted (`:553-554`), so memory leaks.
- **Fix:**
  - Match on `action->data().toString()`; the SSID is already stored there.
  - Merge entries by SSID and keep the strongest signal.
  - Call `deleteLater()` on removed entries.
- Confirmed with the real nmdaemon (2026-12-05): `ppp-rrr` and `fbx-VRWO6LSP4DT4NLB63FBVOKBUVFS` each appear twice in one scan, with different strengths.

### S7. An empty BSSID from `WIFI_STATUS` makes a connected interface look disconnected
- Found while testing phase 1 with the real nmdaemon (2026-12-05). In 1 of 4 full refreshes, `WIFI_STATUS` returned `{"BSSID":"","SSID":"ppp-rrr"}`. At the same time, `ifconfig wlan0` and `wpa_cli status` showed wlan0 connected to `ppp-rrr` (bssid `3a:07:16:e6:87:54`, `wpa_state=COMPLETED`), and `IF_LIST` reported `STATUS: ASSOCIATED`.
- It was not reproduced by sending `WIFI_STATUS` alone, nor by sending it 0.4 s, 2 s or 5 s after an active `WIFI_SCAN`. The kernel reports no BSSID (`IEEE80211_IOC_BSSID` returns zeros) whenever the interface is temporarily out of its connected state, for example during a background scan by wpa_supplicant or the driver.
- `GetLastIfWifiNetwork()` (`nmdaemoncheckstatus.cpp:165-167`) skips an interface whose BSSID is empty, so it returns "not connected". The tray then shows disconnected and the "no connection" icon until the next refresh, 1–3 minutes later.
- **Fix (client, phase 2):** treat the interface as connected when `WIFI_STATUS` has a non-empty SSID and `IF_LIST` reports `ASSOCIATED`, even if the BSSID is empty. Take the signal strength from the strongest scan entry with the same SSID when the BSSID is missing or not in the scan.
- **Possible nmdaemon follow-up:** `WIFI_STATUS` could fall back to wpa_supplicant's `STATUS` (`bssid=`) when the kernel returns a zero BSSID.
- **Root cause found (phase 2):** the empty BSSID / empty status came from the client's own periodic `WIFI_SCAN`, which takes the interface out of its connected state (N3, nmdaemon D9).
- **Status: FIXED** (phase 2, 2026-12-05).
  - `GetLastIfWifiNetwork` counts an empty BSSID as connected when the SSID is set and `IF_LIST` says `ASSOCIATED`. The strength then comes from the strongest scan entry with that SSID.
  - With N3 fixed, 4 of 4 refreshes against the real nmdaemon gave the correct status.

---

## W. Wi-Fi connect

### W1. A successful connect reported as `ERROR` is treated as an authentication failure
- nmdaemon can return `RESULT: ERROR` while the connection actually worked, for example `{"DATA":{... "ssid":"moto-peter","wpa_state":"COMPLETED"},"RESULT":"ERROR"}` in `error-connect-network.txt`. See nmdaemon `PROBLEMS.md` D3 and D4.
- `CheckConnectSuccess` (`nmdaemonclient.cpp:343-362`) passes on only the `RESULT` string.
- `slotWifiConnectError` (`NetworkTray.cpp:349`) treats `"ERROR"` like `AUTHENTICATION FAILED` and opens the key dialog.
- **Fix:** if `RESULT != SUCCESS`, `DATA.wpa_state == "COMPLETED"` and `DATA.ssid` equals the requested SSID, treat it as success. Otherwise pass `DATA.wpa_state` on, so the tray can decide what to do.

### W2. Signal connections pile up on every attempt
- `connectWifiNetwork` connects `successWifiConnect` and `errorWifiConnect` on every call (`NetworkTray.cpp:336-337`). `slotAddNetworkAndConnect` does the same with `successWifiNetAdd` and `errorWifiNetAdd` (`:412-413`).
- Only `successWifiConnect` is ever disconnected (`:381`). After N attempts, the error slot runs N times: N key dialogs, N connect calls.
- **Fix:** connect once in `programInit` (or use `Qt::UniqueConnection`).

### W3. The retry counter is never increased
- `numWifiConnectRetries` is checked (`:296, :328, :333`) but never incremented.
- `DRIVER REQUEST FAILED` causes an endless retry every 3 s (`:372-376`). The guard in `slotConnect` never has any effect.

### W4. The "NOT FOUND" path connects to a slot signature that doesn't exist
- `NetworkTray.cpp:367` uses `SLOT(slotAddNetworkAndConnect(QString,QString,bool,QString))`, but the slot is declared with 3 arguments (`NetworkTray.h:58`).
- The string-based connection fails at runtime, so saving the key in that dialog does nothing.
- **Fix:** use function-pointer `connect()` everywhere (the slot may take fewer arguments than the signal).

### W5. A newly added network is connected by SSID instead of its network ID; duplicate networks build up
- `slotWifiConnectNetwork(QString ssid, int netid)` ignores `netid` and connects by SSID (`:421-424`).
- nmdaemon looks up the SSID by substring and may pick an older, disabled duplicate (nmdaemon `PROBLEMS.md` D4).
- `WPAConfiguredNetworks` is loaded only once in `programInit` and never refreshed after `AddNetwork` or a PSK update. Clicking the same network again therefore adds another duplicate.
- **Fix:**
  - Connect with `ConnectWifiNetwork(IfName, netid)`.
  - Refresh `WPAConfiguredNetworks` after every add, remove or PSK change.
  - Check for an existing network before adding.

### W6. Open networks can't be added from the tray
- Every unconfigured network opens the key dialog. `slotAddNetworkAndConnect` refuses an empty key (`:407`).
- **Fix:** work out the security type from the scan data (`GetWifiNetworkSecurity`). For `OPEN`, add the network directly without the dialog.

### W7. Monitoring isn't restarted when the connect request itself fails
- The return value of `nmdStatus->ConnectWifiNetwork()` (`:338`) is ignored.
- On an exception path (lock timeout, I/O error), neither `successWifiConnect` nor `errorWifiConnect` is emitted, so `StartMonitoring()` is never called.
- Result strings other than the 4 handled ones (for example `BUSY`, or an empty string) also never restart monitoring.
- **Status: PARTLY FIXED** (phase 2, 2026-12-05). This was needed because the status updates no longer restart the timer by themselves (S4).
  - `connectWifiNetwork` restarts monitoring when `ConnectWifiNetwork()` returns false.
  - `slotWifiConnectError` restarts it for every unhandled result (including nmdaemon's new `TIMEOUT` and `NETID MISMATCH`), and after each key dialog closes (M6, minimal part).
  - Proper result handling stays in phase 4.

### W8. Several tray instances share one `NMDaemonCheckStatus`
- `main.cpp:95-100` creates one tray per interface, all on the same client object.
- `successWifiConnect`, `errorWifiConnect`, `successWifiNetAdd` and `errorWifiNetAdd` don't carry the interface name, so one tray can react to another tray's result.
- Every tray connects `dataError` to its own `slotShowError`, so each error box is shown once per tray.
- **Fix:** add the interface name to these signals, and show errors from only one place.

---

## N. Scan

### N1. A failed scan empties the network list
- If `WIFI_SCAN` fails, the interface is left out of `lastWifiNetStatus` (`nmdaemoncheckstatus.cpp:119-121`, made worse by S2). The menu loses all networks.
- **Fix:** keep the previous results, and fall back to `WIFI_SCAN_RESULTS`.
- **Status: FIXED** (phase 2, 2026-12-05). If an active scan fails, `WIFI_SCAN_RESULTS` is tried. If that fails too, or the periodic `WIFI_SCAN_RESULTS` fails, the previous list of that interface is kept (tested with the fake nmdaemon).

### N2. Periodic active scans on an interface that is in use
- Every refresh runs an active `WIFI_SCAN` (see also S4). This takes several seconds, and some drivers briefly lose the connection during an active scan. nmdaemon's scan handling also has problems of its own (nmdaemon `PROBLEMS.md` D2).
- **Fix:** use `WIFI_SCAN_RESULTS` (cached; wpa_supplicant scans by itself) for periodic refreshes, and `WIFI_SCAN` only for the "Scan Wifi" menu action.
- **Status: FIXED** (phase 2, 2026-12-05).
  - Periodic refreshes send only `WIFI_SCAN_RESULTS`.
  - New `ScanWifi(ifname)` does an explicit active scan; wificonfig's "Rescan" uses it, and NetworkTray's "Scan Wifi" will in phase 3.
  - Trade-off: wpa_supplicant runs no background scan here (`-bgscan`) and the kernel expires cache entries (`scanvalid 60`), so while connected the list can be incomplete. While disconnected, wpa_supplicant scans by itself and the cache is fresh.

### N3. An active `WIFI_SCAN` disconnects the associated interface
- Found on 2026-12-05 with the real nmdaemon. wlan0 was stable for 60 s with no scans. One `WIFI_SCAN` put it into `no carrier` / `wpa_state=SCANNING`, then it re-associated to another access point of the same network (`3a:07:16:e6:87:54` → `3a:07:16:35:3c:f0`). `WIFI_STATUS` right after the scan was empty.
- The old periodic refresh did this every 60–180 s. That explains the bouncing status (S7), the BSSID changing between refreshes, and possibly short real connectivity drops.
- Cause: nmdaemon starts a foreground scan (nmdaemon `PROBLEMS.md` D9).
- **Status: WORKED AROUND** in the client (phase 2): no active scans in the periodic refresh (N2). The explicit "Scan Wifi" / "Rescan" still briefly reconnects until D9 is fixed in nmdaemon. With the workaround, wlan0 stayed associated through 4 refreshes.

---

## M. Miscellaneous

- **M1.** Polling every 60 s (menu open) or 180 s (idle) is too slow for showing status.
  - nmdaemon supports `SUBSCRIBE` events: WIFI `WIFI_STA_ASSOC`, `WIFI_STA_DISASSOC`, `WIFI_SCAN_DONE`; SYSTEM/INTERFACE `IF_INFO_CHANGED`, `IF_ADDR_ADDED`.
  - Use these for event-driven updates, and keep only a slow fallback poll. The client listening socket must be directly in `/tmp` or `/var/tmp` and must not be owned by root (`doc/commands.md`, "Subscriptions").
- **M2.** `main.cpp:39`: `sleep(2)` after `StartMonitoring()` is useless, because `StartMonitoring()` already runs `UpdateStatus()` synchronously.
  - A wlan interface whose `STATUS` is missing (`UNKNOWN`) at startup gets no tray at all (`main.cpp:48`).
- **M3.** `NetworkTray` constructor (`NetworkTray.cpp:50`): `dialogEthernetConfig = std::make_unique<ethernetconfig>()` is never used. It creates an extra `NMDaemonCheckStatus` per tray.
- **M4.** `slotQuit()` calls `exit(0)` (`:716`), which skips destructors. Use `qApp->quit()`.
- **M5.** `checkIfStatus()` (`:599`) calls `UpdateStatusJails`, `UpdateStatusInterfaces` and `UpdateStatusWifi`, then `StartMonitoring()`, which repeats the full refresh (S4).
- **M6.** The netKey dialog: closing the window (instead of pressing Cancel) doesn't emit `cancel()`, so `SlotStartMonitoring` isn't called. This is partly hidden by S4, because the timer is restarted anyway.
- **M7.** `nmjsonconst.h` in `src/nmdaemon/` is an old copy of nmdaemon's version. It lacks `JSON_DATA_ERR_NO_DATA`, `JSON_PARAM_REQUEST`, `JSON_PARAM_SOCKET`, `JSON_PARAM_EVENT` and others, which are needed for M1 and for the `*_ASYNC` commands.
- **M8.** WPA3 (SAE) networks are reported as `WPA2-PSK` by `GetWifiNetworkSecurity` (it only checks for `RSN`), so adding them may fail authentication.

---

## Proposed order of fixes

1. **Communication layer:** C1, C2, C3 (short-term guard), C4, C5, C6, S2.
2. **Status and icons:** S1, S3, S4, S5, S6.
3. **Connect and scan:** W1–W8, N1, N2.
4. **Event-driven updates and a worker-thread client:** M1, C3 (long-term).

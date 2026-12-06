# NetworkTray / NMDaemonClient: known problems

Analysis date: 2026-12-03. Fixed so far: C1, C2, C4, C5, C6, S1–S7, N1, N2, W1–W8, M2–M7, M10; partly C3; N3 mitigated; N4 client side fixed (main causes in nmdaemon D10–D12); open: M1, M9; M8 needs nmdaemon (see the **Status** line under each problem). The fix plan is in `FIX_PLAN.md`.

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
- **Status: FIXED** (phase 3, 2026-12-06). The throttle is gone. The tray is connected only to `statusUpdated()`, which comes after every complete refresh and after `ScanWifi()`. The connections to the never-emitted signals are removed.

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
- **Status: FIXED** (rest in phase 4, 2026-12-06): `programInit` no longer loads the configured networks. `slotConnect` reads them fresh on every click, whatever the media state (W5).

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
- **Status: FIXED** (phase 3, 2026-12-06). NetworkTray:
  - `scanWifi` → `ScanWifi()`.
  - Menu open: no Stop/Start any more; the refresh (and a scan if due) runs after the menu is shown, and the open menu is updated through `statusUpdated()`.
  - `slotWifiConnectSuccess` → `StartMonitoring(false)`.
  - `checkIfStatus` → a single `UpdateStatus()` (M5).
  - `resetWpaSupplicant` keeps Stop/Reset/Start, which is one refresh.
  - `StopMonitoring` remains only around connect operations (phase 4).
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
  - Fixed in phase 2 (2026-12-05): one helper, `GetSignalPercent()`, limits the value to 0..100; real scans had given up to 252%.
  - Also fixed in passing: `GetLastNetsWifiDetails` never reset `Security`, so a network without CAPS/IES inherited the security type of the previous network in the list.
- The wired tray's `StatusAction` always uses `IconWiredConnect` (`NetworkTray.cpp:252`).
- No tooltip is set on the tray icon.
  - **Fix:** show the interface, SSID, signal and IP address in the tooltip.
- **Status: FIXED** (signal cap in phase 2; the rest in phase 3, 2026-12-06).
  - The Wi-Fi icons use `QIcon::fromTheme(name, <own icon from the resources>)`.
  - New `IconWifiNoConnection` (`nm-no-connection`, 24 and 256 px added to `pics.qrc`) for "disconnected" and "disabled". `IconWifiDisconnect` is renamed `IconWifiConnect00`, since it means a very weak signal.
  - Connected with unknown strength: the last known strength of the same network is kept; with none known, the 50 % icon.
  - Wired: the status entry's icon and text follow the state (connected / disconnected / disabled). "Connected" now also requires media status not `NO_CARRIER`, so an unplugged cable shows as disconnected; `RUNNING` stays set without a cable.
  - Tooltip: interface, SSID and strength (or state), and the primary IPv4 address.
  - Tested with an offscreen build of the tray against a fake nmdaemon: no icon is null without a theme, and each state shows the expected icon, text and tooltip.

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
- **Status: FIXED** (phase 3, 2026-12-06). New `NetworkTray::UpdateNetworkList()`, used for the initial menu too:
  - Entries are identified by `data()` (the SSID).
  - One entry per SSID, keeping the strongest signal, sorted by signal then name. The connected network is left out.
  - Entries of vanished networks are removed and `deleteLater()`'d.
  - The menu is re-ordered only when the order changed (it may be open).
  - Tested offscreen: an SSID with spaces is shown, duplicates are merged, the list re-sorts, and a removed entry is deleted.

### S7. An empty BSSID from `WIFI_STATUS` makes a connected interface look disconnected
- Found while testing phase 1 with the real nmdaemon (2026-12-05). In 1 of 4 full refreshes, `WIFI_STATUS` returned `{"BSSID":"","SSID":"ppp-rrr"}`. At the same time, `ifconfig wlan0` and `wpa_cli status` showed wlan0 connected to `ppp-rrr` (bssid `3a:07:16:e6:87:54`, `wpa_state=COMPLETED`), and `IF_LIST` reported `STATUS: ASSOCIATED`.
- It was not reproduced by sending `WIFI_STATUS` alone, nor by sending it 0.4 s, 2 s or 5 s after an active `WIFI_SCAN`. The kernel reports no BSSID (`IEEE80211_IOC_BSSID` returns zeros) while the station is not associated, which includes the short (re)association during a roam.
- `GetLastIfWifiNetwork()` (`nmdaemoncheckstatus.cpp:165-167`) skips an interface whose BSSID is empty, so it returns "not connected". The tray then shows disconnected and the "no connection" icon until the next refresh, 1–3 minutes later.
- **Fix (client, phase 2):** treat the interface as connected when `WIFI_STATUS` has a non-empty SSID and `IF_LIST` reports `ASSOCIATED`, even if the BSSID is empty. Take the signal strength from the strongest scan entry with the same SSID when the BSSID is missing or not in the scan.
- **Possible nmdaemon follow-up:** `WIFI_STATUS` could fall back to wpa_supplicant's `STATUS` (`bssid=`) when the kernel returns a zero BSSID.
- **Root cause found (phase 2, corrected 2026-12-06):** the empty BSSID / empty status came from roams that wpa_supplicant started after the client's own periodic `WIFI_SCAN` (N3, nmdaemon D9).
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
- **Update 2026-12-06:** nmdaemon now returns `TIMEOUT` / `NETID MISMATCH` with `DATA` (D4c). In a real failed attempt (N4), the client only logged `NETID MISMATCH` and the user saw nothing. The phase 4 fix must also tell the user which network wlan0 ended up on (`DATA.ssid`).
- **Status: FIXED** (phase 4, 2026-12-06).
  - **Client:** new `NMDaemonClient::ConnectWifiNetworkGetResult(ifname, ssid, netid, &data)`, synchronous. It returns `SUCCESS` or the reason (nmdaemon's `RESULT`, or `TRANSPORT ERROR` when nmdaemon couldn't be asked), and passes `DATA` back. `NETID MISMATCH` whose `DATA.ssid` is the requested SSID (a duplicate entry) counts as success. The request is built as JSON (an SSID with quotes used to break it).
  - **Tray:**
    - `TIMEOUT` / `AUTHENTICATION FAILED` on a secured network: the key dialog once ("Could not connect - enter the key for X again"), then `WPA_SETPSK` + `WPA_SAVE` and one more connect.
    - Plain `ERROR`: a message, no key dialog.
    - `NETID MISMATCH`: "Could not connect to X. wlan0 is connected to Y instead."
    - `NOT AVAILABLE` and transport errors: their own messages.
  - **Compatibility:** the old `ConnectWifiNetwork()` overloads still exist (wificonfig) and still emit `successWifiConnect` / `errorWifiConnect`, now synchronously. `dataError` comes only on transport errors; every failed connect used to produce an extra error box.
  - **Tested:** offscreen tray against a fake nmdaemon, 11 scenarios (all results above, key dialog saved or closed, open and secured new networks, a second click during a connect).

### W2. Signal connections pile up on every attempt
- `connectWifiNetwork` connects `successWifiConnect` and `errorWifiConnect` on every call (`NetworkTray.cpp:336-337`). `slotAddNetworkAndConnect` does the same with `successWifiNetAdd` and `errorWifiNetAdd` (`:412-413`).
- Only `successWifiConnect` is ever disconnected (`:381`). After N attempts, the error slot runs N times: N key dialogs, N connect calls.
- **Fix:** connect once in `programInit` (or use `Qt::UniqueConnection`).
- **Status: FIXED** (phase 4, 2026-12-06). The tray no longer uses these shared signals: the connect, add and key steps call synchronous client functions (`ConnectWifiNetworkGetResult`, `AddNetworkGetId`, `UpdatePskAndSave`) and get the result directly. The key dialog is a local object per question with one function-pointer connection.

### W3. The retry counter is never increased
- `numWifiConnectRetries` is checked (`:296, :328, :333`) but never incremented.
- `DRIVER REQUEST FAILED` causes an endless retry every 3 s (`:372-376`). The guard in `slotConnect` never has any effect.
- **Status: FIXED** (phase 4, 2026-12-06).
  - The retry counter and the `DRIVER REQUEST FAILED` retry timer are removed (`WPA_CONNECT` never returns that result; only `WPA_SELECT` does).
  - A `connectInProgress` flag allows one connect operation at a time; a click during a connect is ignored (tested).
  - "Scan Wifi", "Reset Status" and the menu-open refresh/scan do nothing during a connect.

### W4. The "NOT FOUND" path connects to a slot signature that doesn't exist
- `NetworkTray.cpp:367` uses `SLOT(slotAddNetworkAndConnect(QString,QString,bool,QString))`, but the slot is declared with 3 arguments (`NetworkTray.h:58`).
- The string-based connection fails at runtime, so saving the key in that dialog does nothing.
- **Fix:** use function-pointer `connect()` everywhere (the slot may take fewer arguments than the signal).
- **Status: FIXED** (phase 4, 2026-12-06). The string-based connects and the slots involved are removed; the only remaining dialog connection (`netKey::saved`) uses a function pointer.

### W5. A newly added network is connected by SSID instead of its network ID; duplicate networks build up
- `slotWifiConnectNetwork(QString ssid, int netid)` ignores `netid` and connects by SSID (`:421-424`).
- nmdaemon looks up the SSID by substring and may pick an older, disabled duplicate (nmdaemon `PROBLEMS.md` D4).
- `WPAConfiguredNetworks` is loaded only once in `programInit` and never refreshed after `AddNetwork` or a PSK update. Clicking the same network again therefore adds another duplicate.
- **Fix:**
  - Connect with `ConnectWifiNetwork(IfName, netid)`.
  - Refresh `WPAConfiguredNetworks` after every add, remove or PSK change.
  - Check for an existing network before adding.
- **Status: FIXED** (phase 4, 2026-12-06).
  - No cached list any more: `slotConnect` reads the configured networks with the new `NMDaemonClient::GetWpaNetworkList()` on every click, so a network added earlier is found and not added again. With duplicates, an enabled entry is preferred.
  - New networks are added with the new `AddNetworkGetId()` (WPA_ADD + WPA_SAVE, returns the id) and then connected by that id.

### W6. Open networks can't be added from the tray
- Every unconfigured network opens the key dialog. `slotAddNetworkAndConnect` refuses an empty key (`:407`).
- **Fix:** work out the security type from the scan data (`GetWifiNetworkSecurity`). For `OPEN`, add the network directly without the dialog.
- **Status: FIXED** (phase 4, 2026-12-06).
  - New `NMDaemonCheckStatus::GetLastWifiNetworkSecurity()` reads the security type from the last scan, without the "> 5 %" filter of `GetLastNetsWifiDetails`, so RSSI-0 entries work too.
  - `OPEN` networks are added with `PROFILE: OPEN` and no dialog. Others ask for the key and pass the detected profile; with an unknown type, nmdaemon detects it.
  - The key dialog no longer offers hex keys, which nmdaemon doesn't support.

### W7. Monitoring isn't restarted when the connect request itself fails
- The return value of `nmdStatus->ConnectWifiNetwork()` (`:338`) is ignored.
- On an exception path (lock timeout, I/O error), neither `successWifiConnect` nor `errorWifiConnect` is emitted, so `StartMonitoring()` is never called.
- Result strings other than the 4 handled ones (for example `BUSY`, or an empty string) also never restart monitoring.
- **Status: PARTLY FIXED** (phase 2, 2026-12-05). This was needed because the status updates no longer restart the timer by themselves (S4).
  - `connectWifiNetwork` restarts monitoring when `ConnectWifiNetwork()` returns false.
  - `slotWifiConnectError` restarts it for every unhandled result (including nmdaemon's new `TIMEOUT` and `NETID MISMATCH`), and after each key dialog closes (M6, minimal part).
  - Proper result handling stays in phase 4.
- **Status: FIXED** (phase 4, 2026-12-06). Every connect operation runs between `beginWifiOperation()` (stop monitoring) and `endWifiOperation()` (start monitoring with a refresh). The end is guaranteed by a scope guard on every exit path: cancel, failures, early returns. The return values of `ConnectWifiNetworkGetResult`, `AddNetworkGetId` and `UpdatePskAndSave` are all checked. Tested: monitoring runs again after each of the 11 scenarios.

### W8. Several tray instances share one `NMDaemonCheckStatus`
- `main.cpp:95-100` creates one tray per interface, all on the same client object.
- `successWifiConnect`, `errorWifiConnect`, `successWifiNetAdd` and `errorWifiNetAdd` don't carry the interface name, so one tray can react to another tray's result.
- Every tray connects `dataError` to its own `slotShowError`, so each error box is shown once per tray.
- **Fix:** add the interface name to these signals, and show errors from only one place.
- **Status: FIXED** (phase 4, 2026-12-06). The tray no longer listens to the result signals (W2), so another tray's results can't reach it. `dataError` is connected once in `main.cpp`, so each error box appears once.

---

## N. Scan

### N1. A failed scan empties the network list
- If `WIFI_SCAN` fails, the interface is left out of `lastWifiNetStatus` (`nmdaemoncheckstatus.cpp:119-121`, made worse by S2). The menu loses all networks.
- **Fix:** keep the previous results, and fall back to `WIFI_SCAN_RESULTS`.
- **Status: FIXED** (phase 2, 2026-12-05). If an active scan fails, `WIFI_SCAN_RESULTS` is tried. If that fails too, or the periodic `WIFI_SCAN_RESULTS` fails, the previous list of that interface is kept (tested with the fake nmdaemon).

### N2. Periodic active scans on an interface that is in use
- Every refresh runs an active `WIFI_SCAN` (see also S4). This takes several seconds, and some drivers briefly lose the connection during an active scan. nmdaemon's scan handling also has problems of its own (nmdaemon `PROBLEMS.md` D2).
- **Fix:** use `WIFI_SCAN_RESULTS` (cached; wpa_supplicant scans by itself) for periodic refreshes, and `WIFI_SCAN` only for the "Scan Wifi" menu action.
- **Status: FIXED** (phase 2 on 2026-12-05; scan policy revised on 2026-12-06 after the N3 investigation).
  - **Periodic refresh:**
    - Interface up but not associated: active scan (`WIFI_SCAN`) on every refresh. Nothing can roam away then, and this is when the list is needed.
    - Associated: active scan at most every 10 minutes (`NMDaemonCheckStatus::SetActiveScanInterval()`, default `ACTIVE_SCAN_INTERVAL_DEFAULT_MSEC` = 600000, 0 = never), cached results (`WIFI_SCAN_RESULTS`) otherwise.
    - The first refresh after start counts as "due", so it scans once.
  - **Explicit user actions** use `ScanWifi(ifname, max_age_msec)`:
    - "Scan Wifi" in the tray menu always scans.
    - Opening the tray menu scans only if the last active scan is over 60 s old (`MENU_SCAN_MAX_AGE_MSEC`). The scan runs after the menu is shown, and the list updates when it finishes.
    - wificonfig "Rescan" always scans.
  - A `ScanWifi()` requested while a full refresh is running is retried every 0.5 s until the refresh has finished.
  - Tested with a fake nmdaemon (`WIFI_SCAN` / `WIFI_SCAN_RESULTS` counted per step): every case behaves as described.
  - Why the cache alone is not enough: while associated, net80211 updates the cache only during a scan, so without active scans the list freezes (no new networks, stale signal values). See N3.

### N3. After an active scan on an associated interface, wpa_supplicant often roams
- **Correction (2026-12-06):** the first version of this entry said the scan itself disconnects the interface, caused by a "foreground" scan in nmdaemon. The investigation showed otherwise (details and source references in nmdaemon `PROBLEMS.md` D9).
- **Observed on 2026-12-05:**
  - After an active `WIFI_SCAN`, wpa_supplicant switched to the other access point of the same network (`3a:07:16:e6:87:54` ↔ `3a:07:16:35:3c:f0`): about 1 s link down, then dhclient removed the IPv4 address and got it back about 6 s later.
  - During the switch, `ifconfig` showed `no carrier` / `SCANNING` and `WIFI_STATUS` was empty.
  - Syslog shows 5 such roams from about 12 test scans.
  - With the old client's active scan on every refresh (every 60–180 s), this explains the bouncing status (S7), the BSSID changing between refreshes, and short real connectivity drops.
- **Cause:**
  - wpa_supplicant re-runs its roaming decision after every scan it is told about (`driver_bsd` reports every kernel scan-done message), and the scan results on this hardware are unreliable: RSSI 0 for some access points, stale values for the associated one.
  - There is no foreground/background choice: LinuxKPI is built without background-scan support, so every scan is the same firmware scan, and it always covers 2.4 and 5 GHz.
  - Any active scan triggers this (`WIFI_SCAN`, `WPA_SCAN`, `ifconfig wlan0 scan`), so it can't be avoided by choosing another scan command.
- **Status: MITIGATED** in the client: active scans on an associated interface are limited to explicit user actions and one periodic scan per 10 minutes (N2). The remaining cause is outside this project: LinuxKPI/iwlwifi scan reporting, and wpa_supplicant's roaming on bad data.

### N4. Connecting to a 5 GHz network fails, and the network then disappears from the menu
- **Found on 2026-12-06** while connecting to `Freebox-2AE167` (5 GHz) from the tray.
  - First attempt (21:54): failed with `NETID MISMATCH`; wlan0 stayed on ppp-rrr, and Freebox-2AE167 was gone from the menu at the next refresh.
  - Second attempt (22:16, after "Scan Wifi"): ended with `SUCCESS`, but only after detours.
  - Recorded with a wpa_supplicant debug monitor. Details: nmdaemon `PROBLEMS.md` D10–D12.
- **Main causes (outside the client):**
  - **nmdaemon D10:** the scan wpa_supplicant runs after `REASSOCIATE` is answered from the kernel cache while it is less than 60 s old (`SCAN_CHECK` in `driver_bsd`). The 5 GHz entry, which has RSSI 0 on this hardware, was already gone from that cache, so wpa_supplicant chose ppp-rrr.
  - **nmdaemon D11:** the first association attempt after leaving the current access point is aborted within a millisecond (probably a late disassociation event from the old access point). The target is ignored for 10 s, and nmdaemon's interface down/up workaround then kills dhclient.
  - **nmdaemon D12:** the raised priority (500) stays after a failed connect, so a later scan made wpa_supplicant switch to Freebox-2AE167 on its own.
- **Why the network leaves the menu:** after the failed step, the kernel scan cache no longer holds the entry, and the tray shows the cache (N2). That part is correct behaviour; the cause is D10.
- **Client-side parts (fixed in phase 4, 2026-12-06):**
  - **W1:** `NETID MISMATCH` / `TIMEOUT` used to be written only to the debug log. The user now gets a message, including which network wlan0 ended up on.
  - **Tray:** a network with unknown strength (RSSI 0) used to look like a normal entry. It is now shown as `<SSID> (?)` and sorted last.
- **Status: OPEN** for the main causes, which belong in nmdaemon (D10–D12). The client parts are fixed.

---

## M. Miscellaneous

- **M1.** Polling every 60 s (menu open) or 180 s (idle) is too slow for showing status.
  - nmdaemon supports `SUBSCRIBE` events: WIFI `WIFI_STA_ASSOC`, `WIFI_STA_DISASSOC`, `WIFI_SCAN_DONE`; SYSTEM/INTERFACE `IF_INFO_CHANGED`, `IF_ADDR_ADDED`.
  - Use these for event-driven updates, and keep only a slow fallback poll. The client listening socket must be directly in `/tmp` or `/var/tmp` and must not be owned by root (`doc/commands.md`, "Subscriptions").
- **M2.** `main.cpp:39`: `sleep(2)` after `StartMonitoring()` is useless, because `StartMonitoring()` already runs `UpdateStatus()` synchronously.
  - A wlan interface whose `STATUS` is missing (`UNKNOWN`) at startup gets no tray at all (`main.cpp:48`).
  - **Status: FIXED** (phase 3, 2026-12-06). `sleep(2)` removed. A `wlan*` interface gets a tray whatever its `STATUS`/`MEDIA`; the filters still apply to wired interfaces.
- **M3.** `NetworkTray` constructor (`NetworkTray.cpp:50`): `dialogEthernetConfig = std::make_unique<ethernetconfig>()` is never used. It creates an extra `NMDaemonCheckStatus` per tray.
  - **Status: FIXED** (phase 3, 2026-12-06). Member and creation removed.
- **M4.** `slotQuit()` calls `exit(0)` (`:716`), which skips destructors. Use `qApp->quit()`.
  - **Status: FIXED** (phase 3, 2026-12-06).
- **M5.** `checkIfStatus()` (`:599`) calls `UpdateStatusJails`, `UpdateStatusInterfaces` and `UpdateStatusWifi`, then `StartMonitoring()`, which repeats the full refresh (S4).
  - **Status: FIXED** (phase 3, 2026-12-06). One `UpdateStatus()`.
- **M6.** The netKey dialog: closing the window (instead of pressing Cancel) doesn't emit `cancel()`, so `SlotStartMonitoring` isn't called. This is partly hidden by S4, because the timer is restarted anyway.
  - **Status: PARTLY FIXED** (phase 2): monitoring is restarted after each key dialog in `slotWifiConnectError` closes. The dialog connections themselves are phase 4 (W2/W4).
  - **Status: FIXED** (phase 4, 2026-12-06). The answer is read after `exec()` returns; only `saved()` with a non-empty key counts. Closing the window is a cancel like the Cancel button (tested), and monitoring is restarted by `endWifiOperation()` either way.
- **M7.** `nmjsonconst.h` in `src/nmdaemon/` is an old copy of nmdaemon's version. It lacks `JSON_DATA_ERR_NO_DATA`, `JSON_PARAM_REQUEST`, `JSON_PARAM_SOCKET`, `JSON_PARAM_EVENT` and others, which are needed for M1 and for the `*_ASYNC` commands.
  - **Status: FIXED** (2026-12-05, by the user): updated from nmdaemon's version, without the nlohmann-dependent constants.
- **M8.** WPA3 (SAE) networks are reported as `WPA2-PSK` by `GetWifiNetworkSecurity` (it only checks for `RSN`), so adding them may fail authentication.
  - **Status: NOT FIXABLE in the client** (checked in phase 4, 2026-12-06). nmdaemon's `IES` field only names the elements (`"RSN HTCAP …"`) and doesn't contain the AKM suites, so SAE can't be recognized. wpa_supplicant can (`[RSN-SAE-CCMP]` in `wpa_cli scan_results`). Needs an nmdaemon change: report the AKM suites, for example `"AKM": ["PSK", "SAE"]`, in `WIFI_SCAN(_RESULTS)`.
  - The SAE networks seen here (`fbx-…`) are mesh links; they are now hidden from the tray anyway (M10).
- **M9.** (found in phase 3, 2026-12-06) A tray started while nmdaemon is not running creates no tray icon at all.
  - `main.cpp` builds the device list once, from the first refresh. With nmdaemon down that list is empty, so no `NetworkTray` is created and the program keeps running with nothing to show.
  - Monitoring itself does retry (S4), but nothing creates the trays later.
  - **Possible fix:** if no device is found, wait for `statusUpdated()` and build the trays from the first non-empty interface list.
- **M10.** (found in phase 3, 2026-12-06) Hidden networks (empty SSID) are listed in the menu under their BSSID (`GetLastNetsWifiPower`).
  - Clicking one passes the BSSID as an SSID to the connect/add flow, which can't work.
  - **Possible fix:** leave hidden networks out of the tray menu (they need the SSID typed in, e.g. in wificonfig), or connect them by `BSSID`. To decide in phase 4.
  - **Status: FIXED** (phase 4, 2026-12-06). `GetLastNetsWifiPower()` (used only by the tray) leaves out hidden networks. It also leaves out entries that are not an access point (no `E` = ESS in `CAPS`), such as the Freebox mesh links (`fbx-…`, `CAPS: "P"`, `[MESH]` in wpa_supplicant), which can't be joined as a station either. Entries without `CAPS` are kept. Tested: neither kind appears in the menu.

---

## Proposed order of fixes

1. **Communication layer:** C1, C2, C3 (short-term guard), C4, C5, C6, S2.
2. **Status and icons:** S1, S3, S4, S5, S6.
3. **Connect and scan:** W1–W8, N1, N2.
4. **Event-driven updates and a worker-thread client:** M1, C3 (long-term).

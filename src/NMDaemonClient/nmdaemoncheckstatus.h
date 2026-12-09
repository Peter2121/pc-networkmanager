#ifndef NMDAEMONCHECKSTATUS_H
#define NMDAEMONCHECKSTATUS_H

#include "nmdaemonclient.h"
#include <QTimer>
#include <QHash>
#include <QDateTime>
#include <QSet>

struct WifiNetworkDetails
{
    QString SSID;
    QString Security;
    int Power;
};

class NMDaemonCheckStatus : public NMDaemonClient
{
    Q_OBJECT
protected:
//    static long constexpr REFRESH_TIME_DEFAULT_MSEC = 180000;   // 180sec = 3min
    static long constexpr REFRESH_TIME_DEFAULT_MSEC = 60000;   // 60sec = 1min
    static inline const QString CMD_GET_WPA_IF_LIST = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_LIST_IF\" }";
    static inline const QString CMD_GET_SYS_IF_STATUS = "{ \"SCOPE\" : \"SYSTEM\", \"CMD\" : \"IF_LIST\" }";
    static inline const std::string CMD_WIFI_SCAN = "{ \"SCOPE\" : \"WIFI\", \"CMD\" : \"WIFI_SCAN\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const QString CMD_GET_SYS_JAIL_LIST = "{ \"SCOPE\" : \"SYSTEM\", \"CMD\" : \"JAIL_LIST\" }";
    long refreshTime;   // msec
    QJsonArray lastIfStatus;
    QJsonArray lastJailStatus;
    QVector<QPair<QString,QJsonObject>> lastWifiNetStatus;  // <ifname,status>
    QVector<QPair<QString,QJsonObject>> lastWifiIfStatus;  // <ifname,status>
    QVector<QString> wifiInterfaces;
    bool isMonitoring;
    // C3 (short-term): requests spin a nested event loop, so the timer, menu or
    // user actions can call UpdateStatus() while one is still running. Only one
    // runs at a time; a call made meanwhile is remembered and run once after.
    // Main thread only.
    bool updateInProgress;
    bool updatePending;
//    bool isWaitingForData;
    QTimer *timerMonitoring;
    NMDaemonSpy* spy;
    // N2/N3 scan policy. While associated, every active scan makes
    // wpa_supplicant re-run its roaming decision on the (unreliable) new
    // results, which can cost a ~1 s reassociation plus a DHCP renewal.
    // So while associated, the periodic refresh does an active scan only every
    // activeScanIntervalMsec (0 = never) and otherwise reads the cache.
    static constexpr int ACTIVE_SCAN_INTERVAL_DEFAULT_MSEC = 600000;   // 10 min
    // Retry delay for ScanWifi() requested during a running full refresh
    static constexpr int SCAN_RETRY_MSEC = 500;
    int activeScanIntervalMsec;
    QHash<QString, QDateTime> lastActiveScan;   // ifname -> time of the last active scan attempt
    // Creation time: for the periodic refresh, an associated interface that
    // was never scanned actively counts as scanned at this time (see
    // UpdateStatusWifi())
    QDateTime createdTime;
    // D16a: interfaces where wpa_supplicant is still trying to connect after a
    // WPA_CONNECT answered CONNECTING - no active scan by the refresh there
    QSet<QString> connectPendingIfs;
    // True if no active scan of this interface was attempted within max_age_msec
    bool IsActiveScanDue(const QString&, int max_age_msec) const;
    // N1: scan one wireless interface. Active scan (WIFI_SCAN) if 'active',
    // falling back to the cached results (WIFI_SCAN_RESULTS) when it fails.
    // Returns the DATA object, empty if both failed.
    QJsonObject ScanWifiInterface(const QString&, bool active);
    // Replace (or add) the saved scan result of one interface
    void SetLastWifiNetStatus(const QString&, const QJsonObject&);
    // S5: signal strength in percent (0..100) from SIGNAL/NOISE of a scan entry
    static int GetSignalPercent(const QJsonObject&);
public slots:
        void UpdateStatus();
        void SlotStartMonitoring();
public:
    NMDaemonCheckStatus(int, QString);  // msec
    NMDaemonCheckStatus(QString);  // msec
    NMDaemonCheckStatus(int);  // msec
    NMDaemonCheckStatus();
    ~NMDaemonCheckStatus();
    // S4: refresh_now=false starts only the timer, for a caller that has just
    // refreshed itself. Monitoring starts even if nmdaemon is not reachable
    // yet - the next refresh reconnects (see NMDaemonClient::ResetConnection).
    void StartMonitoring(bool refresh_now = true);
    void StopMonitoring();
    void SetInterval(int);
    // S2/S4: these never touch timerMonitoring, and keep the previously saved
    // status when their request fails
    bool UpdateStatusInterfaces();
    bool UpdateStatusJails();
    bool UpdateStatusWifi();
    // N1/N2: active scan of one interface on an explicit user request ("Scan
    // Wifi", opening the tray menu, wificonfig "Rescan"). Emits
    // wifiNetStatusUpdated() and statusUpdated().
    // max_age_msec > 0: skip the scan (return true) if one was attempted
    // within that time - e.g. for a menu opened several times in a row.
    // N3: on an associated interface this may make wpa_supplicant roam to
    // another access point (nmdaemon PROBLEMS.md D9) - only for user actions.
    bool ScanWifi(QString, int max_age_msec = 0);
    // N2: how often the periodic refresh may do an active scan of an
    // associated interface (msec, 0 = never; default 10 min). A disconnected
    // interface is always scanned actively - there is nothing to roam away from.
    void SetActiveScanInterval(int);
    // D16a: while wpa_supplicant is still trying to connect an interface
    // (WPA_CONNECT answered CONNECTING), the periodic refresh reads only the
    // cached scan results there. Its active scans (every refresh of an
    // unassociated interface) would compete with wpa_supplicant's own scans
    // and association attempts.
    void SetConnectPending(const QString& ifname, bool pending);
    // S3: administrative UP flag from IF_LIST (unlike STATUS, which is NO_CARRIER
    // both for a disabled interface and for an enabled but unassociated wlan).
    // Unknown interface (no IF_LIST data yet) -> true, so it is not skipped.
    bool isUp(QString) const;
    QJsonArray getLastIfStatus() const { return lastIfStatus; }
    QJsonArray getLastJailStatus() const { return lastJailStatus; }
    QVector<QPair<QString,QJsonObject>> getLastWifiNetStatus() const { return lastWifiNetStatus; }
    QVector<QPair<QString,QJsonObject>> getLastWifiIfStatus() const { return lastWifiIfStatus; }
    QPair<QString,int> GetLastIfWifiNetwork(QString ifname) const;  // <SSID,power>
    // <SSID, signal %> of joinable networks (M10: no hidden, no non-ESS entries)
    QVector<QPair<QString,int>> GetLastNetsWifiPower(QString) const;
    // W6: security type (OPEN/WEP/WPA-PSK/WPA2-PSK) from the last scan; empty = unknown
    QString GetLastWifiNetworkSecurity(QString ifname, QString ssid) const;
    QVector<WifiNetworkDetails> GetLastNetsWifiDetails(QString) const;
    QString GetLastIfStatusString(QString) const;
    QPair<QString,QString> getIfMedia(QString) const;   // Status, Media
    bool isUpAndRunning(QString) const;
    std::shared_ptr<QVector<QString>> GetLastIPv4AliasesFromInterface(QString);
    std::unique_ptr<QVector<QString>> GetLastJailsIPv4();
    std::unique_ptr<QVector<QString>> GetLastJailsIPv6();
    signals:
        // Emitted once at the end of every full refresh (UpdateStatus) and
        // after ScanWifi - the one signal a status display needs
        void statusUpdated();
        void wifiIfListUpdated();
        void ifStatusUpdated();
        void jailStatusUpdated();
        void wifiNetStatusUpdated();
        void wifiIfStatusUpdated();
};

#endif // NMDAEMONCHECKSTATUS_H

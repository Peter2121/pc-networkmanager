#ifndef NMDAEMONCHECKSTATUS_H
#define NMDAEMONCHECKSTATUS_H

#include "nmdaemonclient.h"
#include <QTimer>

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
    // N1/N2: explicit active scan of one interface ("Scan Wifi", wificonfig
    // "Rescan"). Emits wifiNetStatusUpdated() and statusUpdated().
    // N3: with the current nmdaemon, an active scan briefly disconnects an
    // associated interface (nmdaemon PROBLEMS.md D9) - call it only on an
    // explicit user request. The periodic refresh uses cached results.
    bool ScanWifi(QString);
    // S3: administrative UP flag from IF_LIST (unlike STATUS, which is NO_CARRIER
    // both for a disabled interface and for an enabled but unassociated wlan).
    // Unknown interface (no IF_LIST data yet) -> true, so it is not skipped.
    bool isUp(QString) const;
    QJsonArray getLastIfStatus() const { return lastIfStatus; }
    QJsonArray getLastJailStatus() const { return lastJailStatus; }
    QVector<QPair<QString,QJsonObject>> getLastWifiNetStatus() const { return lastWifiNetStatus; }
    QVector<QPair<QString,QJsonObject>> getLastWifiIfStatus() const { return lastWifiIfStatus; }
    QPair<QString,int> GetLastIfWifiNetwork(QString ifname) const;  // <SSID,power>
    QVector<QPair<QString,int>> GetLastNetsWifiPower(QString) const;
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

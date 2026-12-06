#ifndef NMDAEMONCLIENT_H
#define NMDAEMONCLIENT_H

#include "NMDaemonClient_global.h"
#include <QString>
#include <QLocalSocket>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDataStream>
#include <QSignalSpy>
//#include <QMutex>
#include <QSemaphore>
#include <QtConcurrent>
#include <QSharedPointer>
#include <functional>
#include <atomic>
#include <mutex>
#include <chrono>
#include <unistd.h>
#include <sockpp/unix_connector.h>
#include <sockpp/version.h>
//#include <async++.h>
#include "asynstep.hpp"
#include "../nmdaemon/nmjsonconst.h"
#include "nmdaemonspy.h"
#include "nmdaemonworker.h"

class EthernetConfigData;

class NMDaemonClientException : public std::exception
{
protected:
    std::string Info;

public:
    NMDaemonClientException(std::string info) : Info(info) {}
    const char *what()
    {
        return Info.c_str();
    }
};

class NMDAEMONCLIENT_EXPORT NMDaemonClient : public QObject
{

Q_OBJECT

protected:
    static inline const std::string CMD_CONNECT_WIFI_NET_SSID = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_CONNECT\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"SSID\" : \"%s\" } }";
    static inline const std::string CMD_CONNECT_WIFI_NET_ID = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_CONNECT\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d } }";
    static inline const std::string CMD_WPA_LIST_NETWORKS = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_LIST\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"DETAILS\": false } }";
    static inline const std::string CMD_WPA_LIST_NETWORKS_DETAILED = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_LIST\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"DETAILS\": true } }";
    static inline const std::string CMD_WPA_SCAN_NETWORKS = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SCAN\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_WPA_UPDATE_PSK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SETPSK\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"PSK\" : \"%s\" } }";
    static inline const std::string CMD_WPA_ADD_SECURE_NETWORK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_ADD\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"SSID\" : \"%s\", \"PSK\" : \"%s\", \"PROFILE\": \"%s\" } }";
    static inline const std::string CMD_WPA_ADD_OPEN_NETWORK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_ADD\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"SSID\" : \"%s\", \"PROFILE\": \"OPEN\" } }";
    static inline const std::string CMD_WPA_SAVE = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SAVE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_WPA_ENABLE_NETWORK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SETPARAM\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"PARAM_NAME\" : \"disabled\", \"PARAM_VALUE\" : \"0\", \"PARAM_QUOTES\" : false } }";
    static inline const std::string CMD_WPA_DISABLE_NETWORK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SETPARAM\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"PARAM_NAME\" : \"disabled\", \"PARAM_VALUE\" : \"1\", \"PARAM_QUOTES\" : false } }";
    static inline const std::string CMD_WPA_REMOVE_NETWORK = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_REMOVE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d } }";
    static inline const std::string CMD_WPA_RESET = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_RESET\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_WIFI_SCAN_RESULTS = "{ \"SCOPE\" : \"WIFI\", \"CMD\" : \"WIFI_SCAN_RESULTS\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_WIFI_SCAN = "{ \"SCOPE\" : \"WIFI\", \"CMD\" : \"WIFI_SCAN\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_GET_IPV4_ADDRESS = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP4_ADDR_GET\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_GET_IPV4_DHCP_STATUS = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP4_GET_DHCP_STATUS\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_SET_IPV4_ADDRESS = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP_ADDR_SET\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"IPV4 ADDRESS\" : \"%s\", \"IPV4 SUBNET MASK\" : \"%s\" } }";
    static inline const std::string CMD_ADD_IPV4_ADDRESS = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP_ADDR_ADD\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"IPV4 ADDRESS\" : \"%s\", \"IPV4 SUBNET MASK\" : \"%s\" } }";
    static inline const std::string CMD_REMOVE_IPV4_ADDRESS = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP_ADDR_REMOVE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"IPV4 ADDRESS\" : \"%s\", \"IPV4 SUBNET MASK\" : \"%s\" } }";
    static inline const std::string CMD_SET_IF_ENABLE = "{ \"SCOPE\" : \"SYSTEM\", \"CMD\" : \"IF_ENABLE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_SET_IF_DISABLE = "{ \"SCOPE\" : \"SYSTEM\", \"CMD\" : \"IF_DISABLE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_SET_IPV4_DHCP_ENABLE = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP4_DHCP_ENABLE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_SET_IPV4_DHCP_DISABLE = "{ \"SCOPE\" : \"INTERFACE\", \"CMD\" : \"IP4_DHCP_DISABLE\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_WPA_SET_NETWORK_PRI = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SETPARAM\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"PARAM_NAME\" : \"priority\", \"PARAM_VALUE\" : \"%d\", \"PARAM_QUOTES\" : false } }";
    static inline const std::string CMD_WPA_SET_NETWORK_SSID = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SETPARAM\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"PARAM_NAME\" : \"ssid\", \"PARAM_VALUE\" : \"%s\", \"PARAM_QUOTES\" : true } }";
    static inline const std::string CMD_WPA_SET_NETWORK_BSSID = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SET_BSSID\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\", \"NETID\" : %d, \"BSSID\" : \"%s\" } }";
    static inline const std::string CMD_WIFI_STATUS = "{ \"SCOPE\" : \"WIFI\", \"CMD\" : \"WIFI_STATUS\", \"DATA\" : { \"INTERFACE NAME\" : \"%s\" } }";
    static inline const std::string CMD_ROUTE_GET_DEFAULT = "{ \"SCOPE\" : \"ROUTE\", \"CMD\" : \"RT_DEF_GET\" }";
    static inline const std::string CMD_ROUTE_SET_DEFAULT = "{ \"SCOPE\" : \"ROUTE\", \"CMD\" : \"RT_DEF_SET\", \"DATA\" : { \"IPV4 GATEWAY\" : \"%s\" } }";
    static inline const std::string CMD_ROUTES_LIST = "{ \"SCOPE\" : \"ROUTE\", \"CMD\" : \"RT_LIST\" }";
    static inline const std::string CMD_RCCONF_WRITE = "{ \"SCOPE\" : \"SYSTEM\", \"CMD\" : \"RCCONF_WRITE\", \"DATA\" : %s }";

    //static inline const QString CMD_GET_WPA_IF_LIST = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_LIST_IF\" }";
    //static inline const QString CMD_GWPA_TSAV = "{ \"SCOPE\" : \"WPA\", \"CMD\" : \"WPA_SAVE\", \"DATA\" : { \"INTERFACE NAME\" : \"wlan0\" } }";
    static inline const QString NMD_SOCKET_DEFAULT = "/var/run/nmd.socket";
    static constexpr int NM_MAXBUF = 8192;
    static constexpr int SOCKET_CONNECT_TIMEOUT_MSEC = 500;
    static constexpr std::chrono::milliseconds WAIT_TIME = std::chrono::milliseconds(200);
    static constexpr int WAIT_CYCLES = 10;
    //QLocalSocket* nmdSocket;
    // C2/C5: one request at a time may own the socket; a request waits at most
    // this long for the lock. Must be longer than the longest read timeout,
    // otherwise a request queued behind a legitimately long one (WPA_CONNECT)
    // would fail spuriously.
    static constexpr int LOCK_WAIT_MSEC = 100000;
    static constexpr int WRITE_WAIT_TIME_MSEC = 5000;
    sockpp::unix_connector* nmdUnixSocket;
    QString socketPath;
    bool isPersistentConn;
    // Written from async++ pool threads (inside AsyncSendRequest) and read from
    // the main thread (StartMonitoring etc.)
    std::atomic<bool> isConnected;
    // Serializes DoConnect / DoDisconnect / ResetConnection between threads
    std::recursive_mutex connAccess;
    char buf[NM_MAXBUF];
    //NMDaemonSpy* spy;
    bool DoConnect();
    bool DoDisconnect();
    // C2: drop the connection after an I/O error or timeout, so the next
    // request reconnects and a late reply can't be taken for the next request's
    void ResetConnection();
    int GetReadTimeoutMsec(const QJsonObject&) const;
    void readData();
    QString lastError;
    QJsonObject lastJsonReceived;
//    QMutex writeSocket;
    QSemaphore writeSocket;
    QString checkDataResultSource;
    std::function<void()> callbackFunctionSuccess;
    std::function<void()> callbackFunctionError;
    //void CbWifiConnectSsid(QString, QString);
    //void CbWifiConnectNetid(QString, int);
    // WPA_SAVE without the dataSuccess/dataError signals of SaveConfig()
    bool SaveConfigQuiet(QString);
    //void cbWifiNetEnable(QString, QString);
    //void cbWifiNetAdd(QString, QString);
    void cbSendSuccessWifiNetEnable(QString ssid) { emit successWifiNetEnable(ssid); }
    //void cbSendSuccessWifiNetAdd(QString ssid, int id) { emit successWifiNetAdd(ssid,id); }
    bool CheckUpdateWpaNetworkListResult(QJsonObject);
    bool CheckAddNetworkResult(QJsonObject, QString);
    //void CBUpdateWpaNetworkList(QString);
    QJsonObject GetJsonForSsid(QString);
    QJsonObject GetJsonForSsid(QString, QJsonObject);
    QJsonObject AsyncSendRequest(QJsonObject);
    QJsonObject AsyncGetWpaNetworkList(QString, bool=false);
    int GetWpaNetworkId(QString, QString);
    QJsonObject GetJsonForRcConf(EthernetConfigData*);
public:
    // C2: read timeouts for one reply. nmdaemon serializes the work of ALL its
    // clients (static work_access mutex), so a reply can be delayed by another
    // client's long request - hence generous values.
    // Daemon worst cases (nmdaemon/src/nmworkerwpa.*, nmworkerieee80211.*):
    // every wpa_supplicant control command costs >= 300 ms, REASSOCIATE waits
    // up to 2*50*300 ms = 30 s, then the interface down/up workaround waits up
    // to another ~30 s; WIFI_SCAN waits up to 5 s per PF_ROUTE read.
    static int constexpr DEFAULT_READ_WAIT_TIME_MSEC = 30000;
    static int constexpr SCAN_READ_WAIT_TIME_MSEC = 30000;
    static int constexpr CONNECT_READ_WAIT_TIME_MSEC = 90000;   // WPA_CONNECT, WPA_SELECT, WPA_REASSOC
    static int constexpr WPA_LIST_DETAILED_READ_WAIT_TIME_MSEC = 90000;  // WPA_LIST with DETAILS:true
    static inline const QString WIFI_SECURITY_ERROR = "ERROR";
    static inline const QString WIFI_SECURITY_OPEN = "OPEN";
    static inline const QString WIFI_SECURITY_WEP = "WEP";
    static inline const QString WIFI_SECURITY_WPA_PSK = "WPA-PSK";
    static inline const QString WIFI_SECURITY_WPA2_PSK = "WPA2-PSK";
    // ConnectWifiNetworkGetResult(): nmdaemon could not be asked at all
    static inline const QString WIFI_CONNECT_TRANSPORT_ERROR = "TRANSPORT ERROR";

    NMDaemonClient();
    NMDaemonClient(bool);
    NMDaemonClient(QString, bool);
    ~NMDaemonClient();
    //bool sendRequest(QJsonObject);
    QString GetLastError();
    bool ConnectWifiNetwork(QString, QString);
    bool ConnectWifiNetwork(QString, int);
    // W1: WPA_CONNECT with the result interpreted (see nmdaemonclient.cpp):
    // (ifname, ssid, netid or -1, &DATA) -> SUCCESS / TIMEOUT / NETID MISMATCH / ... / WIFI_CONNECT_TRANSPORT_ERROR
    QString ConnectWifiNetworkGetResult(QString, QString, int, QJsonObject* = nullptr);
    // W5/W6: WPA_ADD + WPA_SAVE, returns the new network id or -1
    // (ifname, ssid, psk, security: OPEN/WEP/WPA-PSK/WPA2-PSK or empty = detect)
    int AddNetworkGetId(QString, QString, QString, QString);
    // W5: configured networks (WPA_LIST), read now; *ok = false on failure
    QVector<QJsonObject> GetWpaNetworkList(QString, bool* = nullptr);
    //bool UpdatePsk(QString, QString, QString, bool);
    bool UpdatePskAndSave(QString, QString, QString, bool);
    //bool UpdatePsk(QString, int, QString, bool);
    bool UpdatePskAndSave(QString, int, QString, bool);
    bool AddNetwork(QString, QString, QString, bool);
    bool AddNetwork(QString, QString, QString, QString, bool);
    //bool addOpenNetwork(QString, QString);
    bool SaveConfig(QString);
    //bool tsavConfigg(QString);
    //bool EnableNetwork(QString, QString);
    QString GetWifiNetworkSecurity(QString, QString) const;
    bool CheckSuccess(QJsonObject);
    QString GetIPv4Address(QString);
    bool IsDhcp4Enabled(QString);
    bool SetIPv4Address(QString, QString, QString);
    bool AddIPv4Address(QString, QString, QString);
    bool RemoveIPv4Address(QString, QString, QString);
    bool EnableInterface(QString);
    bool DisableInterface(QString);
    //bool sendCommand(QString, QString);
    bool AsyncSendCommand(QString, QString);
    QJsonObject AsyncSendCommandGetResult(QString, QString);
    bool EnableDhcp4(QString);
    bool DisableDhcp4(QString);
    bool UpdateWpaNetworkList(QString, bool=false);
    bool SetNetworkEnabled(QString, int, bool);
    bool SetNetworkPriority(QString, int, int);
    bool RemoveNetwork(QString, int);
    bool RemoveNetworkAndSave(QString, int);
    bool SetNetworkSsid(QString, int, QString);
    bool SetNetworkBssid(QString, int, QString);
    bool ResetWpa(QString);
    QPair<QString, QString> GetRouteDefault4();
    bool SetDefaultGateway4(QString);
    bool SetRcConfEthernet(EthernetConfigData*);
signals:
    void dataReady(QJsonObject);
    void connected();
    void disconnected();
    void dataReceived();
    void dataError(QString, QString);
    void dataSuccess(QString, QString);
    void successWifiConnect(QString);
    void errorWifiConnect(QString, QString);
    void successWifiConnect(int);
    void errorWifiConnect(int, QString);
    void successWifiNetEnable(QString);
    void errorWifiNetEnable(QString, QString);
    void successWifiNetAdd(QString,int);
    void errorWifiNetAdd(QString, QString);
    void UpdatedWpaNetworkList(QSharedPointer<QVector<QJsonObject>>);
private slots:
    void slotDataReceived();
    void slotCheckDataResult(QJsonObject);
    void SlotDataError(const QString&);
    void SlotReadData();
};

#endif // NMDAEMONCLIENT_H

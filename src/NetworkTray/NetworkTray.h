// QT Includes
#include <qpair.h>
#include <QProcess>
#include <QDialog>
#include <QFileSystemWatcher>
#include <QSystemTrayIcon>
#include <QMenu>
#include <QElapsedTimer>
#include <QTimer>

#include "netKey.h"
#include "../backend/backend-network.h"
#include "../NMDaemonClient/nmdaemoncheckstatus.h"
#include "../ethernetconfig/ethernetconfig.h"
#include "../ethernetconfig/ethernetconfigdata.h"
#include "../wificonfig/wificonfigwidgetbase.h"

//#define PROGPATH QString("/usr/local/share/trueos/pc-netmanager")
#define PROGPATH QString("../../../pc-networkmanager")
#define ETHCONFIGPATH QString("../ethernetconfig")
#define WIFICONFIGPATH QString("../wificonfig")
#define IFCONFIG QString("/sbin/ifconfig")
//#define USE_SVG = 1

class QString;
class QPixmap;

class NetworkTray : public QDialog {
   Q_OBJECT

private:
    static inline const QString IF_WIFI_PREFIX = "wlan";
    static constexpr int IDLE_REFRESH_TIME_MSEC = 180000;
    static constexpr int ACTIVE_REFRESH_TIME_MSEC = 60000;
    // N2: opening the menu starts an active scan only if the last one is older
    static constexpr int MENU_SCAN_MAX_AGE_MSEC = 60000;
    // D16a: after WPA_CONNECT answered CONNECTING (wpa_supplicant still
    // trying), the status is refreshed this often until wlan is connected...
    static constexpr int PENDING_CONNECT_POLL_MSEC = 5000;
    // ...or until this time has passed (nmdaemon itself has already waited ~45 s)
    static constexpr int PENDING_CONNECT_MAX_MSEC = 120000;

public:
   NetworkTray(NMDaemonCheckStatus* nmds);
   ~NetworkTray();
   void programInit(QString);

private slots:
   void onActivated(QSystemTrayIcon::ActivationReason);
   void openConfigDlg();
   void openWlanConfigDlg();
   void resetWpaSupplicant();
   void checkIfStatus();
   void UpdateStatus();
   void setIdleScanTimeout();
   void setActiveScanTimeout();
   void scanWifi();
   void slotQuit();
   void slotSave();
   //void slotGetNetKey(QAction* act);
   void slotConnect();
   void slotShowIfStatus();
   void pendingConnectPoll();

protected:
   static constexpr short NUM_SEPARATORS = 3;
   NMDaemonCheckStatus* nmdStatus;
   QAction* QuitAction;
   QAction* SaveAction;
   QAction* ConfigAction;
   QAction* ConfigWlanAction;
   QAction* ResetAction;
   QAction* ScanAction;
   QAction* StatusAction;
   QVector<QAction*> ConnectActions;
   QAction* SeparatorActions[NUM_SEPARATORS];
   QSystemTrayIcon *TrayIcon;
   QMenu *TrayIconMenu;
   QIcon IconWiredConnect;  // nm-adhoc
   QIcon IconWiredDisconnect;   // nm-no-connection
   QIcon IconWifiConnect;   // nm-signal-100
   QIcon IconWifiConnect00;    // nm-signal-00: connected, very weak signal
   QIcon IconWifiNoConnection; // nm-no-connection: not connected (S5)
   QIcon IconWifiConnect25; // nm-signal-25
   QIcon IconWifiConnect50; // nm-signal-50
   QIcon IconWifiConnect75; // nm-signal-75
   QIcon IconLocked;
   QIcon IconUnlocked;
   QIcon IconConfigure; // "preferences-system"
   QIcon IconQuit;  // "application-exit"
   QIcon IconReset;
   QIcon IconScan;
   QIcon IconSave;
   ethernetconfig *EthConfig;
   wificonfigwidgetbase *WlanConfig;
private:
   backend::NetDevice *DEVICE;
   QString IfName;
   bool IsWireless;
   QString LastWifiNetwork;
   int LastWifiPower;
   // W3/C3: one connect operation at a time (replaces the retry counter)
   bool connectInProgress;
   void loadIcons();
   // Wi-Fi connect flow (phase 4, see NetworkTray.cpp)
   void beginWifiOperation();
   void endWifiOperation();
   int findConfiguredNetwork(const QString&, bool*) const;
   bool isSecuredNetwork(const QString&) const;
   bool askNetworkKey(const QString& ssid, const QString& title, QString* key);
   void connectToNetwork(const QString& ssid, int netid);
   void reportConnectResult(const QString& ssid, const QString& result, const QJsonObject& data);
   // D16a "connecting" state: set when WPA_CONNECT answered CONNECTING,
   // ended by UpdateWifiStatus() (connected, connected elsewhere, time limit)
   // or by a new connect operation
   QString pendingConnectSsid;
   QElapsedTimer pendingConnectTime;
   QTimer *pendingConnectTimer;
   void startPendingConnect(const QString& ssid);
   void endPendingConnect();
   void checkPendingConnect(const QString& connected_ssid);
   void notify(const QString& message, QSystemTrayIcon::MessageIcon icon = QSystemTrayIcon::Information);
   QFileSystemWatcher *fileWatcherClosed;
   void setTrayIcon();
   QIcon getWifiIcon(int power);
   // UpdateStatus() parts (phase 3)
   void UpdateWifiStatus();
   void UpdateWiredStatus();
   void UpdateNetworkList(const QString&);  // arg: connected SSID, left out of the list
   QString getIPv4Address() const;
   QString getWifiStatusLine(QPair<QString,int>, bool);
   QString ifconfigOutput;
   QProcess *runCommandProc;
   QProcess *getIfProc;
   QActionGroup *trayActionGroup;
};

// QT Includes
#include <qpair.h>
#include <QProcess>
#include <QDialog>
#include <QFileSystemWatcher>
#include <QSystemTrayIcon>
#include <QMenu>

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
    static constexpr short WIFI_CONNECT_MAX_RETRIES = 5;
    static constexpr short WIFI_CONNECT_RETRY_MSEC = 3000;
    static constexpr int IDLE_REFRESH_TIME_MSEC = 180000;
    static constexpr int ACTIVE_REFRESH_TIME_MSEC = 60000;
    // N2: opening the menu starts an active scan only if the last one is older
    static constexpr int MENU_SCAN_MAX_AGE_MSEC = 60000;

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
   void slotUpdatePskAndConnect(QString key, QString SSID, bool hexkey, QString security);
   void slotAddNetworkAndConnect(QString key, QString ssid, bool hexkey);
   void slotShowIfStatus();
   void slotShowError(QString source, QString message);
   void slotWifiConnectError(QString, QString);
   void slotWifiConnectSuccess(QString);
   void slotWifiEnableError(QString, QString);
   void slotWifiAddError(QString, QString);
   void slotWifiConnectNetwork(QString, int);
   void slotFinishRefreshSSIDList(QSharedPointer<QVector<QJsonObject>>);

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
   int numWifiConnectRetries;
   void loadIcons();
   void connectWifiNetwork(QString);
   QFileSystemWatcher *fileWatcherClosed;
   void setTrayIcon();
   QIcon getWifiIcon(int power);
   // UpdateStatus() parts (phase 3)
   void UpdateWifiStatus();
   void UpdateWiredStatus();
   void UpdateNetworkList(const QString&);  // arg: connected SSID, left out of the list
   QString getIPv4Address() const;
   QString getWifiStatusLine(QPair<QString,int>, bool);
   bool isNetworkConfigured(QString);
   QString ifconfigOutput;
   QProcess *runCommandProc;
   QProcess *getIfProc;
   QActionGroup *trayActionGroup;
   QSharedPointer<QVector<QJsonObject>> WPAConfiguredNetworks;
   QScopedPointer<netKey> dialogNetKey;
};

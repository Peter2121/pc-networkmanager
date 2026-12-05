#include <QDebug>
#include <QFile>
#include <QImage>
#include <QMenu>
#include <QProcess>
#include <QToolTip>
#include <QTextStream>
#include <QTimer>
#include <QTranslator>
#include <QWidgetAction>
#include <QMetaType>
#include <iostream>

#include "NetworkTray.h"
#include <trueos-netif.h>
#include <trueos-utils.h>

#define PREFIX QString("/usr/local")

// Public Variables
QString DeviceSSID;
QString DeviceSignalStrength = "";
int 	DeviceSavedStrength = 0;
QString DeviceWirelessSpeed = "";

QString username;

extern bool PICOSESSION;

NetworkTray::NetworkTray(NMDaemonCheckStatus* nmds) : QDialog(), dialogNetKey(nullptr)
{
     nmdStatus = nmds;
     QuitAction = nullptr;
     ConfigAction = nullptr;
     ConfigWlanAction = nullptr;
     ResetAction = nullptr;
     ScanAction = nullptr;
     StatusAction = nullptr;
     SaveAction = nullptr;
     TrayIcon = nullptr;
     TrayIconMenu = nullptr;
     DEVICE = nullptr;
     LastWifiPower = 0;
     numWifiConnectRetries = 0;
     IsWireless = false;
     for(short i=0; i<NUM_SEPARATORS; i++)
     {
         SeparatorActions[i] = nullptr;
     }
     dialogEthernetConfig=std::make_unique<ethernetconfig>();
     EthConfig = nullptr;
     WlanConfig = nullptr;
     fileWatcherClosed = nullptr;
     runCommandProc = nullptr;
     getIfProc = nullptr;
     trayActionGroup = nullptr;
     WPAConfiguredNetworks = nullptr;
     qRegisterMetaType<QSharedPointer<QVector<QJsonObject>>>();
}

NetworkTray::~NetworkTray()
{
    if(QuitAction != nullptr)
        delete QuitAction;
    if(ConfigAction != nullptr)
        delete ConfigAction;
    if(ConfigWlanAction != nullptr)
        delete ConfigWlanAction;
    if(ResetAction != nullptr)
        delete ResetAction;
    if(ScanAction != nullptr)
        delete ScanAction;
    if(StatusAction != nullptr)
        delete StatusAction;
    if(SaveAction != nullptr)
        delete SaveAction;
    foreach(const auto &pact, ConnectActions)
    {
        if(pact != nullptr)
            delete pact;
    }
    if(TrayIcon != nullptr)
        delete TrayIcon;
    if(TrayIconMenu != nullptr)
        delete TrayIconMenu;
    for(short i=0; i<NUM_SEPARATORS; i++)
    {
        if(SeparatorActions[i] != nullptr)
            delete SeparatorActions[i];
    }
    if(EthConfig!=nullptr)
        delete EthConfig;
    if(WlanConfig!=nullptr)
        delete WlanConfig;
}

void NetworkTray::onActivated(QSystemTrayIcon::ActivationReason reason)
{
    qDebug() << "onActivated called with the reason: " << reason;
}

void NetworkTray::slotSave()
{
    nmdStatus->SaveConfig(IfName);
}

void NetworkTray::slotFinishRefreshSSIDList(QSharedPointer<QVector<QJsonObject>> wpa_networks)
{
    qDebug() << "slotFinishRefreshSSIDList: " << (*wpa_networks).length() << " networks";
    WPAConfiguredNetworks = wpa_networks;
}

void NetworkTray::programInit(QString device)
{
    //Setup all the null pointers to start with
    runCommandProc = 0;
    getIfProc = 0;
    trayActionGroup = 0;
    fileWatcherClosed = 0;
    DEVICE = 0;
    IfName = device;
    QAction* connect_action = nullptr;
    //
    // Load the icons we'll be using into memory
    // TODO:
    // 1. Use icons from theme if configured
    // 2. Move private icons to binary resource and load it
    //
    loadIcons();
    TrayIcon = new QSystemTrayIcon(this);

    QString tmp;
    QIcon status_icon;
    QString status;
    bool is_disconnected = false;

    for(short i=0; i<NUM_SEPARATORS; i++)
    {
      SeparatorActions[i] = new QAction(this);
      SeparatorActions[i]->setSeparator(true);
    }

    QuitAction = new QAction(tr("&Quit"), this);
    QuitAction->setIcon(IconQuit);
    connect(QuitAction, &QAction::triggered, this, &NetworkTray::slotQuit);

    ConfigAction  = new QAction(tr("&Configure") + " " + IfName, this);
    ConfigAction->setIcon(IconConfigure);
    connect(ConfigAction, &QAction::triggered, this, &NetworkTray::openConfigDlg);

    auto if_status = nmdStatus->getIfMedia(device);
    auto is_up_and_running = nmdStatus->isUpAndRunning(device);
    qDebug() << "Interface status: " << if_status.first << " " << if_status.second << " UP? " << is_up_and_running;
    if(if_status.first == "NO_CARRIER")
    {
        is_disconnected = true;
    }

    if(device.startsWith(IF_WIFI_PREFIX))
    {
        IsWireless = true;
        //connect(nmdStatus, SIGNAL( UpdatedWpaNetworkList(QSharedPointer<QVector<QJsonObject>>) ), this, SLOT( slotFinishRefreshSSIDList(QSharedPointer<QVector<QJsonObject>>) ), Qt::QueuedConnection );
        connect(nmdStatus, &NMDaemonCheckStatus::UpdatedWpaNetworkList, this, &NetworkTray::slotFinishRefreshSSIDList, Qt::QueuedConnection);
        if(!is_disconnected)
        {
            nmdStatus->UpdateWpaNetworkList(IfName, false);
        }
    }

    if(IsWireless)
    {
        ConfigWlanAction  = new QAction(tr("&Configure") + " Wi-Fi", this);
        ConfigWlanAction->setIcon(IconConfigure);
        connect(ConfigWlanAction, &QAction::triggered, this, &NetworkTray::openWlanConfigDlg);

        ResetAction  = new QAction(tr("&Reset Status"), this);
        ResetAction->setIcon(IconReset);
        connect(ResetAction, &QAction::triggered, this, &NetworkTray::resetWpaSupplicant);

        ScanAction  = new QAction(tr("&Scan Wifi"), this);
        ScanAction->setIcon(IconScan);
        connect(ScanAction, &QAction::triggered, this, &NetworkTray::scanWifi);

        SaveAction = new QAction(tr("Save"), this);
        SaveAction->setIcon(IconSave);
        connect(SaveAction, &QAction::triggered, this, &NetworkTray::slotSave);
    }

    TrayIconMenu = new QMenu(this);
    TrayIconMenu->addAction(ConfigAction);
    if(IsWireless)
    {
        TrayIconMenu->addAction(ConfigWlanAction);
        TrayIconMenu->addAction(ResetAction);
        TrayIconMenu->addAction(ScanAction);
    }
    TrayIconMenu->addAction(SeparatorActions[0]);

  if(IsWireless)
  {
    TrayIcon->setIcon(IconWifiDisconnect);
    QPair<QString,int> wifi_status = nmdStatus->GetLastIfWifiNetwork(device);
    if(!wifi_status.first.isEmpty())
    {
        LastWifiNetwork = wifi_status.first;
        LastWifiPower = wifi_status.second;
        status = getWifiStatusLine(wifi_status, true);
        StatusAction  = new QAction(status, this);
        if(wifi_status.second>0)
        {
            TrayIcon->setIcon(getWifiIcon(wifi_status.second));
            StatusAction->setIcon(getWifiIcon(wifi_status.second));
        }
    }
    else
    {
        status = ">>> " + tr("disconnected") + " <<<";
        StatusAction  = new QAction(status, this);
    }
    connect(StatusAction, &QAction::triggered, this, &NetworkTray::slotShowIfStatus);
    TrayIconMenu->addAction(StatusAction);

    TrayIconMenu->addAction(SeparatorActions[1]);
    QVector<QPair<QString,int>> wifi_networks = nmdStatus->GetLastNetsWifiPower(device);
    foreach(const auto &net, wifi_networks)
    {
        if( !wifi_status.first.isEmpty() && (net.first == wifi_status.first) )
            continue;
        status = getWifiStatusLine(net, false);
        connect_action = new QAction(status, this);
        connect_action->setData(net.first);
        if(net.second>0)
        {
            connect_action->setIcon(getWifiIcon(net.second));
        }
        connect(connect_action, &QAction::triggered, this, &NetworkTray::slotConnect);
        TrayIconMenu->addAction(connect_action);
        ConnectActions.append(connect_action);
    }
  }
  else
  {
      if(is_up_and_running)
      {
        TrayIcon->setIcon(IconWiredConnect);
      }
      else
      {
        TrayIcon->setIcon(IconWiredDisconnect);
      }
    StatusAction  = new QAction(IfName, this);
    StatusAction->setIcon(IconWiredConnect);
    connect(StatusAction, &QAction::triggered, this, &NetworkTray::slotShowIfStatus);
    TrayIconMenu->addAction(StatusAction);
  }

  TrayIconMenu->addAction(SeparatorActions[2]);
  TrayIconMenu->addAction(QuitAction);
  TrayIcon->setContextMenu(TrayIconMenu);
  TrayIcon->show();
  connect(nmdStatus, &NMDaemonCheckStatus::wifiIfListUpdated, this, &NetworkTray::UpdateStatus);
  connect(nmdStatus, &NMDaemonCheckStatus::ifStatusUpdated, this, &NetworkTray::UpdateStatus);
  connect(nmdStatus, &NMDaemonCheckStatus::wifiNetStatusUpdated, this, &NetworkTray::UpdateStatus);
  connect(nmdStatus, &NMDaemonCheckStatus::wifiIfStatusUpdated, this, &NetworkTray::UpdateStatus);
  connect(nmdStatus, &NMDaemonCheckStatus::dataError, this, &NetworkTray::slotShowError);
  connect(TrayIconMenu, &QMenu::aboutToShow, this, &NetworkTray::setActiveScanTimeout);
  connect(TrayIconMenu, &QMenu::aboutToHide, this, &NetworkTray::setIdleScanTimeout);
  LastUpdateTime = QDateTime::currentDateTime();
}

QString NetworkTray::getWifiStatusLine(QPair<QString,int> wifi_status, bool connected)
{
    QString ret_status;
    QString prefix;
    QString suffix;

    if(connected)
    {
        prefix = ">>> ";
        suffix = " <<<";
    }

    if(wifi_status.second>0)
    {
        ret_status = prefix + wifi_status.first + " (" + QString(std::to_string(wifi_status.second).c_str()) + "%)" + suffix;
    }
    else
    {
        ret_status = prefix + wifi_status.first + suffix;
    }
    return ret_status;
}

void NetworkTray::slotConnect()
{
    if(numWifiConnectRetries>0)
        return;
    QString ssid = (((QAction*)sender())->data()).toString();
    qDebug() << "slotConnect " << ssid;
    if(ssid.isEmpty()) {
        qDebug() << "slotConnect: empty ssid received";
        return;
    }
    if(WPAConfiguredNetworks == nullptr) {
        qDebug() << "slotConnect: No configured networks";
        return;
    }
    if(isNetworkConfigured(ssid)) {
        numWifiConnectRetries = 0;
        connectWifiNetwork(ssid);
    } else {
        qDebug() << "slotConnect: Add network...";
        dialogNetKey.reset(new netKey());
        dialogNetKey->setSSID(ssid);
        dialogNetKey->showKeyType(true);
        connect(dialogNetKey.data(), &netKey::saved, this, &NetworkTray::slotAddNetworkAndConnect);
        connect(dialogNetKey.data(), &netKey::cancel, nmdStatus, &NMDaemonCheckStatus::SlotStartMonitoring);
        dialogNetKey->exec();
    }
}

void NetworkTray::connectWifiNetwork(QString ssid)
{
    if(ssid.isEmpty()) {
        qDebug() << "connectWifiNetwork: empty ssid";
        return;
    }
    if(numWifiConnectRetries>WIFI_CONNECT_MAX_RETRIES)
    {
        numWifiConnectRetries = 0;
        return;
    }
    if(numWifiConnectRetries>0)
        qDebug() << "Retrying connect to ssid " << ssid << " for the " << numWifiConnectRetries << "nd time";
    nmdStatus->StopMonitoring();
    connect(nmdStatus, SIGNAL(successWifiConnect(QString)), this, SLOT(slotWifiConnectSuccess(QString)));
    connect(nmdStatus, SIGNAL(errorWifiConnect(QString, QString)), this, SLOT(slotWifiConnectError(QString, QString)));
    // W7 (minimal part, moved forward to phase 2): on a transport error no
    // success/error signal is emitted, so nobody restarted monitoring. Since
    // phase 2 the status updates no longer restart the timer by themselves, so
    // this has to be explicit. StartMonitoring() does nothing if it already runs.
    if(!nmdStatus->ConnectWifiNetwork(IfName, ssid))
        nmdStatus->StartMonitoring();
}

void NetworkTray::slotWifiConnectError(QString ssid, QString result)
{
    if(result.toStdString() == JSON_DATA_ERR_NOT_AVAILABLE)
    {
        // TODO: Add translations
        QMessageBox::information(this, QString(JSON_DATA_ERR_NOT_AVAILABLE.c_str()), "The requested network " + ssid + " is not available");
        nmdStatus->StartMonitoring();
    }
    else if( (result.toStdString() == JSON_PARAM_ERR) ||
             (result.toStdString() == JSON_DATA_ERR_AUTH_FAILED) )
    {
        dialogNetKey.reset(new netKey());
        //Insert the SSID into the dialog
        dialogNetKey->setSSID(ssid);
        dialogNetKey->showKeyType(true);
        connect(dialogNetKey.data(), SIGNAL( saved(QString,QString,bool,QString) ), this, SLOT( slotUpdatePskAndConnect(QString,QString,bool,QString) ) );
        connect(dialogNetKey.data(), SIGNAL( cancel() ), nmdStatus, SLOT( SlotStartMonitoring() ) );
        //Activate the dialog
        dialogNetKey->exec();
        // M6 (minimal): closing the dialog with the window button emits
        // neither saved() nor cancel(); make sure monitoring runs again
        nmdStatus->StartMonitoring();
    }
    else if( result.toStdString() == JSON_PARAM_NOTFOUND )
    {
        dialogNetKey.reset(new netKey());
        //Insert the SSID into the dialog
        dialogNetKey->setSSID(ssid);
        dialogNetKey->showKeyType(true);
        connect(dialogNetKey.data(), SIGNAL( saved(QString,QString,bool,QString) ), this, SLOT( slotAddNetworkAndConnect(QString,QString,bool,QString) ) );
        connect(dialogNetKey.data(), SIGNAL( cancel() ), nmdStatus, SLOT( SlotStartMonitoring() ) );
        //Activate the dialog
        dialogNetKey->exec();
        // M6 (minimal): see above
        nmdStatus->StartMonitoring();
    }
    else if( result.toStdString() == JSON_DATA_ERR_DRV_REQ_FAILED )
    {
        nmdStatus->StartMonitoring();
        QTimer::singleShot(WIFI_CONNECT_RETRY_MSEC, this, [=]() { connectWifiNetwork(ssid); } );
    }
    else
    {
        // W7 (minimal): any other result - nmdaemon's new TIMEOUT and NETID
        // MISMATCH, BUSY, ... - used to leave monitoring stopped for good.
        // Proper handling of these results is phase 4 (W1).
        qDebug() << "slotWifiConnectError: connect to " << ssid << " failed with " << result;
        nmdStatus->StartMonitoring();
    }
}

void NetworkTray::slotWifiConnectSuccess(QString)
{
    disconnect(nmdStatus, SIGNAL(successWifiConnect(QString)), this, SLOT(slotWifiConnectSuccess(QString)));
    nmdStatus->UpdateStatus();
    nmdStatus->StartMonitoring();
}

void NetworkTray::slotUpdatePskAndConnect(QString key, QString ssid, bool hexkey, QString security)
{
    if(ssid.isEmpty() || key.isEmpty()) {
        qDebug() << "slotUpdatePskAndConnect: empty ssid or key";
        return;
    }
    nmdStatus->StopMonitoring();
    //if(nmdStatus->UpdatePsk(IfName, ssid, key, hexkey))
    if(nmdStatus->UpdatePskAndSave(IfName, ssid, key, hexkey))
    {
        connectWifiNetwork(ssid);
    }
    else
    {
        qDebug() << "slotUpdatePskAndConnect: error updating PSK for network " << ssid;
    }
    nmdStatus->StartMonitoring();
}

void NetworkTray::slotAddNetworkAndConnect(QString key, QString ssid, bool hexkey)
{
    if(ssid.isEmpty() || key.isEmpty()) {
        qDebug() << "slotAddNetworkAndConnect: empty ssid or key";
        return;
    }
    nmdStatus->StopMonitoring();
    connect(nmdStatus, &NMDaemonClient::successWifiNetAdd, this, &NetworkTray::slotWifiConnectNetwork);
    connect(nmdStatus, &NMDaemonClient::errorWifiNetAdd, this, &NetworkTray::slotWifiAddError);
    if(!nmdStatus->AddNetwork(IfName, ssid, key, hexkey))
    {
        qDebug() << "slotAddNetworkAndConnect: error adding network " << ssid;
        nmdStatus->StartMonitoring();
    }
}

void NetworkTray::slotWifiConnectNetwork(QString ssid, int netid)
{
    connectWifiNetwork(ssid);
}

void NetworkTray::slotWifiEnableError(QString ssid, QString result)
{
    qDebug() << "Error enabling network " << ssid;
    QMessageBox::information(this, QString("ERROR"), QString("Cannot enable network ") + ssid);
    nmdStatus->StartMonitoring();
}

void NetworkTray::slotWifiAddError(QString ssid, QString result)
{
    qDebug() << "Error adding network " << ssid;
    QMessageBox::information(this, QString("ERROR"), QString("Cannot add network ") + ssid);
    nmdStatus->StartMonitoring();
}

void NetworkTray::UpdateStatus()
{
    QAction* new_action = nullptr;
    QString status;
    QIcon void_icon;
    bool found = false;
    QString strnet;
    char *ch = nullptr;

    if( (QDateTime::currentDateTime().toSecsSinceEpoch()-LastUpdateTime.toSecsSinceEpoch())*1000 < UPDATE_MSEC/2)
        return;

    if(IsWireless)
    {
        // Update connected network menu item and tray icon
        QPair<QString,int> wifi_status = nmdStatus->GetLastIfWifiNetwork(IfName);
        //getIfMedia(IfName) if the status is not "Associated" - we should not consider this network as connected to
        if(!wifi_status.first.isEmpty())
        {
            if( (wifi_status.first != LastWifiNetwork) || (wifi_status.second != LastWifiPower) )
            // We need to change tray icon and menu item with current wi-fi network
            {
                status = getWifiStatusLine(wifi_status, true);
                StatusAction->setText(status);
                LastWifiNetwork = wifi_status.first;
                if(wifi_status.second>0)
                {
                    StatusAction->setIcon(getWifiIcon(wifi_status.second));
                    LastWifiPower = wifi_status.second;
                }
                else
                {
                    StatusAction->setIcon(void_icon);
                    LastWifiPower = 0;
                }
                TrayIcon->setIcon(getWifiIcon(wifi_status.second));
            }
        }
        else
        {
            status = ">>> " + tr("disconnected") + " <<<";
            StatusAction->setText(status);
            StatusAction->setIcon(void_icon);
            TrayIcon->setIcon(getWifiIcon(0));
            LastWifiPower = 0;
            LastWifiNetwork = "";
        }
        // Update network list
        QVector<QPair<QString,int>> wifi_networks = nmdStatus->GetLastNetsWifiPower(IfName);
        // First outer cycle - by networks
        foreach(const auto &net, wifi_networks)
        {
            //if(wifi_status.first.isEmpty())
            //    continue;
            if(net.first == wifi_status.first)
                continue;
            found = false;
            QMutableVectorIterator<QAction*> actions(ConnectActions);
            // First inner cycle - by actions
            while (actions.hasNext())
            {
                auto action = actions.next();
                auto net_action = action->text().split(" ").at(0);
                if(net.first == net_action)
                {
                    found = true;
                    if(getWifiStatusLine(net, false) != action->text())
                    {
                        action->setText(getWifiStatusLine(net, false));
                        TrayIconMenu->update();
                    }
                    break;
                }
            }
            if( (!found) && (net.first != wifi_status.first) )
            // Action not found for this network, we need to create it, add to ConnectActions list and insert into TrayIconMenu
            {
                new_action = new QAction(getWifiStatusLine(net, false), this);
                new_action->setData(net.first);
                if(net.second>0)
                    new_action->setIcon(getWifiIcon(net.second));
                connect(new_action, &QAction::triggered, this, &NetworkTray::slotConnect);
                TrayIconMenu->insertAction(SeparatorActions[2], new_action);
                ConnectActions.append(new_action);
                TrayIconMenu->update();
            }
        }
        // Second outer cycle - by actions
        for(int i=0; i<ConnectActions.length(); i++)
        {
            QAction* action = ConnectActions[i];
            if(action == nullptr)
                continue;
            if(action->text().isEmpty())
                continue;
            strnet = action->text().split(" ").at(0);
            if(strnet.isEmpty())
                continue;
            found = false;
            // Second inner cycle - by networks
            foreach(const auto &net, wifi_networks)
            {
                if(net.first == wifi_status.first)
                    continue;
                if(net.first == strnet)
                {
                    found = true;
                    break;
                }
            }
            if(!found)
            // Network not found, we need to remove the action from TrayIconMenu and from ConnectActions list
            {
                TrayIconMenu->removeAction(action);
                ConnectActions.removeOne(action);
            }
        }
    }
    else
    // Update wire connection status
    {
        auto is_up_and_running = nmdStatus->isUpAndRunning(IfName);
        if(is_up_and_running)
        {
            TrayIcon->setIcon(IconWiredConnect);
        }
        else
        {
            TrayIcon->setIcon(IconWiredDisconnect);
        }
    }
    LastUpdateTime = QDateTime::currentDateTime();
}

void NetworkTray::slotShowIfStatus()
{
    QString status = nmdStatus->GetLastIfStatusString(IfName);
    QMessageBox::information(this, IfName+" "+tr("Status"), status);
}

void NetworkTray::slotShowError(QString source, QString message)  // C6: same order as NMDaemonClient::dataError(source, message)
{
    QMessageBox::critical(this, "Error from "+source, message);
}

QIcon NetworkTray::getWifiIcon(int power)
{
    if(power<25)
        return IconWifiDisconnect;
    else if(power<40)
        return IconWifiConnect25;
    else if(power<70)
        return IconWifiConnect50;
    else if(power<90)
        return IconWifiConnect75;
    else
        return IconWifiConnect;
}

void  NetworkTray::checkIfStatus() {
    nmdStatus->UpdateStatusJails();
    nmdStatus->UpdateStatusInterfaces();
    if(IsWireless)
    {
        nmdStatus->StopMonitoring();
        nmdStatus->UpdateStatusWifi();
        nmdStatus->StartMonitoring();
    }
}

void  NetworkTray::openConfigDlg() {
        if(EthConfig!=nullptr)
            delete EthConfig;   // TODO: What if we open multiple EthConfig dialogs??
        EthConfig = new ethernetconfig();
        EthConfig->setDevice(IfName);
        EthConfig->setWindowTitle(IfName + " " + "configuration");
        EthConfig->setIsMain(false);
        EthConfig->programInit();
        //connect(new_action, &QAction::triggered, this, &NetworkTray::slotConnect);
        connect(EthConfig, &ethernetconfig::configUpdated, this, &NetworkTray::checkIfStatus);
        EthConfig->show();
}

void  NetworkTray::openWlanConfigDlg() {
        if(WlanConfig!=nullptr)
            delete WlanConfig;   // TODO: What if we open multiple WlanConfig dialogs??
        WlanConfig = new wificonfigwidgetbase();
        WlanConfig->setIsMain(false);
        WlanConfig->setWindowTitle("WLAN " + IfName + " " + "configuration");
//        WlanConfig->programInit();
        WlanConfig->show();
        WlanConfig->setDevice(IfName);
}

void NetworkTray::resetWpaSupplicant() {
    nmdStatus->StopMonitoring();
    nmdStatus->ResetWpa(IfName);
    nmdStatus->StartMonitoring();
}

void NetworkTray::scanWifi()
{
    nmdStatus->StopMonitoring();
    nmdStatus->UpdateStatus();
    nmdStatus->StartMonitoring();
}

void NetworkTray::setIdleScanTimeout()
{
    nmdStatus->SetInterval(IDLE_REFRESH_TIME_MSEC);
}

void NetworkTray::setActiveScanTimeout()
{
    nmdStatus->StopMonitoring();
    nmdStatus->UpdateStatus();
    nmdStatus->SetInterval(ACTIVE_REFRESH_TIME_MSEC);
    nmdStatus->StartMonitoring();
}

// Load all the icons we'll be using
void NetworkTray::loadIcons() {
#ifdef USE_SVG
    IconWiredConnect.addFile(PROGPATH + "/pics/scalable/nm-adhoc.svg");
    IconWiredDisconnect.addFile( PROGPATH + "/pics/scalable/nm-no-connection.svg");
    IconWifiConnect.addFile( PROGPATH + "/pics/scalable/nm-signal-100.svg");
    IconWifiDisconnect.addFile( PROGPATH + "/pics/scalable/nm-signal-00.svg");
    IconWifiConnect25.addFile( PROGPATH + "/pics/scalable/nm-signal-25.svg");
    IconWifiConnect50.addFile( PROGPATH + "/pics/scalable/nm-signal-50.svg");
    IconWifiConnect75.addFile( PROGPATH + "/pics/scalable/nm-signal-75.svg");
    IconLocked.addFile(":icons/lock/pics/object-locked.png");
    IconUnlocked.addFile(":icons/lock/pics/object-unlocked.png");
#else
    IconWiredConnect.addFile(":icons/eth/pics/64x64/nm-eth-connected.png");
    IconWiredDisconnect.addFile(":icons/eth/pics/64x64/nm-eth-disconnected.png");
    /*
    IconWifiConnect.addFile(":icons/wifi/pics/64x64/nm-signal-100.png");
    IconWifiDisconnect.addFile(":icons/wifi/pics/64x64/nm-signal-00.png");
    IconWifiConnect25.addFile(":icons/wifi/pics/64x64/nm-signal-25.png");
    IconWifiConnect50.addFile(":icons/wifi/pics/64x64/nm-signal-50.png");
    IconWifiConnect75.addFile(":icons/wifi/pics/64x64/nm-signal-75.png");
    */
/*
    IconWiredConnect.addFile(PROGPATH + "/pics/64x64/nm-adhoc.png");
    IconWiredDisconnect.addFile( PROGPATH + "/pics/64x64/nm-no-connection.png");
    IconWifiConnect.addFile( PROGPATH + "/pics/64x64/nm-signal-100.png");
    IconWifiDisconnect.addFile( PROGPATH + "/pics/64x64/nm-signal-00.png");
    IconWifiConnect25.addFile( PROGPATH + "/pics/64x64/nm-signal-25.png");
    IconWifiConnect50.addFile( PROGPATH + "/pics/64x64/nm-signal-50.png");
    IconWifiConnect75.addFile( PROGPATH + "/pics/64x64/nm-signal-75.png");

    IconWiredConnect.addFile(PROGPATH + "/pics/24x24/nm-adhoc.png");
    IconWiredDisconnect.addFile( PROGPATH + "/pics/24x24/nm-no-connection.png");
    IconWifiConnect.addFile( PROGPATH + "/pics/24x24/nm-signal-100.png");
    IconWifiDisconnect.addFile( PROGPATH + "/pics/24x24/nm-signal-00.png");
    IconWifiConnect25.addFile( PROGPATH + "/pics/24x24/nm-signal-25.png");
    IconWifiConnect50.addFile( PROGPATH + "/pics/24x24/nm-signal-50.png");
    IconWifiConnect75.addFile( PROGPATH + "/pics/24x24/nm-signal-75.png");
*/
    IconLocked.addFile(":icons/lock/pics/object-locked.png");
    IconUnlocked.addFile(":icons/lock/pics/object-unlocked.png");
#endif
    IconConfigure = QIcon::fromTheme("cm_options");
    IconQuit = QIcon::fromTheme("application-exit");
    IconReset = QIcon::fromTheme("button_cancel");
    IconScan = QIcon::fromTheme("cm_refresh");
    IconSave = QIcon::fromTheme("filesave");

    IconWifiConnect = QIcon::fromTheme("nm-signal-100");
    IconWifiDisconnect = QIcon::fromTheme("nm-signal-00");
    IconWifiConnect25 = QIcon::fromTheme("nm-signal-25");
    IconWifiConnect50 = QIcon::fromTheme("nm-signal-50");
    IconWifiConnect75 = QIcon::fromTheme("nm-signal-75");
}

void NetworkTray::slotQuit() {
   exit(0);
}

bool NetworkTray::isNetworkConfigured(QString ssid) {
    auto networks = *WPAConfiguredNetworks;
    foreach (const auto &net, networks)
    {
        QString configured_ssid = net.value(QString::fromStdString(JSON_PARAM_SSID).toLower()).toString();
        if(ssid == configured_ssid) {
            return true;
        }
    }
    return false;
}

/*
void NetworkTray::slotGetNetKey(QAction* act){
  //Get the small SSID from the action
  QString smSSID = act->objectName();
  //trim the small ssid to remove any dots at the end
  smSSID = smSSID.section(".",0,0,QString::SectionSkipEmpty);

  //get the full SSID string
  QString dat = trueos::Utils::runShellCommandSearch("ifconfig -v "+DEVICE->device()+" list scan",smSSID);
  QStringList wdat = NetworkInterface::parseWifiScanLine(dat,true);
  QString SSID = wdat[0];

  //Now forward this SSID connection over to the root-permissioned utility
  qDebug() << "Launch pc-wificonfig to open SSID:" << SSID;
  //QProcess::startDetached("sudo pc-wificonfig --connect-ssid \""+SSID+"\" \""+DEVICE->device()+"\"");
}
*/

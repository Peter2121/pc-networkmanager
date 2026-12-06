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
#include <QApplication>
#include <QHash>
#include <algorithm>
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
     // M3: an unused ethernetconfig (with its own NMDaemonCheckStatus) used to
     // be created here for every tray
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
    // Icons: from the icon theme if it has them, else our own (resources)
    loadIcons();
    TrayIcon = new QSystemTrayIcon(this);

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

    // Status entry; its text and icon, the tray icon, the tooltip and the
    // network entries are all set by UpdateStatus()
    StatusAction = new QAction(IfName, this);
    connect(StatusAction, &QAction::triggered, this, &NetworkTray::slotShowIfStatus);
    TrayIconMenu->addAction(StatusAction);
    if(IsWireless)
        TrayIconMenu->addAction(SeparatorActions[1]);  // network entries go between [1] and [2]
    TrayIconMenu->addAction(SeparatorActions[2]);
    TrayIconMenu->addAction(QuitAction);
    TrayIcon->setContextMenu(TrayIconMenu);
    // S1: one notification per complete refresh (wifiIfListUpdated and
    // wifiIfStatusUpdated were connected here, but are never emitted)
    connect(nmdStatus, &NMDaemonCheckStatus::statusUpdated, this, &NetworkTray::UpdateStatus);
    connect(nmdStatus, &NMDaemonCheckStatus::dataError, this, &NetworkTray::slotShowError);
    connect(TrayIconMenu, &QMenu::aboutToShow, this, &NetworkTray::setActiveScanTimeout);
    connect(TrayIconMenu, &QMenu::aboutToHide, this, &NetworkTray::setIdleScanTimeout);
    // Initial state, from the status main() fetched before creating the trays
    UpdateStatus();
    TrayIcon->show();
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
    // S4: just refreshed - start only the timer (was a second full refresh)
    nmdStatus->StartMonitoring(false);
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
    // S1: connected to NMDaemonCheckStatus::statusUpdated(), emitted once per
    // complete refresh (and after ScanWifi), so the saved status is complete
    // and consistent here. The old 2.5 s throttle dropped exactly the update
    // that carried the Wi-Fi data, so the tray lagged a whole refresh cycle.
    if(IsWireless)
        UpdateWifiStatus();
    else
        UpdateWiredStatus();
}

void NetworkTray::UpdateWifiStatus()
{
    const QPair<QString,int> wifi_status = nmdStatus->GetLastIfWifiNetwork(IfName);
    const QString ip4 = getIPv4Address();
    QString tooltip;
    if(!wifi_status.first.isEmpty())
    {
        int power = wifi_status.second;
        // S5: 0 means connected but the strength is unknown (the AP is not in
        // the last scan results). Keep the last known strength of the same
        // network instead of showing the weakest-signal icon.
        if( (power <= 0) && (wifi_status.first == LastWifiNetwork) )
            power = LastWifiPower;
        LastWifiNetwork = wifi_status.first;
        LastWifiPower = power;
        // Strength still unknown (e.g. right after start): a medium "connected" icon
        const QIcon icon = (power > 0) ? getWifiIcon(power) : IconWifiConnect50;
        StatusAction->setText(getWifiStatusLine(QPair<QString,int>(wifi_status.first, power), true));
        StatusAction->setIcon(icon);
        TrayIcon->setIcon(icon);
        tooltip = IfName + ": " + wifi_status.first;
        if(power > 0)
            tooltip += " (" + QString::number(power) + "%)";
    }
    else
    {
        LastWifiNetwork.clear();
        LastWifiPower = 0;
        const QString state = nmdStatus->isUp(IfName) ? tr("disconnected") : tr("disabled");
        StatusAction->setText(">>> " + state + " <<<");
        // S5: own "no connection" icon - it used to be the same icon as a very
        // weak signal (nm-signal-00)
        StatusAction->setIcon(IconWifiNoConnection);
        TrayIcon->setIcon(IconWifiNoConnection);
        tooltip = IfName + ": " + state;
    }
    if(!ip4.isEmpty())
        tooltip += "\n" + ip4;
    TrayIcon->setToolTip(tooltip);
    UpdateNetworkList(wifi_status.first);
}

void NetworkTray::UpdateWiredStatus()
{
    // Link state from the media status (cable plugged in), not only the UP and
    // RUNNING flags: RUNNING stays set with the cable unplugged
    const bool connected = nmdStatus->isUpAndRunning(IfName) &&
                           (nmdStatus->getIfMedia(IfName).first != "NO_CARRIER");
    const QString state = connected ? tr("connected") :
                          (nmdStatus->isUp(IfName) ? tr("disconnected") : tr("disabled"));
    const QIcon icon = connected ? IconWiredConnect : IconWiredDisconnect;
    TrayIcon->setIcon(icon);
    StatusAction->setIcon(icon);    // S5: was always the "connected" icon
    StatusAction->setText(IfName + " (" + state + ")");
    QString tooltip = IfName + ": " + state;
    const QString ip4 = getIPv4Address();
    if(!ip4.isEmpty())
        tooltip += "\n" + ip4;
    TrayIcon->setToolTip(tooltip);
}

void NetworkTray::UpdateNetworkList(const QString& connected_ssid)
{
    // S6: one menu entry per SSID - several access points or bands of the same
    // network are merged, keeping the strongest signal - sorted by signal.
    // Entries are identified by the SSID stored in data(); the old code used
    // the first word of the text, so SSIDs with spaces never appeared and
    // duplicate SSIDs made one entry flicker between their values.
    QVector<QPair<QString,int>> networks;
    QHash<QString,int> index;
    for(const auto &net : nmdStatus->GetLastNetsWifiPower(IfName))
    {
        if(net.first.isEmpty() || (net.first == connected_ssid))
            continue;
        auto it = index.constFind(net.first);
        if(it == index.constEnd())
        {
            index.insert(net.first, networks.size());
            networks.append(net);
        }
        else
            networks[it.value()].second = qMax(networks[it.value()].second, net.second);
    }
    std::stable_sort(networks.begin(), networks.end(),
                     [](const QPair<QString,int>& a, const QPair<QString,int>& b)
                     { return (a.second != b.second) ? (a.second > b.second) : (a.first < b.first); });

    // Entries of networks that are gone (or now connected) - removed and deleted
    // (the old code never deleted them)
    for(QAction* action : QVector<QAction*>(ConnectActions))
    {
        if(!index.contains(action->data().toString()))
        {
            TrayIconMenu->removeAction(action);
            ConnectActions.removeOne(action);
            action->deleteLater();
        }
    }

    // Update the existing entries, create the missing ones
    QVector<QAction*> ordered;
    for(const auto &net : networks)
    {
        QAction* action = nullptr;
        for(QAction* a : ConnectActions)
        {
            if(a->data().toString() == net.first)
            {
                action = a;
                break;
            }
        }
        if(action == nullptr)
        {
            action = new QAction(this);
            action->setData(net.first);
            connect(action, &QAction::triggered, this, &NetworkTray::slotConnect);
            ConnectActions.append(action);
        }
        action->setText(getWifiStatusLine(net, false));
        action->setIcon( (net.second > 0) ? getWifiIcon(net.second) : QIcon() );
        ordered.append(action);
    }

    // Put them in order between SeparatorActions[1] and [2]; only touch the
    // menu when the order changed (it may be open right now)
    QVector<QAction*> in_menu;
    for(QAction* a : TrayIconMenu->actions())
    {
        if(ordered.contains(a))
            in_menu.append(a);
    }
    if(in_menu != ordered)
    {
        for(QAction* a : ordered)
            TrayIconMenu->removeAction(a);
        for(QAction* a : ordered)
            TrayIconMenu->insertAction(SeparatorActions[2], a);
    }
    ConnectActions = ordered;
}

QString NetworkTray::getIPv4Address() const
{
    // Primary IPv4 address of this interface from the last IF_LIST (for the
    // tooltip); the first IPv4 address if none is marked primary
    QString first_addr;
    for(const auto &v : nmdStatus->getLastIfStatus())
    {
        const QJsonObject ifo = v.toObject();
        if(ifo.value(QString::fromStdString(JSON_PARAM_IF_NAME)).toString() != IfName)
            continue;
        for(const auto &a : ifo.value(QString::fromStdString(JSON_PARAM_ADDRESSES)).toArray())
        {
            const QJsonObject ao = a.toObject();
            const QString type = ao.value(QString::fromStdString(JSON_PARAM_ADDR_TYPE)).toString();
            const QString addr = ao.value(type).toObject().value(QString::fromStdString(JSON_PARAM_IPV4_ADDR)).toString();
            if(addr.isEmpty())
                continue;
            if(ao.value(QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)).toBool())
                return addr;
            if(first_addr.isEmpty())
                first_addr = addr;
        }
    }
    return first_addr;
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
        return IconWifiConnect00;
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
    // M5/S4: one full refresh after the interface configuration changed. It
    // used to refresh interfaces, jails and Wi-Fi one by one and then call
    // StartMonitoring(), which refreshed everything a second time.
    nmdStatus->UpdateStatus();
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
    // N2: explicit user request - always an active scan (the periodic refresh
    // mostly reads the cache while associated). Note: on an associated
    // interface wpa_supplicant may roam to another AP afterwards (N3).
    nmdStatus->ScanWifi(IfName);
}

void NetworkTray::setIdleScanTimeout()
{
    nmdStatus->SetInterval(IDLE_REFRESH_TIME_MSEC);
}

void NetworkTray::setActiveScanTimeout()
{
    nmdStatus->SetInterval(ACTIVE_REFRESH_TIME_MSEC);
    // S4: the menu opens at once with the current state; the refresh runs
    // afterwards from the event loop and updates the open menu through
    // statusUpdated(). This used to be StopMonitoring + a blocking
    // UpdateStatus + StartMonitoring (= a second refresh) before the menu could
    // appear.
    // N2: opening the menu also counts as a user request for a fresh network
    // list - skipped if the last active scan is recent, so opening the menu
    // several times in a row doesn't scan (and possibly roam, N3) each time.
    QTimer::singleShot(0, this, [this]() {
        nmdStatus->UpdateStatus();
        if(IsWireless)
            nmdStatus->ScanWifi(IfName, MENU_SCAN_MAX_AGE_MSEC);
    });
}

// Load all the icons we'll be using
void NetworkTray::loadIcons() {
#ifdef USE_SVG
    IconWiredConnect.addFile(PROGPATH + "/pics/scalable/nm-adhoc.svg");
    IconWiredDisconnect.addFile( PROGPATH + "/pics/scalable/nm-no-connection.svg");
    IconWifiConnect.addFile( PROGPATH + "/pics/scalable/nm-signal-100.svg");
    IconWifiConnect00.addFile( PROGPATH + "/pics/scalable/nm-signal-00.svg");
    IconWifiConnect25.addFile( PROGPATH + "/pics/scalable/nm-signal-25.svg");
    IconWifiConnect50.addFile( PROGPATH + "/pics/scalable/nm-signal-50.svg");
    IconWifiConnect75.addFile( PROGPATH + "/pics/scalable/nm-signal-75.svg");
    IconLocked.addFile(":icons/lock/pics/object-locked.png");
    IconUnlocked.addFile(":icons/lock/pics/object-unlocked.png");
#else
    IconWiredConnect.addFile(":icons/eth/pics/64x64/nm-eth-connected.png");
    IconWiredDisconnect.addFile(":icons/eth/pics/64x64/nm-eth-disconnected.png");
    IconLocked.addFile(":icons/lock/pics/object-locked.png");
    IconUnlocked.addFile(":icons/lock/pics/object-unlocked.png");
#endif
    IconConfigure = QIcon::fromTheme("cm_options");
    IconQuit = QIcon::fromTheme("application-exit");
    IconReset = QIcon::fromTheme("button_cancel");
    IconScan = QIcon::fromTheme("cm_refresh");
    IconSave = QIcon::fromTheme("filesave");

    // S5: the theme's icon if the theme has it, else our own from the
    // resources. These used to be theme-only, so with a theme lacking
    // nm-signal-* the icons were null and the tray showed nothing.
    IconWifiConnect = QIcon::fromTheme("nm-signal-100", QIcon(":icons/wifi/pics/64x64/nm-signal-100.png"));
    IconWifiConnect00 = QIcon::fromTheme("nm-signal-00", QIcon(":icons/wifi/pics/64x64/nm-signal-00.png"));
    IconWifiConnect25 = QIcon::fromTheme("nm-signal-25", QIcon(":icons/wifi/pics/64x64/nm-signal-25.png"));
    IconWifiConnect50 = QIcon::fromTheme("nm-signal-50", QIcon(":icons/wifi/pics/64x64/nm-signal-50.png"));
    IconWifiConnect75 = QIcon::fromTheme("nm-signal-75", QIcon(":icons/wifi/pics/64x64/nm-signal-75.png"));
    // S5: own icon for "not connected" (it was the same as a very weak signal)
    QIcon no_connection;
    no_connection.addFile(":icons/wifi/pics/24x24/nm-no-connection.png");
    no_connection.addFile(":icons/wifi/pics/256x256/nm-no-connection.png");
    IconWifiNoConnection = QIcon::fromTheme("nm-no-connection", no_connection);
}

void NetworkTray::slotQuit() {
   // M4: quit the event loop normally; exit(0) skipped all destructors
   qApp->quit();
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

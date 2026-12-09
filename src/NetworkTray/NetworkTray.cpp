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

NetworkTray::NetworkTray(NMDaemonCheckStatus* nmds) : QDialog()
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
     connectInProgress = false;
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
     pendingConnectTimer = new QTimer(this);
     pendingConnectTimer->setInterval(PENDING_CONNECT_POLL_MSEC);
     connect(pendingConnectTimer, &QTimer::timeout, this, &NetworkTray::pendingConnectPoll);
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

    // W5/S3: the configured networks are no longer loaded here (once, and
    // only if the wlan was associated at start-up); slotConnect reads them
    // when a network is clicked
    if(device.startsWith(IF_WIFI_PREFIX))
        IsWireless = true;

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
    // W8: dataError is shown once, by main.cpp - every tray used to show its own copy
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

// ---------------------------------------------------------------------------
// Wi-Fi connect flow (phase 4). Everything here is synchronous: the client
// calls return the interpreted result, so the tray no longer depends on the
// shared successWifiConnect/errorWifiConnect/successWifiNetAdd signals.
// That removes the connections piling up on every attempt (W2), the
// string-based connect to a non-existent slot (W4) and the results of one
// tray reaching another tray (W8).
// ---------------------------------------------------------------------------

void NetworkTray::beginWifiOperation()
{
    connectInProgress = true;
    nmdStatus->StopMonitoring();
}

void NetworkTray::endWifiOperation()
{
    // W7: called on every exit path (see the guards below) - monitoring
    // always runs again, and the refresh shows where wlan0 ended up
    connectInProgress = false;
    nmdStatus->StartMonitoring();
}

void NetworkTray::slotConnect()
{
    // W3/C3: one connect operation at a time. The old retry counter that was
    // meant to do this was never incremented.
    if(connectInProgress)
    {
        qDebug() << "slotConnect: a connect operation is already in progress, ignored";
        return;
    }
    QAction* action = qobject_cast<QAction*>(sender());
    const QString ssid = (action != nullptr) ? action->data().toString() : QString();
    qDebug() << "slotConnect " << ssid;
    if(ssid.isEmpty())
        return;
    // D16a: a new attempt replaces a previous one still in progress
    if(!pendingConnectSsid.isEmpty())
        endPendingConnect();

    beginWifiOperation();
    // A local class of a member function has the member function's access
    struct OperationEnd { NetworkTray* tray; ~OperationEnd() { tray->endWifiOperation(); } } operation_end{this};

    // W5/S3: the configured networks are read now. They used to be read once
    // at start-up (and not at all if wlan was not associated then), so a
    // network added later was added again on the next click.
    bool ok = false;
    const int netid = findConfiguredNetwork(ssid, &ok);
    if(!ok)
    {
        QMessageBox::warning(this, tr("Wi-Fi"), tr("Cannot read the configured networks from wpa_supplicant."));
        return;
    }
    if(netid >= 0)
    {
        connectToNetwork(ssid, netid);
        return;
    }

    // Not configured yet: add it, then connect
    const QString security = nmdStatus->GetLastWifiNetworkSecurity(IfName, ssid);
    QString key;
    // W6: an open network needs no key (it used to get the key dialog, which
    // refused an empty key, so open networks could not be added at all)
    if(security != NMDaemonClient::WIFI_SECURITY_OPEN)
    {
        if(!askNetworkKey(ssid, tr("Network key for %1").arg(ssid), &key))
            return;     // cancelled or closed
    }
    const int new_netid = nmdStatus->AddNetworkGetId(IfName, ssid, key, security);
    if(new_netid < 0)
    {
        QMessageBox::warning(this, tr("Wi-Fi"), tr("Could not add the network %1.").arg(ssid));
        return;
    }
    // W5: connect by the id WPA_ADD returned - by SSID, nmdaemon could pick an
    // older duplicate of the same SSID
    connectToNetwork(ssid, new_netid);
}

int NetworkTray::findConfiguredNetwork(const QString& ssid, bool* ok) const
{
    // Network id of ssid in wpa_supplicant's configuration, -1 if not there.
    // With duplicates, an enabled entry is preferred.
    int found = -1;
    for(const QJsonObject& net : nmdStatus->GetWpaNetworkList(IfName, ok))
    {
        if(net.value("ssid").toString() != ssid)
            continue;
        bool id_ok = false;
        const int id = net.value("network id").toString().toInt(&id_ok);
        if(!id_ok)
            continue;
        if(!net.value("flags").toString().contains("DISABLED"))
            return id;
        if(found < 0)
            found = id;
    }
    return found;
}

bool NetworkTray::isSecuredNetwork(const QString& ssid) const
{
    // Unknown security (not in the last scan): assume secured
    return nmdStatus->GetLastWifiNetworkSecurity(IfName, ssid) != NMDaemonClient::WIFI_SECURITY_OPEN;
}

bool NetworkTray::askNetworkKey(const QString& ssid, const QString& title, QString* key)
{
    // W2/W4/M6: a dialog per question, its signal connected once with a
    // function pointer, and the answer read after exec() returns - so closing
    // the window with the window button simply counts as cancel (it used to
    // emit neither saved() nor cancel(), and monitoring stayed stopped).
    netKey dialog;
    dialog.setWindowTitle(title);
    dialog.setSSID(ssid);
    // nmdaemon doesn't support hex keys; the key is a passphrase
    dialog.showKeyType(false);
    bool saved = false;
    connect(&dialog, &netKey::saved, this, [&](QString entered_key, QString, bool, QString) {
        *key = entered_key;
        saved = true;
    });
    dialog.exec();
    return saved && !key->isEmpty();
}

void NetworkTray::connectToNetwork(const QString& ssid, int netid)
{
    QJsonObject data;
    QString result = nmdStatus->ConnectWifiNetworkGetResult(IfName, ssid, netid, &data);

    // W1/D16a: nmdaemon reports a rejected key as AUTHENTICATION FAILED, as
    // soon as wpa_supplicant sees it (4-way handshake failed, or the network
    // temporarily disabled with reason=WRONG_KEY). Only then is the key asked
    // for again, once. TIMEOUT no longer means "probably a wrong key": a
    // connection still being searched for is CONNECTING now, and TIMEOUT only
    // comes after nmdaemon's interface reset.
    if( (result == QString::fromStdString(JSON_DATA_ERR_AUTH_FAILED)) &&
        isSecuredNetwork(ssid) )
    {
        QString key;
        if(!askNetworkKey(ssid, tr("Could not connect - enter the key for %1 again").arg(ssid), &key))
            return;     // the user cancelled: nothing more to report
        if(!nmdStatus->UpdatePskAndSave(IfName, netid, key, false))
        {
            QMessageBox::warning(this, tr("Wi-Fi"), tr("Could not save the new key for %1.").arg(ssid));
            return;
        }
        result = nmdStatus->ConnectWifiNetworkGetResult(IfName, ssid, netid, &data);
    }
    reportConnectResult(ssid, result, data);
}

void NetworkTray::reportConnectResult(const QString& ssid, const QString& result, const QJsonObject& data)
{
    // W1/N4: tell the user what happened (failures used to be written only to
    // the debug log). Success needs no message - the tray shows the network.
    if(result == QString::fromStdString(JSON_PARAM_SUCC))
        return;
    // D16a: not connected yet, but wpa_supplicant keeps trying - not an error.
    // The tray shows "connecting" and follows the status until it is
    // connected (or gives up showing it after PENDING_CONNECT_MAX_MSEC).
    if(result == QString::fromStdString(JSON_PARAM_CONNECTING))
    {
        startPendingConnect(ssid);
        return;
    }
    QString message;
    if(result == QString::fromStdString(JSON_DATA_ERR_NETID_MISMATCH))
    {
        const QString other = data.value("ssid").toString();
        message = tr("Could not connect to %1.").arg(ssid);
        if(!other.isEmpty())
            message += "\n" + tr("%1 is connected to %2 instead.").arg(IfName, other);
    }
    else if(result == QString::fromStdString(JSON_DATA_ERR_AUTH_FAILED))
        message = tr("Could not connect to %1: the network key was rejected.").arg(ssid);
    else if(result == QString::fromStdString(JSON_DATA_ERR_TIMEOUT))
        message = tr("Could not connect to %1: %2 got no connection,\n"
                     "even after resetting the interface.").arg(ssid, IfName);
    else if(result == QString::fromStdString(JSON_DATA_ERR_NOT_AVAILABLE))
        message = tr("The network %1 is not available.").arg(ssid);
    else if(result == NMDaemonClient::WIFI_CONNECT_TRANSPORT_ERROR)
        message = tr("Could not connect to %1: nmdaemon did not answer.\n%2")
                  .arg(ssid, data.value(QString::fromStdString(JSON_PARAM_ERR)).toString());
    else
        message = tr("Could not connect to %1 (%2).").arg(ssid, result);
    QMessageBox::warning(this, tr("Wi-Fi"), message);
}

void NetworkTray::startPendingConnect(const QString& ssid)
{
    qDebug() << "startPendingConnect: " << IfName << " still connecting to " << ssid;
    pendingConnectSsid = ssid;
    pendingConnectTime.start();
    nmdStatus->SetConnectPending(IfName, true);
    pendingConnectTimer->start();
    notify(tr("Still connecting to %1...\n"
              "The connection will be shown as soon as it is established.").arg(ssid));
}

void NetworkTray::endPendingConnect()
{
    qDebug() << "endPendingConnect: " << IfName << " " << pendingConnectSsid;
    pendingConnectSsid.clear();
    pendingConnectTimer->stop();
    nmdStatus->SetConnectPending(IfName, false);
}

void NetworkTray::checkPendingConnect(const QString& connected_ssid)
{
    if(pendingConnectSsid.isEmpty())
        return;
    const QString ssid = pendingConnectSsid;
    if(connected_ssid == ssid)
    {
        endPendingConnect();
        notify(tr("Connected to %1.").arg(ssid));
    }
    else if(!connected_ssid.isEmpty())
    {
        // wpa_supplicant found another configured network first
        endPendingConnect();
        notify(tr("Could not connect to %1.\n%2 is connected to %3 instead.").arg(ssid, IfName, connected_ssid),
               QSystemTrayIcon::Warning);
    }
    else if(pendingConnectTime.elapsed() > PENDING_CONNECT_MAX_MSEC)
    {
        // wpa_supplicant doesn't give up on an enabled network: say so
        endPendingConnect();
        notify(tr("Not connected to %1 yet.\n"
                  "The network may be out of range; wpa_supplicant keeps trying in the background.").arg(ssid),
               QSystemTrayIcon::Warning);
    }
}

void NetworkTray::pendingConnectPoll()
{
    // Status only: SetConnectPending() keeps the refresh from scanning actively
    if(pendingConnectSsid.isEmpty() || connectInProgress)
        return;
    nmdStatus->UpdateStatus();
}

void NetworkTray::notify(const QString& message, QSystemTrayIcon::MessageIcon icon)
{
    // Non-modal: a balloon from the tray icon
    qDebug() << "notify: " << IfName << " " << message;
    if(TrayIcon != nullptr)
        TrayIcon->showMessage(tr("Wi-Fi") + " (" + IfName + ")", message, icon, 10000);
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
    // D16a: may end the "connecting" state (connected / elsewhere / time limit)
    checkPendingConnect(wifi_status.first);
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
        QString state = nmdStatus->isUp(IfName) ? tr("disconnected") : tr("disabled");
        // D16a: wpa_supplicant is still trying to connect
        if(!pendingConnectSsid.isEmpty())
            state = tr("connecting to %1...").arg(pendingConnectSsid);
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
        // N4: strength unknown (RSSI 0 from the firmware scan, see N3) - marked
        // "(?)" (and sorted last above) instead of looking like a normal entry
        action->setText( (net.second > 0) ? getWifiStatusLine(net, false) : net.first + " (?)" );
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
    // Not in the middle of a connect operation (its end restarts monitoring)
    if(connectInProgress)
        return;
    nmdStatus->StopMonitoring();
    nmdStatus->ResetWpa(IfName);
    nmdStatus->StartMonitoring();
}

void NetworkTray::scanWifi()
{
    // N2: explicit user request - always an active scan (the periodic refresh
    // mostly reads the cache while associated). Note: on an associated
    // interface wpa_supplicant may roam to another AP afterwards (N3).
    // Not during a connect operation: the roam could undo it.
    if(connectInProgress)
        return;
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
    // Nothing of this while a connect operation runs (the menu can be opened
    // during its nested event loop): monitoring is stopped on purpose, and a
    // scan could make wpa_supplicant roam away from the network being joined.
    if(connectInProgress)
        return;
    QTimer::singleShot(0, this, [this]() {
        if(connectInProgress)
            return;
        nmdStatus->UpdateStatus();
        // D16a: no automatic scan while wpa_supplicant is still trying to
        // connect - it would compete with its own scans and association
        // attempts (the explicit Scan action still scans)
        if(IsWireless && pendingConnectSsid.isEmpty())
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

#include "nmdaemoncheckstatus.h"

NMDaemonCheckStatus::NMDaemonCheckStatus(int refresh_time, QString socket_path) : NMDaemonClient(socket_path, true),
                                                              refreshTime(refresh_time), isMonitoring(false),
                                                              updateInProgress(false), updatePending(false),
                                                              activeScanIntervalMsec(ACTIVE_SCAN_INTERVAL_DEFAULT_MSEC)
{
    spy = nullptr;
    createdTime = QDateTime::currentDateTime();
    timerMonitoring = new QTimer(this);
    timerMonitoring->setInterval(refreshTime);
    connect(timerMonitoring, &QTimer::timeout, this, &NMDaemonCheckStatus::UpdateStatus);
//    connect(nmdSocket, &QLocalSocket::disconnected, timerMonitoring, &QTimer::stop);
}

NMDaemonCheckStatus::NMDaemonCheckStatus(QString socket_path) : NMDaemonCheckStatus(REFRESH_TIME_DEFAULT_MSEC, socket_path)
{
}

NMDaemonCheckStatus::NMDaemonCheckStatus(int refresh_time) : NMDaemonCheckStatus(refresh_time, NMD_SOCKET_DEFAULT)
{
}

NMDaemonCheckStatus::NMDaemonCheckStatus() : NMDaemonCheckStatus(REFRESH_TIME_DEFAULT_MSEC)
{
}

NMDaemonCheckStatus::~NMDaemonCheckStatus()
{
    if(isMonitoring)
        StopMonitoring();
    delete timerMonitoring;
}

void NMDaemonCheckStatus::StartMonitoring(bool refresh_now)
{
    if(isMonitoring)
        return;
    // S4: used to return here (and never start the timer) when nmdaemon was
    // not reachable, so a tray started before nmdaemon never refreshed. Now the
    // timer runs anyway and each refresh tries to reconnect.
    if(!DoConnect())
        qDebug() << "StartMonitoring: nmdaemon not reachable now, will retry on every refresh";
    isMonitoring = true;
    if(refresh_now)
        UpdateStatus();
    timerMonitoring->start();
}

void NMDaemonCheckStatus::SlotStartMonitoring()
{
    StartMonitoring();
}

void NMDaemonCheckStatus::StopMonitoring()
{
    if(isMonitoring)
        timerMonitoring->stop();
    isMonitoring = false;
}

bool NMDaemonCheckStatus::UpdateStatusInterfaces()
{
    QJsonValue json_value;
    QJsonArray json_array;
    QJsonObject json_obj;
    // S2: lastIfStatus is no longer cleared before the request - readers during
    // the request (nested event loop) or after a failure keep seeing the
    // previous, complete status.
    // S4: the monitoring timer is not touched here any more (it used to be
    // restarted even after StopMonitoring()).
    QString req_string = CMD_GET_SYS_IF_STATUS;
    QJsonObject ret_object = AsyncSendCommandGetResult(req_string, "UpdateStatusInterfaces");
    if(ret_object.empty())
        return false;
    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA));
    json_obj = json_value.toObject();
    json_value = json_obj.value(QString::fromStdString(JSON_PARAM_INTERFACES));
    json_array = json_value.toArray();
    lastIfStatus = json_array;
    emit ifStatusUpdated();
    return true;
}

bool NMDaemonCheckStatus::UpdateStatusWifi()
{
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;
    QString req_string;
    QJsonObject ret_object;
    QVector<QString> new_wifi_interfaces;
    QVector<QPair<QString,QJsonObject>> new_net_status;
    QVector<QPair<QString,QJsonObject>> new_if_status;
    // S4: the monitoring timer is not touched here any more.
    // S2: everything is built in local variables and assigned at the end, so
    // readers never see a half-filled status, and a failed request keeps the
    // previous data instead of an empty list.
    req_string = CMD_GET_WPA_IF_LIST;
    ret_object = AsyncSendCommandGetResult(req_string, "UpdateStatusWifi-iflist");
    if(ret_object.empty())
        return false;
    json_value = ret_object.value("DATA");
    json_object = json_value.toObject();
    json_value = json_object.value("INTERFACES");
    json_array = json_value.toArray();
    foreach (const QJsonValue &v, json_array)
    {
        new_wifi_interfaces.push_back(v.toString());
    }
    foreach(const QString &s, new_wifi_interfaces)
    {
        // S3: decide by the administrative UP flag. STATUS is NO_CARRIER also
        // for an enabled wlan that is not associated - exactly when the user
        // needs the list of networks - so it must not prevent the scan.
        // A disabled interface is not scanned and its list is dropped.
        if(!isUp(s))
        {
            qDebug() << "UpdateStatusWifi: interface " << s << " is down, not scanned";
            continue;
        }
        // N2/N3 scan policy (investigated 2026-12-05/06, see PROBLEMS.md N3):
        // - While associated, net80211 adds or updates scan cache entries only
        //   during a scan, so the cached list freezes (signal values) and new
        //   networks are not discovered: an active scan is needed now and then.
        //   One scan covers 2.4 and 5 GHz (iwlwifi SINGLE_SCAN_ON_ALL_BANDS);
        //   there is no background scan (LinuxKPI built without
        //   LKPI_80211_BGSCAN), so it is the same scan whatever flags are used.
        // - But every active scan makes wpa_supplicant re-run its roaming
        //   decision on the new results, which are unreliable here (RSSI 0 or
        //   stale values for some APs). It then often roams to another AP of
        //   the same network: ~1 s link down plus a DHCP renewal (~6 s without
        //   IP). The old code scanned actively on every refresh (60-180 s).
        // So:
        // - not associated: active scan - nothing to roam away from;
        // - associated: active scan only every activeScanIntervalMsec
        //   (default 10 min, 0 = never), the cached results otherwise.
        // Explicit user actions use ScanWifi().
        // - wpa_supplicant still trying to connect (D16a, SetConnectPending()):
        //   cached results only, nothing that competes with its own scans.
        // - associated, but never scanned actively by this client (e.g. at
        //   the tray's start): the interval counts from the client's
        //   creation. An immediate active scan used to make wpa_supplicant
        //   re-run its network selection at every tray start - and switch to
        //   a higher-priority network the scan found, with a short
        //   disconnection (nmdaemon D17), seen 2026-12-09 22:42.
        //   ScanWifi() (menu, Scan action) is not affected.
        const bool associated = (getIfMedia(s).first == "ASSOCIATED");
        const bool periodic_scan_due = lastActiveScan.contains(s) ?
                    IsActiveScanDue(s, activeScanIntervalMsec) :
                    (createdTime.msecsTo(QDateTime::currentDateTime()) >= activeScanIntervalMsec);
        const bool active = !connectPendingIfs.contains(s) &&
                            ( !associated ||
                              ( (activeScanIntervalMsec > 0) && periodic_scan_due ) );
        json_object = ScanWifiInterface(s, active);
        if(json_object.isEmpty())
        {
            // N1: the cached results could not be read - keep the previous
            // list of this interface rather than emptying the menu
            foreach(const auto &old, lastWifiNetStatus)
            {
                if(old.first == s)
                {
                    qDebug() << "UpdateStatusWifi: scan of " << s << " failed, keeping the previous results";
                    new_net_status.push_back(old);
                    break;
                }
            }
            continue;
        }
        new_net_status.push_back(QPair<QString,QJsonObject>(s, json_object));
    }
    foreach(const QString &s, new_wifi_interfaces)
    {
        req_string = QString::asprintf(CMD_WIFI_STATUS.c_str(), s.toStdString().c_str());
        ret_object = AsyncSendCommandGetResult(req_string, "UpdateStatusWifi-status");
        if(ret_object.empty())
        {
            // S2: keep the previous status of this interface
            foreach(const auto &old, lastWifiIfStatus)
            {
                if(old.first == s)
                {
                    new_if_status.push_back(old);
                    break;
                }
            }
            continue;
        }
        json_value = ret_object.value("DATA");
        json_object = json_value.toObject();
        new_if_status.push_back(QPair<QString,QJsonObject>(s,json_object));
    }
    wifiInterfaces = new_wifi_interfaces;
    lastWifiNetStatus = new_net_status;
    lastWifiIfStatus = new_if_status;
    emit wifiNetStatusUpdated();
    return true;
}

QJsonObject NMDaemonCheckStatus::ScanWifiInterface(const QString& ifname, bool active)
{
    QJsonObject ret_object;
    QString req_string;
    if(active)
    {
        // Remember the attempt (not only a success), so a failing scan is not
        // retried on every refresh
        lastActiveScan[ifname] = QDateTime::currentDateTime();
        qDebug() << "ScanWifiInterface: active scan of " << ifname;
        req_string = QString::asprintf(CMD_WIFI_SCAN.c_str(), ifname.toStdString().c_str());
        ret_object = AsyncSendCommandGetResult(req_string, "ScanWifiInterface-scan");
        if(!ret_object.empty())
            return ret_object.value(QString::fromStdString(JSON_PARAM_DATA)).toObject();
        qDebug() << "ScanWifiInterface: active scan of " << ifname << " failed, trying the cached results";
    }
    req_string = QString::asprintf(CMD_WIFI_SCAN_RESULTS.c_str(), ifname.toStdString().c_str());
    ret_object = AsyncSendCommandGetResult(req_string, "ScanWifiInterface-results");
    if(ret_object.empty())
        return QJsonObject();
    return ret_object.value(QString::fromStdString(JSON_PARAM_DATA)).toObject();
}

void NMDaemonCheckStatus::SetLastWifiNetStatus(const QString& ifname, const QJsonObject& net_status)
{
    for(auto &old : lastWifiNetStatus)
    {
        if(old.first == ifname)
        {
            old.second = net_status;
            return;
        }
    }
    lastWifiNetStatus.push_back(QPair<QString,QJsonObject>(ifname, net_status));
}

bool NMDaemonCheckStatus::IsActiveScanDue(const QString& ifname, int max_age_msec) const
{
    auto it = lastActiveScan.constFind(ifname);
    if(it == lastActiveScan.constEnd())
        return true;
    return it.value().msecsTo(QDateTime::currentDateTime()) >= max_age_msec;
}

void NMDaemonCheckStatus::SetActiveScanInterval(int msec)
{
    activeScanIntervalMsec = (msec > 0) ? msec : 0;
}

void NMDaemonCheckStatus::SetConnectPending(const QString& ifname, bool pending)
{
    if(pending)
        connectPendingIfs.insert(ifname);
    else
        connectPendingIfs.remove(ifname);
}

bool NMDaemonCheckStatus::ScanWifi(QString ifname, int max_age_msec)
{
    // A full refresh is running (we are inside its nested event loop). It
    // would overwrite our result with its own when it finishes, and it no
    // longer always scans actively - so retry shortly, after it.
    if(updateInProgress)
    {
        qDebug() << "ScanWifi: refresh in progress, retrying in " << SCAN_RETRY_MSEC << " msec";
        QTimer::singleShot(SCAN_RETRY_MSEC, this, [this, ifname, max_age_msec]() { ScanWifi(ifname, max_age_msec); });
        return true;
    }
    if(!isUp(ifname))
    {
        qDebug() << "ScanWifi: interface " << ifname << " is down, not scanned";
        return false;
    }
    if( (max_age_msec > 0) && !IsActiveScanDue(ifname, max_age_msec) )
    {
        qDebug() << "ScanWifi: last active scan of " << ifname << " is less than " << max_age_msec << " msec old, skipped";
        return true;
    }
    QJsonObject net_status = ScanWifiInterface(ifname, true);
    if(net_status.isEmpty())
        return false;   // N1: previous results stay
    SetLastWifiNetStatus(ifname, net_status);
    emit wifiNetStatusUpdated();
    emit statusUpdated();
    return true;
}

bool NMDaemonCheckStatus::isUp(QString if_name) const
{
    foreach (const QJsonValue &v, lastIfStatus)
    {
        auto json_object = v.toObject();
        if(json_object.value(QString::fromStdString(JSON_PARAM_IF_NAME)).toString() == if_name)
        {
            auto json_value = json_object.value(QString::fromStdString(JSON_PARAM_UP));
            return json_value.isBool() ? json_value.toBool() : true;
        }
    }
    return true;    // no IF_LIST data for it (yet) - don't skip it
}

void NMDaemonCheckStatus::UpdateStatus()
{
    // C3 guard: while the requests below wait for replies, the nested event
    // loop may call UpdateStatus() again (timer, menu aboutToShow, actions).
    // Running it nested would clear and refill the saved status under the
    // outer run. Remember the call instead and run it once afterwards.
    if(updateInProgress)
    {
        qDebug() << "UpdateStatus: refresh already in progress, scheduled to run after it";
        updatePending = true;
        return;
    }
    updateInProgress = true;
    {
        // Clears the flag on every exit path, exceptions included
        struct InProgressReset { bool& flag; ~InProgressReset() { flag = false; } } reset_guard{updateInProgress};
        UpdateStatusInterfaces();
        UpdateStatusJails();
        UpdateStatusWifi();
    }
    // One notification for the whole refresh, after all parts are saved
    emit statusUpdated();
    if(updatePending)
    {
        updatePending = false;
        // From the event loop, not recursively from here
        QTimer::singleShot(0, this, &NMDaemonCheckStatus::UpdateStatus);
    }
}

QPair<QString,int> NMDaemonCheckStatus::GetLastIfWifiNetwork(QString ifname) const
{
    // Returns <SSID, signal %>. Empty SSID = not connected. Signal 0 = connected,
    // but the strength is unknown (the network is not in the last scan).
    QPair<QString,int> ret_status;
    QString bssid;
    QString ssid;
    QJsonArray json_array;

    foreach(const auto &ifst, lastWifiIfStatus)
    {
        if(ifst.first != ifname)
            continue;
        bssid = ifst.second.value("BSSID").toString();
        ssid = ifst.second.value("SSID").toString();
        if(ssid.isEmpty())
            return ret_status;  // not connected
        if(bssid.isEmpty())
        {
            // S7: the kernel reports no BSSID while the station is (re)associating,
            // e.g. during a roam wpa_supplicant started after a scan (N3) - seen
            // with the real nmdaemon in 1 of 4 refreshes. If IF_LIST (read a
            // moment earlier) says ASSOCIATED, keep showing the network. Without
            // association, a non-empty SSID is only the network wpa_supplicant
            // is trying to join.
            if(getIfMedia(ifname).first != "ASSOCIATED")
                return ret_status;  // not connected
            qDebug() << "GetLastIfWifiNetwork: " << ifname << " has SSID " << ssid << " but no BSSID; associated, so considered connected";
        }
        ret_status.first = ssid;
        foreach(const auto &netst, lastWifiNetStatus)
        {
            if(netst.first != ifname)
                continue;
            json_array = netst.second.value("NETWORKS").toArray();
            // Strength of the connected access point (by BSSID) ...
            if(!bssid.isEmpty())
            {
                foreach(const auto &net, json_array)
                {
                    if(bssid == net.toObject().value("BSSID").toString())
                    {
                        ret_status.second = GetSignalPercent(net.toObject());
                        return ret_status;
                    }
                }
            }
            // ... else (S7: no BSSID, or the AP is missing from the scan) the
            // strongest access point with the same SSID
            foreach(const auto &net, json_array)
            {
                if(ssid == net.toObject().value("SSID").toString())
                    ret_status.second = qMax(ret_status.second, GetSignalPercent(net.toObject()));
            }
        }
        return ret_status;
    }
    return ret_status;
}

int NMDaemonCheckStatus::GetSignalPercent(const QJsonObject& net)
{
    // nmdaemon: SIGNAL = rssi/2 + noise (dBm), NOISE in dBm, so |noise|-|signal|
    // is the SNR in dB. 25 dB SNR or more = 100 %. S5: clamp - real scans gave
    // values up to 252 %.
    const int isig = qAbs(net.value("SIGNAL").toInt());
    const int inoi = qAbs(net.value("NOISE").toInt());
    return qBound(0, (inoi-isig)*4, 100);
}

QVector<QPair<QString,int>> NMDaemonCheckStatus::GetLastNetsWifiPower(QString ifname) const
{
    QVector<QPair<QString,int>> nets_power;
    QPair<QString,int> net_status;
    QJsonObject json_object;
    QJsonArray json_array;
    QJsonValue json_value;

    foreach(const auto &netst, lastWifiNetStatus)
    {
        if(netst.first == ifname)
        {
            json_array = netst.second.value("NETWORKS").toArray();
            foreach(const auto &net, json_array)
            {
                // M10: only networks a station can join by name. Hidden
                // networks (empty SSID) used to be listed under their BSSID,
                // which the connect code then took for an SSID. Entries that
                // are not an access point (no 'E' = ESS in CAPS - e.g. the
                // Freebox mesh links, [MESH] in wpa_supplicant) are left out
                // too. Unknown CAPS: kept.
                net_status.first = net.toObject().value("SSID").toString();
                if(net_status.first.isEmpty())
                    continue;
                const QString caps = net.toObject().value("CAPS").toString();
                if(!caps.isEmpty() && !caps.contains('E'))
                    continue;
                net_status.second = GetSignalPercent(net.toObject());   // S5
                nets_power.append(net_status);
            }
        }
    }
    return nets_power;
}

QString NMDaemonCheckStatus::GetLastWifiNetworkSecurity(QString ifname, QString ssid) const
{
    // W6: security type of a network from the last scan, from the strongest
    // entry with CAPS and IES. Unlike GetLastNetsWifiDetails() there is no
    // "> 5 %" filter, so RSSI-0 entries are found too. Empty: unknown.
    QString security;
    int best_power = -1;
    foreach(const auto &netst, lastWifiNetStatus)
    {
        if(netst.first != ifname)
            continue;
        foreach(const auto &v, netst.second.value("NETWORKS").toArray())
        {
            const QJsonObject net = v.toObject();
            if(net.value("SSID").toString() != ssid)
                continue;
            const QString caps = net.value("CAPS").toString();
            const QString ies = net.value("IES").toString();
            if(caps.isEmpty())
                continue;
            const int power = GetSignalPercent(net);
            if(power > best_power)
            {
                best_power = power;
                security = GetWifiNetworkSecurity(caps, ies);
            }
        }
    }
    return (security == WIFI_SECURITY_ERROR) ? QString() : security;
}

QVector<WifiNetworkDetails> NMDaemonCheckStatus::GetLastNetsWifiDetails(QString ifname) const
{
    QVector<WifiNetworkDetails> nets_details;
    WifiNetworkDetails details;
    QJsonObject json_object;
    QJsonArray json_array;
    QJsonValue json_value;
    QString caps, ies;

    foreach(const auto &netst, lastWifiNetStatus)
    {
        if(netst.first == ifname)
        {
            json_array = netst.second.value("NETWORKS").toArray();
            foreach(const auto &net, json_array)
            {
                details.SSID = net.toObject().value("SSID").toString();
                if(details.SSID.isEmpty())
                    details.SSID = net.toObject().value("BSSID").toString();
                details.Power = GetSignalPercent(net.toObject());    // S5
                // Was never reset: a network without CAPS/IES inherited the
                // security type of the previous network in the list
                details.Security.clear();
                if(details.Power>5)
                {
                    caps = net.toObject().value("CAPS").toString();
                    ies = net.toObject().value("IES").toString();
                    if( (!caps.isEmpty()) && (!ies.isEmpty()) )
                    {
                        details.Security = GetWifiNetworkSecurity(caps, ies);
                    }
                    nets_details.push_back(details);
                }
            }
        }
    }

    return nets_details;
}

QString NMDaemonCheckStatus::GetLastIfStatusString(QString ifname) const
{
    QString ret_string;
    QJsonArray json_arr;
    QJsonObject json_obj;
    QString str_type;
    QString str_addr;

    ret_string += "Interface Name: " + ifname + "\n";
    foreach(auto ifs, lastIfStatus)
    {
        if(ifs.toObject().value("INTERFACE NAME") == ifname)
        {
            ret_string += "Status: " + ifs.toObject().value("STATUS").toString() + "\n";
            ret_string += "Media: " + ifs.toObject().value("MEDIA").toString() + "\n";
            if(ifs.toObject().value("DHCP_ENABLED").toBool())
                ret_string += "DHCP: ENABLED\n";
            json_arr = ifs.toObject().value("ADDRESSES").toArray();
            foreach(auto addr, json_arr)
            {
                json_obj = addr.toObject();
                str_type = json_obj.value("ADDRESS TYPE").toString();
                // TODO: add support for other types of addresses
                str_addr = json_obj.value(str_type).toObject().value("IPV4 ADDRESS").toString();
                if(!str_addr.isEmpty())
                {
                    ret_string += "\nIP Address: " + str_addr + "\n";
                    ret_string += "Network mask: " + json_obj.value(str_type).toObject().value("IPV4 SUBNET MASK").toString() + "\n";
                }
            }
        }
    }
    return ret_string;
}

void NMDaemonCheckStatus::SetInterval(int timeout)
{
    timerMonitoring->setInterval(timeout);
}

std::shared_ptr<QVector<QString>> NMDaemonCheckStatus::GetLastIPv4AliasesFromInterface(QString ifname)
{
    std::shared_ptr<QVector<QString>> ret_aliases = std::make_shared<QVector<QString>>(0);
    QJsonObject json_object, json_obj;
    QJsonValue json_value;
    QJsonArray json_array;
    QString dev, str_value, str_type;

    if( lastIfStatus.empty() )
        return ret_aliases;

    foreach (const QJsonValue &v, lastIfStatus)
    {
        json_object = v.toObject();
        json_value = json_object.value(QString::fromStdString(JSON_PARAM_IF_NAME));
        dev = json_value.toString();
        if(dev != ifname)
            continue;
        json_array = json_object.value(QString::fromStdString(JSON_PARAM_ADDRESSES)).toArray();
        foreach(const auto &addr, json_array)
        {
            json_obj = addr.toObject();
            if( !json_obj.value(QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)).isUndefined() &&
                    json_obj.value(QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)).isBool() &&
                    json_obj.value(QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)).toBool() )
                continue;
            str_type = json_obj.value(QString::fromStdString(JSON_PARAM_ADDR_TYPE)).toString();
            str_value = json_obj.value(str_type).toObject().value(QString::fromStdString(JSON_PARAM_IPV4_ADDR)).toString();
            if(!str_value.isEmpty())
            {
                str_value += " / " + json_obj.value(str_type).toObject().value(QString::fromStdString(JSON_PARAM_IPV4_MASK)).toString();
                ret_aliases->push_back(str_value);
            }
        }
    }

    return ret_aliases;
}

std::unique_ptr<QVector<QString>> NMDaemonCheckStatus::GetLastJailsIPv4()
{
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;
    std::unique_ptr<QVector<QString>> ret_addr4 = std::make_unique<QVector<QString>>(0);
    foreach(const auto &jail, lastJailStatus)
    {
        json_object = jail.toObject();
        json_array = json_object.value(QString::fromStdString(JSON_PARAM_ADDRESSES)).toArray();
        foreach (const auto &addr, json_array) {
            if( const auto ipv4addr=addr.toObject().value(QString::fromStdString(JSON_PARAM_IPV4_ADDR)).toString(); !ipv4addr.isEmpty() )
            {
                ret_addr4->push_back(ipv4addr);
            }
        }
    }
    return ret_addr4;
}

std::unique_ptr<QVector<QString>> NMDaemonCheckStatus::GetLastJailsIPv6()
{
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;
    std::unique_ptr<QVector<QString>> ret_addr6 = std::make_unique<QVector<QString>>(0);
    foreach(const auto &jail, lastJailStatus)
    {
        json_object = jail.toObject();
        json_array = json_object.value(QString::fromStdString(JSON_PARAM_ADDRESSES)).toArray();
        foreach (const auto &addr, json_array) {
            if( const auto ipv6addr=addr.toObject().value(QString::fromStdString(JSON_PARAM_IPV6_ADDR)).toString(); !ipv6addr.isEmpty() )
            {
                ret_addr6->push_back(ipv6addr);
            }
        }
    }
    return ret_addr6;
}

bool NMDaemonCheckStatus::UpdateStatusJails()
{
    QJsonValue json_value;
    QJsonArray json_array;
    if(!DoConnect())
        return false;
    // S2: keep the previous jail list until the new one has arrived
    // S4: the monitoring timer is not touched here any more
    QString req_string = CMD_GET_SYS_JAIL_LIST;
    QJsonObject ret_object = AsyncSendCommandGetResult(req_string, "UpdateStatusJails");
    if(ret_object.empty())
        return false;
    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA)).toObject().value(QString::fromStdString(JSON_PARAM_JAILS));
    json_array = json_value.toArray();
    lastJailStatus = json_array;
    emit jailStatusUpdated();
    return true;
}

QPair<QString,QString> NMDaemonCheckStatus::getIfMedia(QString if_name) const {   // Status, Media
    QJsonValue json_value;
    QString dev, str_value;
    QPair<QString,QString> if_media{"", ""};
    auto if_status = getLastIfStatus();
    if(!if_status.empty())
    {
        foreach (const QJsonValue &v, if_status)
        {
            auto json_object = v.toObject();
            json_value = json_object.value(QString::fromStdString(JSON_PARAM_IF_NAME));
            dev = json_value.toString();
            if(dev == if_name)
            {
                json_value = json_object.value(QString::fromStdString(JSON_PARAM_STATUS));
                if_media.first = json_value.toString();
                json_value = json_object.value(QString::fromStdString(JSON_PARAM_MEDIA));
                if_media.second = json_value.toString();
                break;
            }
        }
    }
    return if_media;
}

bool NMDaemonCheckStatus::isUpAndRunning(QString if_name) const {
    QJsonValue json_value;
    QString dev, str_value;
    bool is_up = false;
    bool is_running = false;
    bool is_up_and_running = false;

    auto if_status = getLastIfStatus();

    if(!if_status.empty())
    {
        foreach (const QJsonValue &v, if_status)
        {
            auto json_object = v.toObject();
            json_value = json_object.value(QString::fromStdString(JSON_PARAM_IF_NAME));
            dev = json_value.toString();
            if(dev == if_name)
            {
                json_value = json_object.value(QString::fromStdString(JSON_PARAM_UP));
                if(json_value.isBool())
                    is_up = json_value.toBool();
                json_value = json_object.value(QString::fromStdString(JSON_PARAM_RUNNING));
                if(json_value.isBool())
                    is_running = json_value.toBool();
                is_up_and_running = is_up && is_running;
                break;
            }
        }
    }
    return is_up_and_running;
}
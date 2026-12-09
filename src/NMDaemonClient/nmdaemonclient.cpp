#include "nmdaemonclient.h"
#include "ethernetconfigdata.h"

NMDaemonClient::NMDaemonClient() : NMDaemonClient(NMD_SOCKET_DEFAULT, false)
{
}

NMDaemonClient::NMDaemonClient(bool is_persistent) : NMDaemonClient(NMD_SOCKET_DEFAULT, is_persistent)
{
}

NMDaemonClient::NMDaemonClient(QString socket_path, bool is_persistent) : socketPath(socket_path),
                                                                          isPersistentConn(is_persistent),
                                                                          isConnected(false),
                                                                          writeSocket(1)
{
    nmdUnixSocket = new sockpp::unix_connector();
    memset(buf, 0, sizeof(buf));
    callbackFunctionSuccess = nullptr;
    callbackFunctionError = nullptr;
    connect(this, &NMDaemonClient::dataReceived, this, &NMDaemonClient::slotDataReceived);
}

NMDaemonClient::~NMDaemonClient()
{
    DoDisconnect();
    delete nmdUnixSocket;
}

bool NMDaemonClient::DoConnect()
{
    std::lock_guard<std::recursive_mutex> lk(connAccess);
    if(isConnected)
        return true;
    // sockpp's connect() (re)creates the socket handle, so this also works
    // after ResetConnection() closed it
    bool ok = nmdUnixSocket->connect(sockpp::unix_address(socketPath.toStdString()));
    if(!ok)
    {
        lastError = QString::fromStdString(nmdUnixSocket->last_error_str());
        qDebug() << "Cannot connect to " << socketPath << " socket:\n" << lastError;
        return false;
    }
    isConnected = true;
    emit connected();
    return true;
}

bool NMDaemonClient::DoDisconnect()
{
    std::lock_guard<std::recursive_mutex> lk(connAccess);
    if(!isConnected)
        return true;
    if(!nmdUnixSocket->close())
    {
        lastError = QString::fromStdString(nmdUnixSocket->last_error_str());
        return false;
    }
    isConnected = false;
    emit disconnected();
    return true;
}

void NMDaemonClient::ResetConnection()
// C2: called after any I/O error or timeout on the nmdaemon socket. The
// stream can't be trusted any more (a late reply would be read as the reply
// to the next request), so close it unconditionally; the next request
// reconnects in DoConnect(). Also covers an nmdaemon restart.
{
    std::lock_guard<std::recursive_mutex> lk(connAccess);
    qDebug() << "ResetConnection: closing connection to " << socketPath;
    if(nmdUnixSocket->is_open())
        nmdUnixSocket->close();
    if(isConnected)
    {
        isConnected = false;
        emit disconnected();
    }
}

int NMDaemonClient::GetReadTimeoutMsec(const QJsonObject& json_command) const
// C2: how long to wait for the reply to this request (see the constants in nmdaemonclient.h)
{
    const QString cmd = json_command.value(QString::fromStdString(JSON_PARAM_CMD)).toString();
    if( (cmd == "WPA_CONNECT") || (cmd == "WPA_SELECT") || (cmd == "WPA_REASSOC") )
        return CONNECT_READ_WAIT_TIME_MSEC;
    if( (cmd == "WIFI_SCAN") || (cmd == "WPA_SCAN") )
        return SCAN_READ_WAIT_TIME_MSEC;
    if( (cmd == "WPA_LIST") &&
        json_command.value(QString::fromStdString(JSON_PARAM_DATA)).toObject().value(QString::fromStdString(JSON_PARAM_DETAILS)).toBool() )
        return WPA_LIST_DETAILED_READ_WAIT_TIME_MSEC;
    return DEFAULT_READ_WAIT_TIME_MSEC;
}

QString NMDaemonClient::GetLastError()
{
    return lastError;
}

void NMDaemonClient::slotDataReceived()
{
    QJsonObject json_received;
    QString qstr_received = QString(buf);
    qDebug() << "slotDataReceived: Received from socket: " << qstr_received;
    QJsonDocument qjdoc_received = QJsonDocument::fromJson(qstr_received.toUtf8());
    if(!qjdoc_received.isNull())
    {
        if(qjdoc_received.isObject())
        {
            json_received = qjdoc_received.object();
        }
    }
    if(!isPersistentConn)
        DoDisconnect();
    // C5: this slot belongs to the old asynchronous read path (sendRequest /
    // readData, no longer used). It must not release writeSocket: the lock is
    // owned and released only by AsyncSendRequest, and an extra release()
    // here would let two requests use the socket at the same time.
    if(!json_received.empty() && (json_received != lastJsonReceived) )
    {
        lastJsonReceived = json_received;
        emit dataReady(json_received);
    }
}

QJsonObject NMDaemonClient::AsyncSendRequest(QJsonObject json_command)
// NOTE: this runs on an async++ pool thread (AsynStep::Run spawns it), NOT on
// the Qt main thread: no Qt event processing here, and no writes to state the
// main thread reads without synchronization (lastJsonReceived is therefore no
// longer updated here - callers use the returned object, see C4).
{
    const std::string str_cmd = QJsonDocument(json_command).toJson(QJsonDocument::Compact).toStdString();
    const QString qstr_cmd = QString::fromStdString(str_cmd);
    QJsonObject json_received;

    // C1b: requests that don't fit one buffer used to be cut silently by
    // strlcpy, and nmdaemon then received invalid JSON
    if(str_cmd.length() >= NM_MAXBUF)
    {
        qDebug() << "AsyncSendRequest: request is too long (" << str_cmd.length() << " bytes, maximum " << NM_MAXBUF-1 << "), not sent";
        throw AsynStepException("AsyncSendRequest: request too long");
    }

    // C5: one request at a time owns the socket. tryAcquire is atomic (the old
    // available()-then-acquire() could let two threads pass the check), and the
    // releaser gives the lock back exactly once on every exit path, exceptions
    // included.
    if(!writeSocket.tryAcquire(1, LOCK_WAIT_MSEC))
    {
        qDebug() << "AsyncSendRequest: Cannot acquire write lock on nmdaemon socket within " << LOCK_WAIT_MSEC << " msec for request " << qstr_cmd;
        throw AsynStepException("AsyncSendRequest: Cannot acquire write lock on nmdaemon socket");
    }
    QSemaphoreReleaser lock_releaser(writeSocket);

    // Connect only while holding the lock, so two threads can't (re)connect at once
    if(!DoConnect())
    {
        throw AsynStepException("AsyncSendRequest: DoConnect failed");
    }

    // C2: never block forever waiting for nmdaemon
    const int read_timeout_msec = GetReadTimeoutMsec(json_command);
    nmdUnixSocket->read_timeout(std::chrono::milliseconds(read_timeout_msec));
    nmdUnixSocket->write_timeout(std::chrono::milliseconds(WRITE_WAIT_TIME_MSEC));

    memset(buf, 0, sizeof(buf));
    memcpy(buf, str_cmd.c_str(), str_cmd.length());
    const ssize_t len = str_cmd.length();
    qDebug() << "AsyncSendRequest: Writing to socket:\n\t" << buf;
    // D1 fix: used to write the whole zero-padded sizeof(buf) (8192) bytes,
    // symmetric with the daemon's own fixed-size replies. The daemon's own
    // request-side read only consumes sizeof(buf)-1 bytes per call, so the
    // last padding byte we sent was never read, desyncing every request
    // after the first on a persistent connection (see nmdaemon's own
    // PROBLEMS.md, D1). Writing only the real bytes avoids this: a single
    // read() on the daemon's side returns exactly what's sent, nothing is
    // ever left stray in the socket.
    const ssize_t len_sent = nmdUnixSocket->write(buf, len);
    if(len_sent != len)
    {
        const std::string err = nmdUnixSocket->last_error_str();
        qDebug() << "AsyncSendRequest: Error writing to socket (" << len_sent << " of " << len << " bytes sent): " << QString::fromStdString(err);
        ResetConnection();
        throw AsynStepException("AsyncSendRequest: Error writing to socket " + err);
    }

    // nmdaemon always replies with exactly NM_MAXBUF bytes (zero-padded JSON).
    // Anything else - error, EOF, timeout, partial reply - leaves the stream
    // out of step, so the connection is reset (C2).
    memset(buf, 0, sizeof(buf));
    const ssize_t n = nmdUnixSocket->read_n(buf, sizeof(buf));
    if(n != (ssize_t)sizeof(buf))
    {
        std::string err;
        if(n < 0)
        {
            const int errnum = nmdUnixSocket->last_error();
            if( (errnum == EAGAIN) || (errnum == EWOULDBLOCK) )
                err = "no reply within " + std::to_string(read_timeout_msec) + " msec";
            else
                err = nmdUnixSocket->last_error_str();
        }
        else if(n == 0)
            err = "connection closed by nmdaemon";
        else
            err = "incomplete reply (" + std::to_string(n) + " of " + std::to_string(sizeof(buf)) + " bytes)";
        qDebug() << "AsyncSendRequest: Error reading reply to request " << qstr_cmd << ": " << QString::fromStdString(err);
        ResetConnection();
        throw AsynStepException("AsyncSendRequest: Error reading from socket: " + err);
    }
    buf[sizeof(buf)-1] = 0;
    qDebug() << "AsyncSendRequest: Received from socket:\n\t" << buf;

    QJsonDocument qjdoc_received = QJsonDocument::fromJson(QByteArray(buf));
    if( !qjdoc_received.isNull() && qjdoc_received.isObject() )
        json_received = qjdoc_received.object();
    else
        qDebug() << "AsyncSendRequest: reply is not a JSON object";
    if(!isPersistentConn)
        DoDisconnect();
    return json_received;
}

/*
bool NMDaemonClient::sendRequest(QJsonObject json_command)
{
    QString qstr_received = "";
    const char *ptr = nullptr;
    std::string str_cmd = QJsonDocument(json_command).toJson(QJsonDocument::Compact).toStdString();
    if(!DoConnect())
        return false;
    if(writeSocket.available()>0)
    {
        qDebug() << "writeSocket.acquire() direct for " << QString::fromStdString(str_cmd);
        writeSocket.acquire();
    }
    else
    {
        bool available = false;
        for(int i=0; i<100; i++)
        {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if(writeSocket.available()>0)
            {
                available=true;
                break;
            }
        }
        if(available)
        {
            qDebug() << "writeSocket.acquire() after waiting for " << QString::fromStdString(str_cmd);
            writeSocket.acquire();
        }
        else
        {
            qDebug() << "FATAL: Cannot acquire write lock on nmdaemon socket trying to write: " << QString::fromStdString(str_cmd);
            return false;
            //exit(1);
        }
    }
    lastJsonReceived = QJsonObject();
    memset(buf, 0, sizeof(buf));
    ptr = str_cmd.c_str();
    strlcpy(buf,ptr,NM_MAXBUF);
    int len = (str_cmd.length()<NM_MAXBUF) ? str_cmd.length() : NM_MAXBUF-1;
    buf[len] = 0;
    qDebug() << "Writing to socket: " << buf;
    int len_sent = nmdUnixSocket->write(buf, sizeof(buf));
    if(len_sent<len+1)
    {
        lastError = QString::fromStdString(nmdUnixSocket->last_error_str());
        qDebug() << "Error writing to socket: " << lastError;
        writeSocket.release();
        return false;
    }
    else
    {
        //QtConcurrent::run(this, &NMDaemonClient::readData);   //  Data lost in socket communications due to race conditions
        //
        //Writing to socket:  {"CMD":"WPA_SETPARAM","DATA":{"INTERFACE NAME":"wlan0","NETID":11,"PARAM_NAME":"disabled","PARAM_QUOTES":false,"PARAM_VALUE":"0"},"SCOPE":"WPA"}
        //Received from socket:  {"RESULT":"SUCCESS"}
        //FATAL: Cannot acquire write lock on nmdaemon socket trying to write:  "{\"CMD\":\"IF_LIST\",\"SCOPE\":\"SYSTEM\"}"
        //
        //readData();    // TODO: call it in a separate thread ??

        QThread* read_thread = new QThread;
        auto read_sock = nmdUnixSocket->clone();
        //auto moved_sock = std::move(read_sock);
        NMDaemonWorker* worker = new NMDaemonWorker(std::move(read_sock), buf, NM_MAXBUF);
        worker->moveToThread(read_thread);
        connect(worker, SIGNAL(DataError(const QString&)), this, SLOT(SlotDataError(const QString&)), Qt::QueuedConnection);
        connect(worker, SIGNAL(DataRead()), this, SLOT(SlotReadData()), Qt::QueuedConnection);
        //connect(worker, SIGNAL(DataRead()), this, SLOT(slotDataReceived()), Qt::QueuedConnection);
        connect(read_thread, SIGNAL(started()), worker, SLOT(ReadData()), Qt::QueuedConnection);
        connect(worker, SIGNAL(Finished()), read_thread, SLOT(quit()), Qt::QueuedConnection);
        connect(worker, SIGNAL(Finished()), worker, SLOT(deleteLater()), Qt::QueuedConnection);
        connect(read_thread, SIGNAL(finished()), read_thread, SLOT(deleteLater()), Qt::QueuedConnection);
        read_thread->start();
        return true;
    }
}
*/

void NMDaemonClient::SlotDataError(const QString& error)
{
    lastError = error;
    qDebug() << "ERROR: Cannot read data from socket: " << error;
}

void NMDaemonClient::SlotReadData()
{
    //qDebug() << "SlotReadData";
    emit dataReceived();
}

void NMDaemonClient::readData()
{
    int n = 0;
    if(!isConnected)
    {
        qDebug() << "ERROR: readData from disconnected socket";
        return;
    }
    memset(buf, 0, sizeof(buf));
    n = nmdUnixSocket->read_n(buf, sizeof(buf));
    qDebug() << "Received from socket: " << buf;
    if(n>0)
        emit dataReceived();
    else
    {
        lastError = QString::fromStdString(nmdUnixSocket->last_error_str());
        qDebug() << "ERROR: Cannot read data from socket: " << lastError;
    }
}

QString NMDaemonClient::ConnectWifiNetworkGetResult(QString ifname, QString ssid, int netid, QJsonObject* data)
// W1: one WPA_CONNECT, with its result interpreted. Connects by network id if
// netid >= 0, else by SSID; ssid should be given in both cases (used to
// recognize a NETID MISMATCH that still joined the requested SSID).
// Returns JSON_PARAM_SUCC, JSON_PARAM_CONNECTING (D16a: not connected yet,
// wpa_supplicant keeps trying - not a failure) or the failure reason:
// nmdaemon's RESULT (AUTHENTICATION FAILED, NETID MISMATCH, TIMEOUT, ERROR,
// NOT AVAILABLE, ...) or WIFI_CONNECT_TRANSPORT_ERROR when nmdaemon could not
// be asked at all. errorWifiConnect is emitted for everything but SUCCESS,
// CONNECTING included (its users decide how to show it). *data receives nmdaemon's DATA (the
// wpa_supplicant status after the attempt), or {"ERROR": <message>} on a
// transport error.
// Synchronous like every request here (nested event loop). Also emits the
// old successWifiConnect / errorWifiConnect signals, now from the calling
// thread, for their existing users (wificonfig).
{
    QJsonObject req_data;
    req_data[QString::fromStdString(JSON_PARAM_IF_NAME)] = ifname;
    if(netid >= 0)
        req_data[QString::fromStdString(JSON_PARAM_NETID)] = netid;
    else
        req_data[QString::fromStdString(JSON_PARAM_SSID)] = ssid;
    // Built as JSON, not with asprintf: an SSID with quotes or backslashes
    // used to produce invalid JSON
    QJsonObject req_object;
    req_object[QString::fromStdString(JSON_PARAM_SCOPE)] = "WPA";
    req_object[QString::fromStdString(JSON_PARAM_CMD)] = "WPA_CONNECT";
    req_object[QString::fromStdString(JSON_PARAM_DATA)] = req_data;
    qDebug() << "ConnectWifiNetworkGetResult: " << ifname << " ssid " << ssid << " netid " << netid;

    QString result;
    QJsonObject reply_data;
    auto step = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object); },
            [](QJsonObject){ return true; },    // interpreted below, on this thread
            std::string("ConnectWifiNetwork"),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    try
    {
        step->Run();
        const QJsonObject reply = step->GetData();
        result = reply.value(QString::fromStdString(JSON_PARAM_RESULT)).toString();
        reply_data = reply.value(QString::fromStdString(JSON_PARAM_DATA)).toObject();
        if(result.isEmpty())
            result = QString::fromStdString(JSON_PARAM_ERR);
        // nmdaemon D4c: COMPLETED, but on another network id. If that network
        // has the requested SSID (duplicate entries in wpa_supplicant), the
        // user got what they asked for.
        if( (result == QString::fromStdString(JSON_DATA_ERR_NETID_MISMATCH)) && !ssid.isEmpty() &&
            (reply_data.value("ssid").toString() == ssid) )
        {
            qDebug() << "ConnectWifiNetworkGetResult: NETID MISMATCH, but connected to the requested SSID " << ssid << " - success";
            result = QString::fromStdString(JSON_PARAM_SUCC);
        }
    }
    catch (AsynStepException& se)
    {
        result = WIFI_CONNECT_TRANSPORT_ERROR;
        reply_data = QJsonObject{ { QString::fromStdString(JSON_PARAM_ERR), QString(se.what()) } };
    }
    qDebug() << "ConnectWifiNetworkGetResult: result " << result;
    if(data != nullptr)
        *data = reply_data;

    if(result == QString::fromStdString(JSON_PARAM_SUCC))
    {
        if(netid >= 0)
            emit successWifiConnect(netid);
        else
            emit successWifiConnect(ssid);
    }
    else
    {
        if(netid >= 0)
            emit errorWifiConnect(netid, result);
        else
            emit errorWifiConnect(ssid, result);
    }
    return result;
}

bool NMDaemonClient::ConnectWifiNetwork(QString ifname, int netid)
{
    QJsonObject data;
    const QString result = ConnectWifiNetworkGetResult(ifname, QString(), netid, &data);
    // A failed attempt is reported by errorWifiConnect; dataError only for
    // "nmdaemon could not be asked" (it used to come on every failure too, so
    // the user got two error boxes)
    if(result == WIFI_CONNECT_TRANSPORT_ERROR)
        emit dataError("ConnectWifiNetwork", "Error:\n" + data.value(QString::fromStdString(JSON_PARAM_ERR)).toString());
    return result == QString::fromStdString(JSON_PARAM_SUCC);
}

bool NMDaemonClient::ConnectWifiNetwork(QString ifname, QString ssid)
{
    QJsonObject data;
    const QString result = ConnectWifiNetworkGetResult(ifname, ssid, -1, &data);
    if(result == WIFI_CONNECT_TRANSPORT_ERROR)
        emit dataError("ConnectWifiNetwork", "Error:\n" + data.value(QString::fromStdString(JSON_PARAM_ERR)).toString());
    return result == QString::fromStdString(JSON_PARAM_SUCC);
}

int NMDaemonClient::AddNetworkGetId(QString ifname, QString ssid, QString psk, QString security)
// W5/W6: WPA_ADD followed by WPA_SAVE. Returns the new network id, -1 on
// failure. security: OPEN (psk not used), WEP, WPA-PSK, WPA2-PSK, or empty to
// let nmdaemon detect it. Unlike AddNetwork(), it doesn't depend on queued
// signals to deliver the network id.
{
    QJsonObject req_data;
    req_data[QString::fromStdString(JSON_PARAM_IF_NAME)] = ifname;
    req_data[QString::fromStdString(JSON_PARAM_SSID)] = ssid;
    if(security == WIFI_SECURITY_OPEN)
        req_data[QString::fromStdString(JSON_PARAM_PROFILE)] = WIFI_SECURITY_OPEN;
    else
    {
        req_data[QString::fromStdString(JSON_PARAM_PSK)] = psk;
        if(!security.isEmpty() && (security != WIFI_SECURITY_ERROR))
            req_data[QString::fromStdString(JSON_PARAM_PROFILE)] = security;
    }
    QJsonObject req_object;
    req_object[QString::fromStdString(JSON_PARAM_SCOPE)] = "WPA";
    req_object[QString::fromStdString(JSON_PARAM_CMD)] = "WPA_ADD";
    req_object[QString::fromStdString(JSON_PARAM_DATA)] = req_data;
    const QJsonObject reply = AsyncSendCommandGetResult(QJsonDocument(req_object).toJson(QJsonDocument::Compact), "AddNetworkGetId");
    if(reply.isEmpty())
    {
        qDebug() << "AddNetworkGetId: WPA_ADD failed for " << ssid;
        return -1;
    }
    bool ok = false;
    const int netid = reply.value(QString::fromStdString(JSON_PARAM_DATA)).toObject()
                           .value(QString::fromStdString(JSON_PARAM_NETWORK)).toObject()
                           .value("network id").toString().toInt(&ok);
    if(!ok || (netid < 0))
    {
        qDebug() << "AddNetworkGetId: no network id in the WPA_ADD reply for " << ssid;
        return -1;
    }
    if(!SaveConfigQuiet(ifname))
        qDebug() << "AddNetworkGetId: network " << ssid << " added as " << netid << ", but WPA_SAVE failed";
    return netid;
}

bool NMDaemonClient::SaveConfigQuiet(QString ifname)
// WPA_SAVE without the dataSuccess/dataError signals of SaveConfig()
{
    QString req_string = QString::asprintf(CMD_WPA_SAVE.c_str(), ifname.toStdString().c_str());
    return !AsyncSendCommandGetResult(req_string, "SaveConfigQuiet").isEmpty();
}

QVector<QJsonObject> NMDaemonClient::GetWpaNetworkList(QString ifname, bool* ok)
// W5: the networks configured in wpa_supplicant (WPA_LIST, no details), read
// now - instead of a copy taken once at start-up
{
    QVector<QJsonObject> networks;
    const QJsonObject reply = AsyncGetWpaNetworkList(ifname, false);
    if(ok != nullptr)
        *ok = !reply.isEmpty();
    for(const auto &v : reply.value(QString::fromStdString(JSON_PARAM_DATA)).toObject()
                             .value(QString::fromStdString(JSON_PARAM_NETWORKS)).toArray())
    {
        if(v.isObject())
            networks.push_back(v.toObject());
    }
    return networks;
}

QJsonObject NMDaemonClient::GetJsonForSsid(QString ssid)
{
    return GetJsonForSsid(ssid, lastJsonReceived);
}

QJsonObject NMDaemonClient::GetJsonForSsid(QString ssid, QJsonObject list_networks)
{
    QJsonArray json_array;
    QJsonValue json_value;
    QJsonObject json_object;
    QJsonObject ret_object;
    QString conf_ssid;

    json_value = list_networks.value(QString::fromStdString(JSON_PARAM_RESULT));
    if(json_value.toString().toStdString() == JSON_PARAM_SUCC)
    {
        json_value = list_networks.value(QString::fromStdString(JSON_PARAM_DATA));
        json_object = json_value.toObject();
        json_value = json_object.value(QString::fromStdString(JSON_PARAM_NETWORKS));
        json_array = json_value.toArray();
        foreach (const QJsonValue &v, json_array)
        {
            json_object = v.toObject();
            conf_ssid = json_object.value("ssid").toString();
            if(conf_ssid.isEmpty())
                conf_ssid = json_object.value("SSID").toString();
            if(conf_ssid == ssid)
            {
                ret_object = json_object;
                break;
            }
        }
    }
    return ret_object;
}

int NMDaemonClient::GetWpaNetworkId(QString ifname, QString ssid)
// Get list of configured networks from WPA and search for the ssid in this list
{
    int net_id = -1;
    auto list_networks = AsyncGetWpaNetworkList(ifname, false);
    auto json_object = GetJsonForSsid(ssid, list_networks);
    if(!json_object.empty())
    {
        net_id = json_object.value("network id").toString().toInt();
    }
    return net_id;
}

bool NMDaemonClient::CheckUpdateWpaNetworkListResult(QJsonObject wpa_list)
{
    QSharedPointer<QVector<QJsonObject>> wpa_networks = QSharedPointer<QVector<QJsonObject>>(new QVector<QJsonObject>());
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;

    if(!CheckSuccess(wpa_list))
        return false;
    if(!wpa_list.empty())
    {
        json_value = wpa_list.value(QString::fromStdString(JSON_PARAM_DATA));
        json_object = json_value.toObject();
        json_value = json_object.value(QString::fromStdString(JSON_PARAM_NETWORKS));
        json_array = json_value.toArray();
        foreach (const QJsonValue &v, json_array)
        {
            json_object = v.toObject();
            if(!json_object.isEmpty())
                wpa_networks->push_back(json_object);
        }
    }
    emit UpdatedWpaNetworkList(wpa_networks);
    return true;
}

/*
void NMDaemonClient::CBUpdateWpaNetworkList(QString)
{
    std::shared_ptr<QVector<QJsonObject>> wpa_networks = std::make_shared<QVector<QJsonObject>>();
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;

    if(!lastJsonReceived.empty())
    {
        json_value = lastJsonReceived.value(QString::fromStdString(JSON_PARAM_RESULT));
        if(json_value.toString().toStdString() == JSON_PARAM_SUCC)
        {
            json_value = lastJsonReceived.value(QString::fromStdString(JSON_PARAM_DATA));
            json_object = json_value.toObject();
            json_value = json_object.value(QString::fromStdString(JSON_PARAM_NETWORKS));
            json_array = json_value.toArray();
            foreach (const QJsonValue &v, json_array)
            {
                json_object = v.toObject();
                if(!json_object.isEmpty())
                    wpa_networks->push_back(json_object);
            }
        }
    }
    emit UpdatedWpaNetworkList(wpa_networks);
}
*/

bool NMDaemonClient::UpdateWpaNetworkList(QString ifname, bool detailed)
{
    QString req_string1;
    if(detailed)
        req_string1 = QString::asprintf(CMD_WPA_LIST_NETWORKS_DETAILED.c_str(), ifname.toStdString().c_str());
    else
        req_string1 = QString::asprintf(CMD_WPA_LIST_NETWORKS.c_str(), ifname.toStdString().c_str());
    QJsonObject req_object1 = QJsonDocument::fromJson(req_string1.toUtf8()).object();
    QString source1 = "UpdateWpaNetworkList";

    auto step1 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object1); },
            [this](QJsonObject jobj){ return CheckUpdateWpaNetworkListResult(jobj); },
            source1.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    std::unique_ptr<AsynWf> wf1 = std::make_unique<AsynWf>();
    wf1->AddStep(step1);
    try
    {
        wf1->Run();
        return true;
    }
    catch (AsynWfException we)
    {
        emit dataError("UpdateWpaNetworkList", "Error sending request:\n" + QString(we.what()));
        return false;
    }
}

bool NMDaemonClient::UpdatePskAndSave(QString ifname, int net_id, QString psk, bool hexkey)
{
    if(hexkey)
    {
        qDebug() << "Hex keys are not (yet) supported";
        return false;
    }

    QString req_string1 = QString::asprintf(CMD_WPA_UPDATE_PSK.c_str(), ifname.toStdString().c_str(), net_id, psk.toStdString().c_str());
    QJsonObject req_object1 = QJsonDocument::fromJson(req_string1.toUtf8()).object();
    QString source1 = "UpdatePsk";
    QString req_string2 = QString::asprintf(CMD_WPA_SAVE.c_str(), ifname.toStdString().c_str());
    QJsonObject req_object2 = QJsonDocument::fromJson(req_string2.toUtf8()).object();
    QString source2 = "SaveConfig";

    auto step1 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object1); },
            [this](QJsonObject jobj){ return CheckSuccess(jobj); },
            source1.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    auto step2 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object2); },
            [this](QJsonObject jobj){ return CheckSuccess(jobj); },
            source2.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    std::unique_ptr<AsynWf> wf1 = std::make_unique<AsynWf>();
    wf1->AddStep(step1);
    wf1->AddStep(step2);
    try
    {
        wf1->Run();
        return true;
    }
    catch (AsynWfException we)
    {
        emit dataError("UpdatePskAndSave", "Error sending request:\n" + QString(we.what()));
        return false;
    }
}

bool NMDaemonClient::UpdatePskAndSave(QString ifname, QString ssid, QString psk, bool hexkey)
{
    int net_id = -1;
    auto list_networks = AsyncGetWpaNetworkList(ifname, false);
    auto json_object = GetJsonForSsid(ssid, list_networks);
    if(json_object.empty())
    {
        qDebug() << "UpdatePskAndSave: Cannot get net_id for ssid " << ssid << " from json received:\n\t" << QJsonDocument(list_networks).toJson(QJsonDocument::Compact);
        return false;
    }
    net_id = json_object.value("network id").toString().toInt();
    if(net_id<0)
    {
        qDebug() << "UpdatePskAndSave: Got invalid net_id " << net_id << " for ssid " << ssid << " from json received:\n\t" << QJsonDocument(list_networks).toJson(QJsonDocument::Compact);
        return false;
    }
    return UpdatePskAndSave(ifname, net_id, psk, hexkey);
}

QJsonObject NMDaemonClient::AsyncGetWpaNetworkList(QString ifname, bool detailed)
{
    QString req_string1;
    if(detailed)
        req_string1 = QString::asprintf(CMD_WPA_LIST_NETWORKS_DETAILED.c_str(), ifname.toStdString().c_str());
    else
        req_string1 = QString::asprintf(CMD_WPA_LIST_NETWORKS.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommandGetResult(req_string1, "AsyncGetWpaNetworkList");
}

bool NMDaemonClient::AddNetwork(QString ifname, QString ssid, QString psk, bool hexkey)
{
    if(hexkey)
    {
        qDebug() << "Hex keys are not (yet) supported";
        return false;
    }
    QJsonValue json_value;
    QString req_string;
    QJsonObject req_object;
    QJsonObject json_object;
    QJsonObject json_object_scan;
    QString caps;
    QString ies;
    QString security;
    std::unique_ptr<NMDaemonSpy> readspy = std::make_unique<NMDaemonSpy>(this, &NMDaemonClient::dataReady);
    req_string = QString::asprintf(CMD_WIFI_SCAN_RESULTS.c_str(), ifname.toStdString().c_str());
    json_object_scan = AsyncSendCommandGetResult(req_string, "AddNetwork");

    if(!json_object_scan.empty())
    {
        json_object = GetJsonForSsid(ssid, json_object_scan);
        if(!json_object.empty())
        {
            caps = json_object.value("CAPS").toString();
            ies = json_object.value("IES").toString();
            if( (!caps.isEmpty()) && (!ies.isEmpty()) )
            {
                security = GetWifiNetworkSecurity(caps, ies);
            }
            return AddNetwork(ifname, ssid, psk, security, hexkey);
        }
        else
        {
            qDebug() << "Cannot get last scan results for SSID " << ssid;
            return false;
        }
    }
    else
    {
        qDebug() << "Cannot get last scan results";
        return false;
    }
}

bool NMDaemonClient::AddNetwork(QString ifname, QString ssid, QString psk, QString security, bool hexkey)
{
    QString req_string1;
    QJsonObject req_object;

    if(hexkey)
    {
        qDebug() << "Hex keys are not (yet) supported";
        return false;
    }

    if(security != WIFI_SECURITY_ERROR)
    {
        if(security == WIFI_SECURITY_OPEN)
        {
            req_string1 = QString::asprintf(CMD_WPA_ADD_OPEN_NETWORK.c_str(), ifname.toStdString().c_str(), ssid.toStdString().c_str());
        }
        else
        {
            req_string1 = QString::asprintf(CMD_WPA_ADD_SECURE_NETWORK.c_str(), ifname.toStdString().c_str(), ssid.toStdString().c_str(), psk.toStdString().c_str(), security.toStdString().c_str());
        }
        QJsonObject req_object1 = QJsonDocument::fromJson(req_string1.toUtf8()).object();
        QString source1 = "AddNetwork";
        QString req_string2 = QString::asprintf(CMD_WPA_SAVE.c_str(), ifname.toStdString().c_str());
        QJsonObject req_object2 = QJsonDocument::fromJson(req_string2.toUtf8()).object();
        QString source2 = "SaveConfig";

        auto step1 = std::make_shared<AsynStep<QJsonObject>>
            (
                [&](){ return AsyncSendRequest(req_object1); },
                [&](QJsonObject jobj){ return CheckAddNetworkResult(jobj, ssid); },
                source1.toStdString(),
                [](){ QCoreApplication::processEvents(); },
                200
            );
        auto step2 = std::make_shared<AsynStep<QJsonObject>>
            (
                [&](){ return AsyncSendRequest(req_object2); },
                [this](QJsonObject jobj){ return CheckSuccess(jobj); },
                source2.toStdString(),
                [](){ QCoreApplication::processEvents(); },
                200
            );
        std::unique_ptr<AsynWf> wf1 = std::make_unique<AsynWf>();
        wf1->AddStep(step1);
        wf1->AddStep(step2);
        try
        {
            wf1->Run();
            return true;
        }
        catch (AsynWfException we)
        {
            emit dataError("AddNetwork", "Error sending request:\n" + QString(we.what()));
            return false;
        }
    }
    else
    {
        qDebug() << "Unknown WiFi security";
        return false;
    }
}

bool NMDaemonClient::CheckAddNetworkResult(QJsonObject add_network_result, QString ssid)
{
    QJsonValue json_value;
    int netid = -1;

    if(!CheckSuccess(add_network_result))
    {
        emit errorWifiNetAdd(ssid, QString(QJsonDocument(add_network_result).toJson(QJsonDocument::Compact)));
        return false;
    }

    json_value = add_network_result.value(QString::fromStdString(JSON_PARAM_DATA));
    json_value = json_value.toObject().value("NETWORK");
    netid = json_value.toObject().value("network id").toString().toInt();
    if(netid >= 0)
    {
        emit successWifiNetAdd(ssid, netid);
        return true;
    }
    else
    {
        emit errorWifiNetAdd(ssid, QString(QJsonDocument(add_network_result).toJson(QJsonDocument::Compact)));
        return false;
    }
}

/*
void NMDaemonClient::cbWifiNetAdd(QString ifname, QString ssid)
{
    QJsonValue json_value;
    int netid = -1;
    if(!lastJsonReceived.empty())
    {
        json_value = lastJsonReceived.value(QString::fromStdString(JSON_PARAM_RESULT));
        if(json_value.toString().toStdString() == JSON_PARAM_SUCC)
        {
            json_value = lastJsonReceived.value(QString::fromStdString(JSON_PARAM_DATA));
            json_value = json_value.toObject().value("NETWORK");
            netid = json_value.toObject().value("network id").toString().toInt();
            lastJsonReceived = QJsonObject();
            checkDataResultSource = "cbWifiNetAdd";
            callbackFunctionSuccess = std::bind(&NMDaemonClient::cbSendSuccessWifiNetAdd, this, ssid, netid);
            SaveConfig(ifname);
        }
        else
        {
            emit errorWifiNetAdd(ssid, json_value.toString());
        }
    }
    else
    {
        emit errorWifiNetAdd(ssid, QString::fromStdString(JSON_PARAM_ERR));
    }
}
*/

// Used code from trueos-utils-qt5 QString NetworkInterface::parseWifiSecurity( QString caps, QString etc )
QString NMDaemonClient::GetWifiNetworkSecurity(QString caps, QString ies) const
{
    bool isDisabled = !caps.contains("P") && caps.contains("ES");
    bool isWEP = caps.contains("EP");
    bool isWPA = ies.contains("WPA");
    bool isWPA2 = ies.contains("RSN");
    QString securityType;

    // TODO: detect more security types (RADIUS etc.)
    if(isDisabled)
    {
      securityType = WIFI_SECURITY_OPEN;
    }
    else if(isWPA2)
    {
      securityType = WIFI_SECURITY_WPA2_PSK;
    }
    else if(isWPA)
    {
      securityType = WIFI_SECURITY_WPA_PSK;
    }
    else if(isWEP)
    {
      securityType = WIFI_SECURITY_WEP;
    }
    else
    {
      securityType = WIFI_SECURITY_ERROR;
    }
    return securityType;
}

bool NMDaemonClient::SaveConfig(QString ifname)
{
    QString req_string = QString::asprintf(CMD_WPA_SAVE.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "SaveConfig");
}

bool NMDaemonClient::CheckSuccess(QJsonObject data)
{
    if(!data.empty())
    {
        QJsonValue json_value = data.value(QString::fromStdString(JSON_PARAM_RESULT));
        if(json_value.toString().toStdString() == JSON_PARAM_SUCC)
        {
            return true;
        }
    }
    return false;
}

void NMDaemonClient::slotCheckDataResult(QJsonObject data)
{
    disconnect(this, &NMDaemonClient::dataReady, this, &NMDaemonClient::slotCheckDataResult);
    QString src = checkDataResultSource;
    checkDataResultSource = "";
    if(CheckSuccess(data))
    {
        qDebug() << "SUCCESS received from " << src;
        if(callbackFunctionSuccess != nullptr)
        {
            std::function<void()> cb = callbackFunctionSuccess;
            callbackFunctionSuccess = nullptr;
            cb();
        }
        else
        {
            emit dataSuccess(QJsonDocument(data).toJson(QJsonDocument::Compact), src);
        }
    }
    else
    {
        qDebug() << "ERROR received from " << src;
        if(callbackFunctionError != nullptr)
        {
            std::function<void()> cb = callbackFunctionError;
            callbackFunctionError = nullptr;
            cb();
        }
        else
        {
            emit dataError(src, QJsonDocument(data).toJson(QJsonDocument::Compact));  // C6: (source, message), like every other dataError
        }
    }
}

QString NMDaemonClient::GetIPv4Address(QString ifname)
{
    QJsonObject json_object;
    QJsonValue json_value;
    QString addr = "";
    QString req_string = QString::asprintf(CMD_GET_IPV4_ADDRESS.c_str(), ifname.toStdString().c_str());
    QJsonObject ret_object = AsyncSendCommandGetResult(req_string, "GetIPv4Address");
    if(ret_object.empty())
        return addr;

    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA));
    json_object = json_value.toObject();
    if(!json_object.empty())
    {
        json_value = json_object.value(QString::fromStdString(JSON_PARAM_IPV4_ADDR));
        addr = json_value.toString();
    }
    return addr;
}

bool NMDaemonClient::IsDhcp4Enabled(QString ifname)
{
    QJsonObject json_object;
    QJsonValue json_value;
    QString str_status;
    bool status = false;
    QString req_string = QString::asprintf(CMD_GET_IPV4_DHCP_STATUS.c_str(), ifname.toStdString().c_str());
    QJsonObject ret_object = AsyncSendCommandGetResult(req_string, "IsDhcp4Enabled");
    if(ret_object.empty())
        return status;

    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA));
    json_object = json_value.toObject();
    if(!json_object.empty())
    {
        json_value = json_object.value(QString::fromStdString(JSON_DATA_DHCP_STATUS));
        str_status = json_value.toString();
        if(str_status.toStdString()==JSON_DATA_ENABLED)
            status = true;
    }
    return status;
}

QJsonObject NMDaemonClient::AsyncSendCommandGetResult(QString command, QString source)
{
    QJsonObject ret_object = QJsonObject();
    QJsonObject req_object = QJsonDocument::fromJson(command.toUtf8()).object();
    auto step1 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object); },
            [this](QJsonObject jobj){ return CheckSuccess(jobj); },
            source.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    try
    {
        if(!step1->Run())
        {
            qDebug() << "AsyncSendCommandGetResult: Command failed: " << command;
            return ret_object;
        }
    }
    catch (AsynStepException se)
    {
        qDebug() << "AsyncSendCommandGetResult: Command " << command << " failed: " << QString(se.what());
        return ret_object;
    }
    ret_object = step1->GetData();
    return ret_object;
}

bool NMDaemonClient::AsyncSendCommand(QString command, QString source)
{
    QJsonObject req_object = QJsonDocument::fromJson(command.toUtf8()).object();
    auto step1 = std::make_shared<AsynStep<QJsonObject>>
    (
        [&](){ return AsyncSendRequest(req_object); },
        [this](QJsonObject jobj){ return CheckSuccess(jobj); },
        source.toStdString(),
        [](){ QCoreApplication::processEvents(); },
        200
    );
    std::unique_ptr<AsynWf> wf1 = std::make_unique<AsynWf>();
    wf1->AddStep(step1);
    try
    {
        wf1->Run();
        emit dataSuccess(QJsonDocument(req_object).toJson(QJsonDocument::Compact), source);
        return true;
    }
    catch (AsynWfException we)
    {
        emit dataError(source, "Error sending request:\n" + QString(we.what()) + "\nRequest was:\n" + QJsonDocument(req_object).toJson(QJsonDocument::Compact));
        return false;
    }
}

/*
bool NMDaemonClient::sendCommand(QString command, QString source)
{
    QJsonObject req_object = QJsonDocument::fromJson(command.toUtf8()).object();
    lastJsonReceived = QJsonObject();
    checkDataResultSource = source;
    connect(this, &NMDaemonClient::dataReady, this, &NMDaemonClient::slotCheckDataResult);
    if(!sendRequest(req_object))
    {
        return false;
    }
    return true;
}
*/

bool NMDaemonClient::SetIPv4Address(QString ifname, QString address, QString mask)
{
    QString req_string = QString::asprintf(CMD_SET_IPV4_ADDRESS.c_str(),
                                                ifname.toStdString().c_str(),
                                                address.toStdString().c_str(),
                                                mask.toStdString().c_str() );
    return AsyncSendCommand(req_string, "SetIPv4Address");
}

bool NMDaemonClient::AddIPv4Address(QString ifname, QString address, QString mask)
{
    QString req_string = QString::asprintf(CMD_ADD_IPV4_ADDRESS.c_str(),
                                                ifname.toStdString().c_str(),
                                                address.toStdString().c_str(),
                                                mask.toStdString().c_str() );
    return AsyncSendCommand(req_string, "AddIPv4Address");
}

bool NMDaemonClient::RemoveIPv4Address(QString ifname, QString address, QString mask)
{
    QString req_string = QString::asprintf(CMD_REMOVE_IPV4_ADDRESS.c_str(),
                                                ifname.toStdString().c_str(),
                                                address.toStdString().c_str(),
                                                mask.toStdString().c_str() );
    return AsyncSendCommand(req_string, "RemoveIPv4Address");
}

bool NMDaemonClient::EnableInterface(QString ifname)
{
    QString req_string = QString::asprintf(CMD_SET_IF_ENABLE.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "EnableInterface");
}

bool NMDaemonClient::DisableInterface(QString ifname)
{
    QString req_string = QString::asprintf(CMD_SET_IF_DISABLE.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "DisableInterface");
}

bool NMDaemonClient::EnableDhcp4(QString ifname)
{
    QString req_string = QString::asprintf(CMD_SET_IPV4_DHCP_ENABLE.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "EnableDhcp4");
}

bool NMDaemonClient::DisableDhcp4(QString ifname)
{
    QString req_string = QString::asprintf(CMD_SET_IPV4_DHCP_DISABLE.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "DisableDhcp4");
}

bool NMDaemonClient::ResetWpa(QString ifname)
{
    QString req_string = QString::asprintf(CMD_WPA_RESET.c_str(), ifname.toStdString().c_str());
    return AsyncSendCommand(req_string, "ResetWpa");
}

bool NMDaemonClient::SetNetworkEnabled(QString ifname, int netid, bool is_enabled)
{
    QString req_string;
    if(is_enabled)
        req_string = QString::asprintf(CMD_WPA_ENABLE_NETWORK.c_str(), ifname.toStdString().c_str(), netid);
    else
        req_string = QString::asprintf(CMD_WPA_DISABLE_NETWORK.c_str(), ifname.toStdString().c_str(), netid);
    return AsyncSendCommand(req_string, "SetNetworkEnabled");
}

bool NMDaemonClient::SetNetworkPriority(QString ifname, int netid, int priority)
{
    QString req_string = QString::asprintf(CMD_WPA_SET_NETWORK_PRI.c_str(), ifname.toStdString().c_str(), netid, priority);
    return AsyncSendCommand(req_string, "SetNetworkPriority");
}

bool NMDaemonClient::SetNetworkSsid(QString ifname, int netid, QString ssid)
{
    QString req_string = QString::asprintf(CMD_WPA_SET_NETWORK_SSID.c_str(), ifname.toStdString().c_str(), netid, ssid.toStdString().c_str());
    return AsyncSendCommand(req_string, "SetNetworkSsid");
}

bool NMDaemonClient::SetNetworkBssid(QString ifname, int netid, QString bssid)
{
    if(bssid=="any")
        bssid="00:00:00:00:00:00";
    QString req_string = QString::asprintf(CMD_WPA_SET_NETWORK_BSSID.c_str(), ifname.toStdString().c_str(), netid, bssid.toStdString().c_str());
    return AsyncSendCommand(req_string, "SetNetworkBssid");
}

bool NMDaemonClient::RemoveNetwork(QString ifname, int netid)
{
    QString req_string = QString::asprintf(CMD_WPA_REMOVE_NETWORK.c_str(), ifname.toStdString().c_str(), netid);
    return AsyncSendCommand(req_string, "RemoveNetwork");
}

bool NMDaemonClient::RemoveNetworkAndSave(QString ifname, int netid)
{
    QString req_string1 = QString::asprintf(CMD_WPA_REMOVE_NETWORK.c_str(), ifname.toStdString().c_str(), netid);
    QJsonObject req_object1 = QJsonDocument::fromJson(req_string1.toUtf8()).object();
    QString source1 = "RemoveNetwork";
    QString req_string2 = QString::asprintf(CMD_WPA_SAVE.c_str(), ifname.toStdString().c_str());
    QJsonObject req_object2 = QJsonDocument::fromJson(req_string2.toUtf8()).object();
    QString source2 = "SaveConfig";

    auto step1 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object1); },
            [this](QJsonObject jobj){ return CheckSuccess(jobj); },
            source1.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    auto step2 = std::make_shared<AsynStep<QJsonObject>>
        (
            [&](){ return AsyncSendRequest(req_object2); },
            [this](QJsonObject jobj){ return CheckSuccess(jobj); },
            source2.toStdString(),
            [](){ QCoreApplication::processEvents(); },
            200
        );
    std::unique_ptr<AsynWf> wf1 = std::make_unique<AsynWf>();
    wf1->AddStep(step1);
    wf1->AddStep(step2);
    try
    {
        wf1->Run();
        return true;
    }
    catch (AsynWfException we)
    {
        emit dataError("RemoveNetworkAndSave", "Error sending request:\n" + QString(we.what()));
        return false;
    }
}

QPair<QString, QString> NMDaemonClient::GetRouteDefault4()
{
    QJsonObject json_object;
    QJsonValue json_value;
    QJsonArray json_array;
    QPair<QString, QString> def_route;  // ifname, ip4_address
    QString def_route_addr4 = "";
    QString ifname = "";
    QString req_string = QString::fromStdString(CMD_ROUTE_GET_DEFAULT);
    QJsonObject ret_object = AsyncSendCommandGetResult(req_string, "GetRouteDefault");
    if(ret_object.empty())
    {
        return QPair<QString, QString>("", "");
    }
    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA));
    json_object = json_value.toObject();
    json_value = json_object.value(QString::fromStdString(JSON_PARAM_IPV4_GW));
    def_route_addr4 = json_value.toString();
    if(def_route_addr4.isEmpty())
    {
        return QPair<QString, QString>("", "");
    }

    req_string = QString::fromStdString(CMD_ROUTES_LIST);
    ret_object = AsyncSendCommandGetResult(req_string, "GetRouteDefault");
    if(ret_object.empty())
    {
        return QPair<QString, QString>("", "");
    }
    json_value = ret_object.value(QString::fromStdString(JSON_PARAM_DATA));
    json_object = json_value.toObject();
    json_value = json_object.value(QString::fromStdString(JSON_PARAM_ROUTES));
    json_array = json_value.toArray();
    foreach (const QJsonValue &v, json_array)   // Loop routes array
    {
        if(!v.toObject().value(QString::fromStdString(JSON_PARAM_UP)).toBool())
            continue;
        ifname = v.toObject().value(QString::fromStdString(JSON_PARAM_IF_NAME)).toString();
        if(ifname.isEmpty())
            continue;
        QJsonArray json_array1 = v.toObject().value(QString::fromStdString(JSON_PARAM_ADDRESSES)).toArray();
        foreach (const QJsonValue &v1, json_array1) // Loop addresses array
        {
            if(v1.toObject().value(QString::fromStdString(JSON_PARAM_ADDR_TYPE))=="ROUTE")
            {
                QJsonObject json_route = v1.toObject().value("ROUTE").toObject();
                if(json_route.value(QString::fromStdString(JSON_PARAM_IPV4_ADDR))!="0.0.0.0")
                    continue;
                if(json_route.value(QString::fromStdString(JSON_PARAM_IPV4_GW))==def_route_addr4)
                {
                    QJsonArray json_array2 = json_route.value(QString::fromStdString(JSON_PARAM_FLAGS)).toArray();
                    foreach (const QJsonValue &v2, json_array2)
                    {
                        if(v2.toString()==QString::fromStdString(JSON_PARAM_UP))
                            return QPair<QString, QString>(ifname, def_route_addr4);
                    }
                }
            }
        }
    }
    return QPair<QString, QString>("", "");
}

bool NMDaemonClient::SetDefaultGateway4(QString ip4_gateway)
{
    QString req_string = QString::asprintf(CMD_ROUTE_SET_DEFAULT.c_str(), ip4_gateway.toStdString().c_str());
    return AsyncSendCommand(req_string, "SetDefaultGateway4");
}

QJsonObject NMDaemonClient::GetJsonForRcConf(EthernetConfigData* eth_config_data)
{
    QJsonObject eth_rc_config;
    QJsonArray interfaces;
    QJsonObject interface;
    QJsonArray addresses;
    QJsonObject address;
    if(eth_config_data == nullptr)
        return eth_rc_config;
/*
{
  "INTERFACES": [
    {
      "ADDRESSES": [
        {
          "IPV4 ADDRESS": "192.168.212.216",
          "IPV4 GATEWAY": "192.168.212.1",
          "IPV4 SUBNET MASK": "255.255.255.0",
          "PRIMARY": true
        },
        {
          "IPV4 ADDRESS": "10.2.0.253",
          "IPV4 SUBNET MASK": "255.255.240.0"
        }
      ],
      "INTERFACE NAME": "em0"
    }
  ]
}
{
  "INTERFACES": [
    {
      "ADDRESSES": [
        {
          "IPV4 ADDRESS": "DHCP"
        }
      ],
      "INTERFACE NAME": "em0"
    }
  ]
}
*/
    if(eth_config_data->isIpv4Static)
    {
        address[QString::fromStdString(JSON_PARAM_IPV4_ADDR)] = eth_config_data->ipv4Address;
        address[QString::fromStdString(JSON_PARAM_IPV4_MASK)] = eth_config_data->ipv4Mask;
        if(!eth_config_data->ipv4Gateway.isEmpty())
            address[QString::fromStdString(JSON_PARAM_IPV4_GW)] = eth_config_data->ipv4Gateway;
        address[QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)] = true;
        addresses.push_back(address);

        foreach(const auto &alias, *(eth_config_data->ipv4Aliases))
        {
            address = QJsonObject();
            address[QString::fromStdString(JSON_PARAM_IPV4_ADDR)] = alias.split("/").value(0).trimmed();
            address[QString::fromStdString(JSON_PARAM_IPV4_MASK)] = alias.split("/").value(1).trimmed();
            addresses.push_back(address);
        }
    }
    else
    {
        address = QJsonObject();
        address[QString::fromStdString(JSON_PARAM_IPV4_ADDR)] = QString::fromStdString(JSON_PARAM_DHCP);
        address[QString::fromStdString(JSON_PARAM_ADDR_PRIMARY)] = true;
        addresses.push_back(address);
    }

    interface[QString::fromStdString(JSON_PARAM_IF_NAME)] = eth_config_data->ifName;
    interface[QString::fromStdString(JSON_PARAM_ADDRESSES)] = addresses;
    interfaces.push_back(interface);
    eth_rc_config[QString::fromStdString(JSON_PARAM_INTERFACES)] = interfaces;

    return eth_rc_config;
}

bool NMDaemonClient::SetRcConfEthernet(EthernetConfigData* eth_config_data)
{
    if(eth_config_data == nullptr)
        return false;
    QJsonObject json_data = GetJsonForRcConf(eth_config_data);
    QJsonDocument json_data_doc(json_data);
    QString req_string = QString::asprintf(CMD_RCCONF_WRITE.c_str(), json_data_doc.toJson(QJsonDocument::Compact).toStdString().c_str());
    return AsyncSendCommand(req_string, "SetRcConfEthernet");
}

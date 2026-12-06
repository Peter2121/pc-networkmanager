 
#include <err.h>

#include <qtimer.h>
#include <QTranslator>
#include <QDebug>
#include <QFile>
#include <qtextcodec.h>
#include <QApplication>
#include <QLocale>
#include <QTextCodec>
#include <QSignalSpy>
#include <QMessageBox>

#include <NetworkTray.h>
#include <unistd.h>

#include "../NMDaemonClient/nmdaemoncheckstatus.h"
#include "../NMDaemonClient/nmdaemonspy.h"
#include "../backend/backend-network.h"

#define PREFIX QString("/usr/local")

bool PICOSESSION = false;

// TODO: get the filter list from config file
static const QStringList DEVICE_FILTER = { "vboxnet" };

int  main(int argc, char *argv[]) {

    QString dev, dev_status, str_value;
    QStringList devs;
    QJsonValue json_value;
    QJsonObject json_object;
    QJsonArray json_array;
    NMDaemonCheckStatus* nmd_status;
    QApplication a(argc, argv);
    nmd_status = new NMDaemonCheckStatus();
    // Runs the first full refresh synchronously (M2: the sleep(2) that
    // followed it was useless)
    nmd_status->StartMonitoring();
    QJsonArray if_status = nmd_status->getLastIfStatus();
    if(!if_status.empty())
    {
        foreach (const QJsonValue &v, if_status)
        {
            json_object = v.toObject();
            json_value = json_object.value("INTERFACE NAME");
            dev = json_value.toString();
            // M2: a wireless interface always gets a tray, whatever its media
            // state - nmdaemon omits STATUS when the media state is unknown,
            // and such a wlan used to get no tray at all
            const bool is_wifi = dev.startsWith("wlan");
            json_value = json_object.value("STATUS");
            str_value = json_value.toString();
            if( !is_wifi && (str_value!="ACTIVE") && (str_value!="ASSOCIATED") && (str_value!="NO_CARRIER"))
                continue;
            json_value = json_object.value("MEDIA");
            str_value = json_value.toString();
            if( !is_wifi && !str_value.contains("Ethernet") )
                continue;
            bool filtered = false;
            for (const QString &prefix : DEVICE_FILTER) {
                if (dev.startsWith(prefix)) {
                    filtered = true;
                    break;
                }
            }
            if (filtered)
                continue;
            devs.push_back(dev);
        }
    }
    QStringList wifi = devs.filter("wlan");
    qDebug() << "Found Devices:" << devs << wifi;

   bool ready = false;
   for(int i=0; i<60 && !ready; i++){
      ready = QSystemTrayIcon::isSystemTrayAvailable();
      if(!ready){
        sleep(10); //don't worry about stopping event handling - nothing running yet
      }
   }
   if(!ready){
     qDebug() << "Could not find any available system tray after 10 seconds: exiting....";
     return 1;
   }
   
   QTranslator translator;
   QLocale mylocale;
   QString langCode = mylocale.name();
   if ( ! QFile::exists( PREFIX + "/share/trueos/i18n/NetworkTray_" + langCode + ".qm" ) )
     langCode.truncate(langCode.indexOf("_"));
   translator.load( QString("NetworkTray_") + langCode, PREFIX + "/share/trueos/i18n/" );
   a.installTranslator( &translator );
   qDebug() << "Locale:" << langCode;
   QTextCodec::setCodecForLocale( QTextCodec::codecForName("UTF-8") ); //Force Utf-8 compliance
   QApplication::setQuitOnLastWindowClosed(false);
   NetworkTray *tray = nullptr;

   // W8: errors of the shared nmdaemon client are shown once, here. Every tray
   // used to connect its own handler, so each error box came once per tray.
   QObject::connect(nmd_status, &NMDaemonClient::dataError, &a, [](QString source, QString message) {
       QMessageBox::critical(nullptr, QObject::tr("Error from %1").arg(source), message);
   });

   for(auto d : devs)
   {
       qDebug() << "Starting NetworkTray for device " << d;
       tray = new NetworkTray(nmd_status);
       tray->programInit(d);
   }

   return a.exec();
}

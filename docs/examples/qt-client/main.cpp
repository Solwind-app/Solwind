// A small solwindd client in C++ (QtDBus). It only reads: the CPU temperature and the fans once, then every change of
// the fans until Ctrl+C. Changing something is one call, e.g. 15 minutes of max fan (left out here on purpose):
//     QDBusInterface(service, "/solwind/Fans", "solwind.Fans").call("SetBoost", qlonglong(15));
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QTextStream>

static const QString service = QStringLiteral("solwind.Daemon");

// aa{sv} (a list of maps, e.g. the Fans property) as Qt values
static QList<QVariantMap> maps(const QVariant &v)
{
    QList<QVariantMap> out;
    const QDBusArgument arg = v.value<QDBusArgument>();
    arg.beginArray();
    while (!arg.atEnd()) {
        QVariantMap m;
        arg >> m;
        out << m;
    }
    arg.endArray();
    return out;
}

static void showFans(const QVariant &fans)
{
    QTextStream out(stdout);
    int i = 0;
    for (const QVariantMap &f : maps(fans))
        out << "  fan " << i++ << " " << f.value("name").toString() << ": " << f.value("current").toDouble() << "% ("
            << (f.value("auto").toBool() ? "automatic" : "driven by Solwind") << "), " << f.value("rpm").toDouble()
            << " RPM\n";
    out.flush();
}

class Watcher : public QObject
{
    Q_OBJECT
public slots:
    // org.freedesktop.DBus.Properties.PropertiesChanged of /solwind/Fans
    void changed(const QString &iface, const QVariantMap &props, const QStringList &)
    {
        if (iface == QLatin1String("solwind.Fans") && props.contains("Fans")) showFans(props.value("Fans"));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QDBusConnection bus = QDBusConnection::sessionBus();
    QTextStream out(stdout);
    if (!bus.interface()->isServiceRegistered(service)) {
        out << "solwindd isn't running (start it: solwind start)\n";
        return 1;
    }
    QDBusInterface daemon(service, "/solwind", "solwind.Daemon", bus);
    QDBusInterface fans(service, "/solwind/Fans", "solwind.Fans", bus);
    QDBusInterface sensors(service, "/solwind/Sensors", "solwind.Sensors", bus);
    // ApiVersion came with API 2: without it, it is API 1 (Solwind 1.0.0)
    const QVariant api = daemon.property("ApiVersion");
    out << "solwindd " << daemon.property("Version").toString() << " (API " << (api.isValid() ? api.toUInt() : 1u)
        << "), CPU " << sensors.property("Cpu").toDouble() << " °C\n";
    out.flush();
    // (a property of a complex type comes through org.freedesktop.DBus.Properties.Get)
    QDBusInterface props(service, "/solwind/Fans", "org.freedesktop.DBus.Properties", bus);
    const QDBusMessage r = props.call("Get", "solwind.Fans", "Fans");
    if (r.type() == QDBusMessage::ReplyMessage) showFans(r.arguments().value(0).value<QDBusVariant>().variant());
    Watcher w;
    bus.connect(service, "/solwind/Fans", "org.freedesktop.DBus.Properties", "PropertiesChanged", &w,
                SLOT(changed(QString,QVariantMap,QStringList)));
    return app.exec();
}

#include "main.moc"

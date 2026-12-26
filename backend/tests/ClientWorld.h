#pragma once

// For the tests of solwindd's clients: a fake world with two fans of a JSON plugin (no plugin of Solwind-plugins needed),
// and a real solwindd in it. On a private bus only: check privateBus() first.
#include "TestEnv.h"
#include "client/Api.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>

#include <memory>

class ClientWorld : public FakeWorld
{
public:
    const QString hw = sysRoot() + QStringLiteral("/sys/class/hwmon/hwmon7");

    ClientWorld()
    {
        hwmon(0, "coretemp", { { 1, "Package id 0", "52000\n" } });
        writeAt(hw + QStringLiteral("/name"), "jfan\n");
        writeAt(hw + QStringLiteral("/pwm1_enable"), "2\n");
        writeAt(hw + QStringLiteral("/pwm1"), "0\n");
        writeAt(hw + QStringLiteral("/pwm2"), "0\n");
        // Untested, and marked as being tried on this laptop: so it writes
        pluginPath = cct() + QStringLiteral("/plugins");
        writeAt(pluginPath + QStringLiteral("/Test/jfan.plugin.json"), R"({"solwind": 1, "id": "Test/jfan", "kind": "fan", "version": "1",
            "fan": {"trust": "untested", "hwmon": {"name": "jfan"}, "mode": {"file": "pwm1_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "CPU Fan", "pwm": "pwm1"}, {"name": "GPU Fan", "pwm": "pwm2"}], "minPercent": 20}})");
        writeAt(pluginPath + QStringLiteral("/Test/jfan.testing"), "");
    }

    static bool privateBus()
    {
        const QString addr = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
        return qEnvironmentVariable("SOLWIND_TEST_PRIVATE_BUS") == u"1" && !addr.isEmpty()
            && !addr.contains(qEnvironmentVariable("XDG_RUNTIME_DIR") + QStringLiteral("/bus"));
    }
    static bool nameOwned() { return QDBusConnection::sessionBus().interface()->isServiceRegistered(solwindapi::service); }

    QProcessEnvironment english() const
    {
        QProcessEnvironment e = env();
        for (const char *v : { "LC_ALL", "LC_MESSAGES", "SOLWIND_LANG" }) e.remove(QString::fromLatin1(v));
        e.insert(QStringLiteral("LANG"), QStringLiteral("en_US.UTF-8"));
        return e;
    }
    std::unique_ptr<QProcess> solwindd() const
    {
        auto p = std::make_unique<QProcess>();
        p->setProcessEnvironment(english());
        p->setProcessChannelMode(QProcess::ForwardedErrorChannel);
        p->start(QStringLiteral(SOLWINDD_PATH), QStringList());
        return p;
    }
    static void quit(QProcess &p)
    {
        QVERIFY(signalProcess(p, SIGTERM));
        QVERIFY(p.waitForFinished(8000));
        QTRY_VERIFY(!nameOwned());
    }
    static QByteArray read(const QString &f)
    {
        QFile x(f);
        return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray();
    }
};

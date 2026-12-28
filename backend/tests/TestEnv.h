#pragma once

// A fake world for the tests, all inside one temporary folder ($CCT): fake nbfc / systemctl / nvidia-smi / lspci
// (tests/fake, first in PATH), a fake /sys (SOLWIND_SYS), fake NBFC files (SOLWIND_NBFC_ROOT) and a settings folder
// (XDG_CONFIG_HOME). Nothing real is read or written.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include <csignal>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// A signal to that one process. Never kill(0, ...): a process that has gone has no id (0), and 0 means the whole
// process group - the test itself included
inline bool signalProcess(const QProcess &p, int signo)
{
    const qint64 pid = p.processId();
    return pid > 0 && ::kill(pid_t(pid), signo) == 0;
}

struct FakeFan {
    QString name;
    bool autoControl = true;
    double target = 30;
    bool critical = false;
};

class FakeWorld
{
public:
    QTemporaryDir dir;
    // Where solwindd started by a test loads plugins from (SOLWIND_PLUGIN_PATH): this build's, never your own
    // ~/.local/share/solwind/plugins; a folder without any for the tests of solwindd without plugins
    QString pluginPath = QStringLiteral(PLUGINS_DIR);

    FakeWorld()
    {
        QDir().mkpath(sysRoot() + QStringLiteral("/sys/class/hwmon"));
        QDir().mkpath(sysRoot() + QStringLiteral("/sys/bus/pci/devices"));
        QDir().mkpath(nbfcRoot() + QStringLiteral("/etc/nbfc"));
        QDir().mkpath(cct() + QStringLiteral("/cfg"));
        // (a runtime folder of its own: solwindd records the fans' hand-back there, never in the real one)
        QDir().mkpath(runtime());
        QFile::setPermissions(runtime(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        // The daemon reads <nbfcRoot>/etc/nbfc/nbfc.json, the fake nbfc writes $CCT/nbfc.json: one file
        write(QStringLiteral("nbfc.json"), "{\"SelectedConfigId\": \"TestA\"}");
        QFile::link(cct() + QStringLiteral("/nbfc.json"), nbfcRoot() + QStringLiteral("/etc/nbfc/nbfc.json"));
        write(QStringLiteral("saved.json"), "{\"TargetFanSpeeds\": []}");
        // What the fake nbfc saves when it stops is what the daemon reads as /var/lib/nbfc/state.json
        QDir().mkpath(nbfcRoot() + QStringLiteral("/var/lib/nbfc"));
        QFile::link(cct() + QStringLiteral("/saved.json"), nbfcRoot() + QStringLiteral("/var/lib/nbfc/state.json"));
        write(QStringLiteral("calls.log"), "");
        state(true, false, QStringLiteral("TestA"), 50, { { QStringLiteral("CPU Fan") }, { QStringLiteral("GPU Fan") } });
    }

    QString cct() const { return dir.path(); }
    QString sysRoot() const { return dir.path() + QStringLiteral("/root"); }
    QString nbfcRoot() const { return dir.path() + QStringLiteral("/nbfcroot"); }
    QString settingsHome() const { return dir.path() + QStringLiteral("/cfg"); }
    QString runtime() const { return dir.path() + QStringLiteral("/run"); }

    // $CCT/<name> (folders made as needed)
    void write(const QString &name, const QByteArray &text) const { writeAt(cct() + u'/' + name, text); }
    static void writeAt(const QString &path, const QByteArray &text)
    {
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(text);
    }
    QByteArray calls() const
    {
        QFile f(cct() + QStringLiteral("/calls.log"));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    int count(const QByteArray &what) const { return calls().count(what); }

    // The fake NBFC service's state ($CCT/state.json)
    void state(bool running, bool readOnly, const QString &config, double temp, const QList<FakeFan> &fans) const
    {
        QJsonArray fs;
        for (const FakeFan &f : fans)
            fs.append(QJsonObject{ { QStringLiteral("name"), f.name }, { QStringLiteral("auto"), f.autoControl }, { QStringLiteral("target"), f.target },
                                   { QStringLiteral("critical"), f.critical } });
        const QJsonObject s{ { QStringLiteral("running"), running }, { QStringLiteral("readOnly"), readOnly }, { QStringLiteral("config"), config },
                             { QStringLiteral("temp"), temp }, { QStringLiteral("ignoreAuto"), QJsonArray() }, { QStringLiteral("fans"), fs } };
        // Under the fake's lock, as its own writes are: a `nbfc set` the daemon still runs would otherwise save the
        // state it read before this one over it
        QFile lock(cct() + QStringLiteral("/lock"));
        QVERIFY(lock.open(QIODevice::WriteOnly) && ::flock(lock.handle(), LOCK_EX) == 0);
        write(QStringLiteral("state.json"), QJsonDocument(s).toJson());
    }

    // ---------- fake /sys ----------
    // hwmon<n> with a name, temperatures ({file number, label or "" for none, value text}) and fans ({number, rpm})
    struct Temp { int n; QByteArray label; QByteArray value; };
    struct Fan { int n; QByteArray rpm; };
    void hwmon(int n, const QByteArray &name, const QList<Temp> &temps, const QList<Fan> &fans = {}) const
    {
        const QString h = sysRoot() + QStringLiteral("/sys/class/hwmon/hwmon%1").arg(n);
        writeAt(h + QStringLiteral("/name"), name + '\n');
        for (const Temp &t : temps) {
            writeAt(h + QStringLiteral("/temp%1_input").arg(t.n), t.value);
            if (!t.label.isEmpty()) writeAt(h + QStringLiteral("/temp%1_label").arg(t.n), t.label + '\n');
        }
        for (const Fan &f : fans) writeAt(h + QStringLiteral("/fan%1_input").arg(f.n), f.rpm);
    }
    // A PCI device: vendor, class, runtime_status ("" = no file)
    void pci(const QString &addr, const QByteArray &vendor, const QByteArray &cls, const QByteArray &rs = {}) const
    {
        const QString d = sysRoot() + QStringLiteral("/sys/bus/pci/devices/") + addr;
        writeAt(d + QStringLiteral("/vendor"), vendor + '\n');
        writeAt(d + QStringLiteral("/class"), cls + '\n');
        if (!rs.isEmpty()) writeAt(d + QStringLiteral("/power/runtime_status"), rs + '\n');
    }

    // ---------- fake /proc (under the fake /sys's root) and DRM ----------
    // The /dev/dri nodes of a PCI device
    void drmNodes(const QString &addr, const QStringList &nodes) const
    {
        for (const QString &n : nodes) QDir().mkpath(sysRoot() + QStringLiteral("/sys/bus/pci/devices/") + addr + QStringLiteral("/drm/") + n);
    }
    // A file descriptor of process <pid>: what it links to, and what its fdinfo says
    void fd(int pid, int n, const QByteArray &target, const QByteArray &fdinfo) const
    {
        const QString p = sysRoot() + QStringLiteral("/proc/%1").arg(pid);
        QDir().mkpath(p + QStringLiteral("/fd"));
        const QByteArray link = QFile::encodeName(p + QStringLiteral("/fd/%1").arg(n));
        ::unlink(link.constData());
        QVERIFY(::symlink(target.constData(), link.constData()) == 0);
        writeAt(p + QStringLiteral("/fdinfo/%1").arg(n), fdinfo);
    }

    // ---------- environment ----------
    QProcessEnvironment env() const
    {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.insert(QStringLiteral("PATH"), QStringLiteral(FAKE_DIR) + u':' + e.value(QStringLiteral("PATH")));
        e.insert(QStringLiteral("CCT"), cct());
        e.insert(QStringLiteral("SOLWIND_SYS"), sysRoot());
        e.insert(QStringLiteral("SOLWIND_NBFC_ROOT"), nbfcRoot());
        e.insert(QStringLiteral("HOME"), cct() + QStringLiteral("/home"));      // (the plugin folder is in it)
        e.remove(QStringLiteral("XDG_DATA_HOME"));
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), settingsHome());
        e.insert(QStringLiteral("SOLWIND_PLUGIN_PATH"), pluginPath);
        e.insert(QStringLiteral("XDG_RUNTIME_DIR"), runtime());
        return e;
    }
    // Runs one of the fakes by its full path, never a real tool of the same name found on PATH
    int run(const QString &tool, const QStringList &args) const
    {
        QProcess p;
        p.setProcessEnvironment(env());
        p.start(QStringLiteral(FAKE_DIR) + u'/' + tool, args);
        if (!p.waitForFinished(5000)) {
            p.kill();
            p.waitForFinished();
            return -1;
        }
        return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    }
    // The same for code running inside the test process
    void applyToThisProcess() const
    {
        const QProcessEnvironment e = env();
        for (const QString &k : { QStringLiteral("PATH"), QStringLiteral("CCT"), QStringLiteral("SOLWIND_SYS"),
                                  QStringLiteral("SOLWIND_NBFC_ROOT"), QStringLiteral("XDG_CONFIG_HOME") })
            qputenv(k.toLocal8Bit().constData(), e.value(k).toLocal8Bit());
    }
};

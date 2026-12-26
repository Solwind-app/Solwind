#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

// The plugin catalog: every plugin of the Solwind-plugins repository with the commit it is installed at. Only reading
// one and what it says; which catalog is used is CatalogStore's.
namespace PluginTool {

// When a plugin fits this machine (read only). Every key given must hold; within a key, any one entry is enough.
struct Fits {
    QStringList programs;                 // on PATH (NBFC: nbfc)
    struct Led { QString name, driver; }; // /sys/class/leds/<name glob> whose device/driver is <driver> ("" = any)
    QList<Led> leds;
    QStringList paths;                    // exist (under /sys)
    QStringList vendors;                  // in the DMI sys_vendor (any case)
    QStringList hwmon;                    // /sys/class/hwmon/*/name
    bool newer = false;                   // it also asks for something only a newer Solwind knows
    bool empty() const { return programs.isEmpty() && leds.isEmpty() && paths.isEmpty() && vendors.isEmpty() && hwmon.isEmpty(); }
};

struct Entry {
    QString id, kind, description, tested, commit;
    QString needs;                        // the oldest Solwind it works with ("" = any)
    QString older;                        // the commit that came with this Solwind, if the newest one needs a newer one
    QString sha256;                       // a JSON plugin: of its file (a plugin that is built has none)
    Fits fits;
    // Root's fan helper runs the JSON fan plugins (solwind helper install); the others go into your home folder
    bool forHelper() const { return kind == QStringLiteral("fan") && !sha256.isEmpty(); }
    bool forThisSolwind() const;
    // What this Solwind can install ("": nothing)
    QString commitHere() const { return forThisSolwind() ? commit : older; }
};

struct Catalog {
    QString repository;                   // https:// (file:// in tests)
    qint64 serial = 0;                    // counts up with every published one (0: never published)
    QString date;                         // when it was published, yyyy-MM-dd ("" if not said)
    QList<Entry> plugins;
    QStringList skipped;                  // entries for a newer Solwind (a kind this one doesn't know): "<id>: <why>"
    const Entry *find(const QString &id) const;
};

bool validId(const QString &id);          // <Brand>/<name>: letters, digits, _ . + -; neither part starts with . or -
bool validCommit(const QString &commit);  // a full commit id: 40 lower-case hex digits
bool validRepository(const QString &url); // https://host/path or file:///path, nothing that could run a command
// Reads a catalog (version 1); false and why if anything in it is wrong (nothing of it is used then)
bool parseCatalog(const QByteArray &json, Catalog *out, QString *why);

// Does the plugin fit this machine? (`sysRoot`: "" = the real /sys, as SOLWIND_SYS)
enum class Fit { Unknown, Yes, No };
Fit fits(const Fits &f, const QString &sysRoot);
}

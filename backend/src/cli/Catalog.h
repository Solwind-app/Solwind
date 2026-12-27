#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

// The plugin catalog: every plugin of the Solwind-plugins repository with the commit it is installed at. Only reading
// one and what it says; which catalog is used is CatalogStore's.
namespace PluginTool {

// When a plugin fits this machine (read only). Every key given must hold; within a key, any one entry is enough.
// A key that was released keeps its shape: every Solwind there is reads the published catalog, and one that finds a key
// it knows with something else in it uses none of the catalog. A key it doesn't know it leaves out (newer).
struct Fits {
    QStringList programs;                 // on PATH (NBFC: nbfc)
    struct Led { QString name, driver; }; // /sys/class/leds/<name glob> whose device/driver is <driver> ("" = any)
    QList<Led> leds;
    QStringList paths;                    // exist (under /sys)
    QStringList vendors;                  // in the DMI sys_vendor (any case)
    QStringList hwmon;                    // /sys/class/hwmon/*/name
    // For a plugin that runs with one driver or another, or needs files only some kernels' driver has: either the hwmon
    // driver <hwmon> with every one of <files> in its folder, or <path> exists (under /sys). Solwind 1.2.0 doesn't know it
    struct Driver { QString hwmon; QStringList files; QString path; };
    QList<Driver> drivers;
    bool newer = false;                   // it also asks for something only a newer Solwind knows
    bool empty() const
    {
        return programs.isEmpty() && leds.isEmpty() && paths.isEmpty() && vendors.isEmpty() && hwmon.isEmpty() && drivers.isEmpty();
    }
};

struct Entry {
    QString id, kind, description, tested, commit;
    QString needs;                        // the oldest Solwind it works with ("" = any)
    QString older;                        // the commit that came with this Solwind, if the newest one needs a newer one
    QString sha256;                       // of its file ("": a fan service's, which the fan helper doesn't run)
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
    QStringList built;                    // ids it has only as C++ plugins of Solwind 1.2 or older: nothing for this one
    QStringList skipped;                  // entries for a newer Solwind (a kind this one doesn't know): "<id>: <why>"
    const Entry *find(const QString &id) const;
};

bool validCommit(const QString &commit);  // a full commit id: 40 lower-case hex digits
bool validRepository(const QString &url); // https://host/path or file:///path, nothing that could run a command
// Reads a catalog (version 1); false and why if anything in it is wrong (nothing of it is used then)
bool parseCatalog(const QByteArray &json, Catalog *out, QString *why);

// Does the plugin fit this machine? (`sysRoot`: "" = the real /sys, as SOLWIND_SYS)
enum class Fit { Unknown, Yes, No };
Fit fits(const Fits &f, const QString &sysRoot);
}

// solwind-plugin's checks (PluginTool.h): plugin ids, commit ids, repository addresses (nothing that could run a
// command), the catalog (every field checked, nothing used if anything is wrong), whether a plugin fits this machine
// (a fake /sys, a fake PATH), the installed plugins and their records. Solwind's own plugin-catalog.json is read too.
#include "TestEnv.h"
#include "cli/PluginTool.h"
#include "core/I18n.h"
#include "fan/JsonFanSpec.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QScopeGuard>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <QProcess>
#include <QTest>

#include <tuple>

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace PluginTool;

namespace {
const QString commit = u"8615713a0bb762d3045b06768661e9e14a467560"_s;
QByteArray catalogWith(const QByteArray &plugins, const QByteArray &repo = "https://github.com/a/b.git")
{
    return "{\"version\": 1, \"repository\": \"" + repo + "\", \"plugins\": [" + plugins + "]}";
}
QByteArray entry(QByteArray extra = {}, const QByteArray &id = "HP/x")
{
    // (every plugin of a list since 1.3.0 has one of the two: builtPlugins)
    if (!extra.contains("\"needs\"") && !extra.contains("\"sha256\"")) extra += ", \"needs\": \"1.0.0\"";
    return "{\"id\": \"" + id + "\", \"kind\": \"keyboard\", \"description\": \"d\", \"commit\": \"" + commit.toLatin1() + "\"" + extra + "}";
}
// Somebody at a terminal who answers a question once it is there
struct Typist : QIODevice
{
    explicit Typist(int terminal) : terminal(terminal) { open(QIODevice::WriteOnly); }
    qint64 readData(char *, qint64) override { return -1; }
    qint64 writeData(const char *said, qint64 n) override
    {
        if (QByteArrayView(said, n).contains("Type yes:")) return ::write(terminal, answer.constData(), size_t(answer.size())) > 0 ? n : -1;
        return n;
    }
    int terminal;
    QByteArray answer;
};
} // namespace

class TstCatalog : public QObject
{
    Q_OBJECT
private slots:
    void ids()
    {
        for (const char *ok : { "HP/hp-wmi-keyboard", "NBFC/nbfc", "A1/b_c.d+e-f" }) QVERIFY2(validPluginId(QString::fromLatin1(ok)), ok);
        for (const char *bad : { "", "HP", "HP/", "/x", "HP/a/b", "../x", "HP/..", "HP/.x", "-a/b", "a/-b", "HP/a b", "HP/a;b",
                                 "HP/a..b", "HP\\a", "HP/ä", "HP/a\n", "HP/a.plugin", "HP/a.plugin.json" })
            QVERIFY2(!validPluginId(QString::fromUtf8(bad)), bad);
    }
    void commits()
    {
        QVERIFY(validCommit(commit));
        for (const QString &bad : { QString(64, u'a'), commit.left(39), commit.left(12), commit.toUpper(), commit + u'0', QString(40, u'g'), QString() })
            QVERIFY2(!validCommit(bad), qPrintable(bad));
    }
    void repositories()
    {
        for (const char *ok : { "https://github.com/Solwind-app/Solwind-plugins.git", "file:///tmp/x/repo.git" })
            QVERIFY2(validRepository(QString::fromLatin1(ok)), ok);
        for (const char *bad : { "ext::sh -c touch% /tmp/x", "ssh://git@github.com/a/b", "git://github.com/a/b", "http://github.com/a/b",
                                 "https://user:pw@github.com/a/b", "https://github.com/a/b?x=1", "https://github.com/", "https:///a",
                                 "-uhttps://x/y", "file://host/x", "file:relative", "github.com/a/b", "https://github.com/a b",
                                 "https://github.com/a/b\nx", "" })
            QVERIFY2(!validRepository(QString::fromUtf8(bad)), bad);
    }
    void catalogs()
    {
        Catalog c;
        QString why;
        QVERIFY2(parseCatalog(catalogWith(entry(", \"tested\": \"t\", \"fits\": {\"programs\": [\"nbfc\"], "
                                                "\"leds\": [{\"name\": \"*::kbd_backlight\", \"driver\": \"hp-wmi\"}, {\"name\": \"x\"}], "
                                                "\"paths\": [\"/sys/devices/platform/hp-wmi/rgb_zones\"], \"vendors\": [\"HP\"]}")),
                              &c, &why), qPrintable(why));
        QCOMPARE(c.plugins.size(), 1);
        const Entry &e = c.plugins[0];
        QCOMPARE(e.id, u"HP/x"_s);
        QCOMPARE(e.tested, u"t"_s);
        QCOMPARE(e.fits.leds.size(), 2);
        QCOMPARE(e.fits.leds[0].driver, u"hp-wmi"_s);
        QCOMPARE(e.fits.leds[1].driver, QString());
        QVERIFY(c.find(u"HP/x"_s) && !c.find(u"HP/y"_s));

        const QList<QByteArray> bad{
            "not json", "[]", "{\"version\": 2, \"repository\": \"https://a/b\", \"plugins\": []}",
            "{\"version\": 1, \"plugins\": []}",
            catalogWith(entry(), "ext::sh -c x"), catalogWith(entry(), "ssh://git@github.com/a/b"),
            "{\"version\": 1, \"repository\": \"https://a/b\"}",
            catalogWith(entry({}, "HP/../x")), catalogWith(entry() + ", " + entry()),
            catalogWith(entry().replace("\"keyboard\"", "\"\"")), catalogWith(entry().replace(commit.toLatin1(), "8615713")),
            catalogWith(entry().replace("\"d\"", "\" \"")),
            catalogWith(entry(", \"fits\": []")), catalogWith(entry(", \"fits\": {\"programs\": []}")),
            catalogWith(entry(", \"fits\": {\"programs\": [\"/bin/sh\"]}")), catalogWith(entry(", \"fits\": {\"paths\": [\"/etc/passwd\"]}")),
            catalogWith(entry(", \"fits\": {\"paths\": [\"/sys/../etc\"]}")), catalogWith(entry(", \"fits\": {\"leds\": [{\"name\": \"a/b\"}]}")),
            catalogWith(entry(", \"fits\": {\"leds\": [{\"name\": \"x\", \"driver\": \"y\", \"run\": \"z\"}]}")),
            catalogWith(entry(", \"fits\": {\"leds\": [{\"name\": \"x\", \"driver\": 1}]}")),
            catalogWith(entry(", \"fits\": {\"hwmon\": [\"a/b\"]}")), catalogWith(entry(", \"sha256\": \"12\"")),
            catalogWith("3"),
        };
        for (const QByteArray &b : bad) {
            Catalog x;
            QVERIFY2(!parseCatalog(b, &x, &why), b.constData());
            QVERIFY(!why.isEmpty());
        }
        for (const char *drivers : { "{}", "[]", "[\"x\"]", "[{}]", "[{\"hwmon\": \"\"}]", "[{\"hwmon\": \"a/b\"}]", "[{\"files\": [\"x\"]}]",
                                     "[{\"hwmon\": \"x\", \"files\": []}]", "[{\"hwmon\": \"x\", \"files\": \"y\"}]",
                                     "[{\"hwmon\": \"x\", \"files\": [\"../y\"]}]", "[{\"hwmon\": \"x\", \"run\": \"z\"}]", "[{\"path\": \"/etc/passwd\"}]",
                                     "[{\"path\": \"/sys/../etc\"}]", "[{\"path\": \"/sys/x\", \"files\": [\"y\"]}]", "[{\"path\": \"/sys/x\", \"hwmon\": \"y\"}]" }) {
            Catalog x;
            QVERIFY2(!parseCatalog(catalogWith(entry(", \"fits\": {\"drivers\": " + QByteArray(drivers) + "}")), &x, &why), drivers);
            QVERIFY(!why.isEmpty());
        }
    }
    // What a published catalog has that Solwind's own doesn't need: its number and date, the oldest Solwind for a
    // plugin, and kinds of plugins a later Solwind has (left out, the others stay)
    void publishedCatalogs()
    {
        auto with = [](const QByteArray &head, const QByteArray &entries) { return catalogWith(entries).replace("{\"version\": 1,", "{\"version\": 1, " + head); };
        Catalog c;
        QString why;
        QVERIFY2(parseCatalog(with("\"serial\": 7, \"date\": \"2026-12-26\",", entry(", \"needs\": \"999.0.0\"") + ", "
                                       + entry({}, "HP/p").replace("keyboard", "printer") + ", " + entry(", \"needs\": \"1.0.0\"", "HP/y")),
                              &c, &why), qPrintable(why));
        QCOMPARE(c.serial, 7);
        QCOMPARE(c.date, u"2026-12-26"_s);
        QCOMPARE(c.plugins.size(), 2);
        QCOMPARE(c.skipped.size(), 1);
        QVERIFY(!c.find(u"HP/x"_s)->forThisSolwind());
        QVERIFY(c.find(u"HP/y"_s)->forThisSolwind());
        QVERIFY(parseCatalog(catalogWith(entry()), &c, &why) && c.serial == 0 && c.plugins[0].forThisSolwind());
        for (const char *head : { "\"serial\": -1,", "\"serial\": 1.5,", "\"serial\": \"7\",", "\"serial\": 1e300,", "\"date\": \"soon\"," })
            QVERIFY2(!parseCatalog(with(head, entry()), &c, &why), head);
        for (const char *needs : { "\"\"", "\"new\"", "2", "\"1.2.0; x\"" })
            QVERIFY2(!parseCatalog(catalogWith(entry(", \"needs\": " + QByteArray(needs))), &c, &why), needs);
    }
    // A list from before Solwind 1.3.0 still has C++ plugins (no checksum, no "needs"): nothing this Solwind could install, so
    // they aren't offered, and it says so instead of downloading one and failing
    void builtPlugins()
    {
        QTemporaryDir d;
        const QByteArray cpp = entry({}, "NBFC/nbfc").replace(", \"needs\": \"1.0.0\"", "");
        FakeWorld::writeAt(d.path() + u"/catalog.json"_s, catalogWith(entry() + ", " + cpp));
        Options o;
        o.catalog = d.path() + u"/catalog.json"_s;
        o.pluginDir = d.path() + u"/plugins"_s;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        I18n i18n;
        auto tool = [&](const QStringList &args, int code) {
            QString text;
            QTextStream out(&text);
            const int rc = run(args, o, i18n, out, out);
            out.flush();
            return rc == code ? text : u"<%1> "_s.arg(rc) + text;
        };
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(d.path() + u"/helper"_s));
        const auto unset = qScopeGuard([] { qunsetenv("SOLWIND_HELPER_PLUGINS"); });
        const QString why = u"NBFC/nbfc: the plugin list here still has the C++ plugin of an older Solwind, which this one doesn't use. A newer list has it as a JSON file"_s;
        QCOMPARE(tool({ u"install"_s, u"NBFC/nbfc"_s }, 1).trimmed(), why);
        QString list = tool({ u"list"_s }, 0);
        QVERIFY2(!list.contains(u"NBFC"_s) && list.contains(u"1 more in the list are C++ plugins of an older Solwind"_s), qPrintable(list));
        FakeWorld::writeAt(o.pluginDir + u"/NBFC/nbfc.so"_s, "x");
        QCOMPARE(tool({ u"update"_s }, 1).trimmed(), why);
        QVERIFY(QFile::exists(o.pluginDir + u"/NBFC/nbfc.so"_s));
        list = tool({ u"list"_s }, 0);
        QVERIFY2(list.contains(why) && !list.contains(u"solwind plugin remove"_s), qPrintable(list));
    }
    // A way to fit that only a later Solwind knows: the plugin stays in the list, nobody says whether it fits
    void fitsOfANewerSolwind()
    {
        Catalog c;
        QString why;
        QVERIFY2(parseCatalog(catalogWith(entry(", \"fits\": {\"moonPhase\": [\"full\"]}")), &c, &why), qPrintable(why));
        QCOMPARE(fits(c.plugins[0].fits, QString()), Fit::Unknown);
    }
    // A JSON fan plugin of the catalog (it has a checksum) is the fan helper's: the list says how it stands there and
    // which command it takes, update says when there is a newer one (root installs it, not this tool)
    void aFanPluginOfTheHelper()
    {
        QTemporaryDir d;
        const QString helper = d.path() + u"/helper"_s;
        const QByteArray json = R"({"solwind": 1, "id": "HP/x", "kind": "fan", "version": "1", "description": "x",
            "fan": {"trust": "untested", "hwmon": {"name": "hp"}, "mode": {"file": "pwm1_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "CPU", "pwm": "pwm1"}], "minPercent": 42}})";
        auto catalogOf = [&](const QByteArray &text) {
            FakeWorld::writeAt(d.path() + u"/catalog.json"_s, catalogWith(entry(", \"sha256\": \""
                + QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex() + "\"").replace("keyboard", "fan")));
        };
        Options o;
        o.catalog = d.path() + u"/catalog.json"_s;
        o.pluginDir = d.path() + u"/plugins"_s;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        I18n i18n;
        auto tool = [&](const QStringList &args, int code = 0) {
            QString outText, errText;
            QTextStream out(&outText), err(&errText);
            const int rc = run(args, o, i18n, out, err);
            out.flush();
            return rc == code ? outText : u"<%1> "_s.arg(rc) + errText;
        };
        auto row = [&] {
            const QJsonObject p = QJsonDocument::fromJson(tool({ u"list"_s, u"--json"_s }).toUtf8()).object().value(u"plugins"_s).toArray()[0].toObject();
            return p.value(u"state"_s).toString() + (p.value(u"helper"_s).toBool() ? u" helper"_s : QString());
        };
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(helper));
        const auto unset = qScopeGuard([] { qunsetenv("SOLWIND_HELPER_PLUGINS"); });
        catalogOf(json);
        QCOMPARE(row(), u"none helper"_s);
        QVERIFY(tool({ u"list"_s }).contains(u"not installed: solwind helper install HP/x"_s));
        FakeWorld::writeAt(helper + u"/HP/x.plugin.json"_s, json);
        QCOMPARE(row(), u"current helper"_s);
        QVERIFY(tool({ u"list"_s }).contains(u"installed for the fan helper, up to date"_s));
        QCOMPARE(tool({ u"update"_s }), u"Everything is up to date\n"_s);
        QCOMPARE(tool({ u"update"_s, u"HP/x"_s }), u"Everything is up to date\n"_s);
        catalogOf(QByteArray(json).replace("42", "45"));
        QCOMPARE(row(), u"update helper"_s);
        QVERIFY(tool({ u"list"_s }).contains(u"the catalog has another version (it replaces yours): solwind helper install HP/x"_s));
        QCOMPARE(tool({ u"update"_s }), u"HP/x: the catalog has another version than the fan helper (it replaces yours): solwind helper install HP/x\n"_s);
        QByteArray newer = QByteArray(json).replace("42", "45");
        FakeWorld::writeAt(d.path() + u"/catalog.json"_s, catalogWith(entry(", \"needs\": \"999.0\", \"sha256\": \""
            + QCryptographicHash::hash(newer, QCryptographicHash::Sha256).toHex() + "\"").replace("keyboard", "fan")));
        QCOMPARE(row(), u"current helper"_s);                    // (nothing this Solwind can put in)
        QVERIFY(tool({ u"list"_s }).contains(u"the newest one needs Solwind 999.0"_s));
        catalogOf(newer);
        // One in your own folder too: the helper's is the one that counts, and the row is about that
        FakeWorld::writeAt(o.pluginDir + u"/HP/x.plugin.json"_s, json);
        QCOMPARE(row(), u"update helper"_s);
        QFile::remove(helper + u"/HP/x.plugin.json"_s);
        QCOMPARE(row(), u"hand"_s);
    }
    // Solwind's own catalog: valid, every plugin says when it fits
    void solwindsCatalog()
    {
        QFile f(QStringLiteral(SOLWIND_SOURCE_APP_DIR) + u"/plugin-catalog.json"_s);
        QVERIFY(f.open(QIODevice::ReadOnly));
        Catalog c;
        QString why;
        QVERIFY2(parseCatalog(f.readAll(), &c, &why), qPrintable(why));
        QVERIFY(c.repository.startsWith(u"https://github.com/Solwind-app/"_s));
        QVERIFY(!c.plugins.isEmpty());
        for (const Entry &e : c.plugins) QVERIFY2(!e.fits.empty(), qPrintable(e.id));
        if (!c.built.isEmpty()) QSKIP("plugin-catalog.json is from before 1.3.0: a release takes the published catalog of Solwind-plugins");
    }
    void fitsThisMachine()
    {
        FakeWorld w;
        w.applyToThisProcess();                                 // (PATH: the fakes, nbfc among them)
        const QString sys = w.sysRoot() + u"/sys"_s;
        Fits f;
        QCOMPARE(fits(f, w.sysRoot()), Fit::Unknown);
        f.programs = { u"nbfc"_s };
        QCOMPARE(fits(f, w.sysRoot()), Fit::Yes);
        f.programs = { u"no-such-program-x"_s };
        QCOMPARE(fits(f, w.sysRoot()), Fit::No);

        Fits l;
        l.leds = { { u"*::kbd_backlight"_s, u"hp-wmi"_s } };
        QCOMPARE(fits(l, w.sysRoot()), Fit::No);
        QDir().mkpath(sys + u"/class/leds/hp::kbd_backlight/device"_s);
        QDir().mkpath(sys + u"/bus/platform/drivers/other"_s);
        QFile::link(sys + u"/bus/platform/drivers/other"_s, sys + u"/class/leds/hp::kbd_backlight/device/driver"_s);
        QCOMPARE(fits(l, w.sysRoot()), Fit::No);                 // another driver
        l.leds.append({ u"*::kbd_backlight"_s, QString() });
        QCOMPARE(fits(l, w.sysRoot()), Fit::Yes);                // any driver
        l.leds = { { u"*::kbd_zoned_backlight-*"_s, u"other"_s } };
        QCOMPARE(fits(l, w.sysRoot()), Fit::No);                 // the name

        Fits p;
        p.paths = { u"/sys/devices/platform/hp-wmi/rgb_zones"_s };
        QCOMPARE(fits(p, w.sysRoot()), Fit::No);
        QDir().mkpath(sys + u"/devices/platform/hp-wmi/rgb_zones"_s);
        QCOMPARE(fits(p, w.sysRoot()), Fit::Yes);
        p.vendors = { u"hp"_s };                                 // and the vendor too
        QCOMPARE(fits(p, w.sysRoot()), Fit::No);
        FakeWorld::writeAt(sys + u"/class/dmi/id/sys_vendor"_s, "HP\n");
        QCOMPARE(fits(p, w.sysRoot()), Fit::Yes);

        Fits h;
        h.hwmon = { u"asus_custom_fan_curve"_s };
        QCOMPARE(fits(h, w.sysRoot()), Fit::No);
        FakeWorld::writeAt(sys + u"/class/hwmon/hwmon77/name"_s, "asus_custom_fan_curve\n");
        QCOMPARE(fits(h, w.sysRoot()), Fit::Yes);
        h.newer = true;                                          // (and something this Solwind doesn't know)
        QCOMPARE(fits(h, w.sysRoot()), Fit::Unknown);
        h.hwmon = { u"other"_s };
        QCOMPARE(fits(h, w.sysRoot()), Fit::No);
    }
    // A plugin for two drivers needs only one of them, and a driver's name isn't enough where only some kernels' one has
    // the files
    void fitsOneOfItsDrivers()
    {
        FakeWorld w;
        const QString sys = w.sysRoot() + u"/sys"_s;
        Catalog c;
        QString why;
        QVERIFY2(parseCatalog(catalogWith(entry(", \"fits\": {\"vendors\": [\"Micro-Star\"], \"drivers\": ["
                                                "{\"hwmon\": \"wmi\", \"files\": [\"pwm1_enable\", \"pwm1_auto_point1_pwm\"]}, "
                                                "{\"hwmon\": \"plain\"}, {\"path\": \"/sys/devices/platform/ec/boost\"}]}")),
                              &c, &why), qPrintable(why));
        const auto fit = [&] { return fits(c.plugins[0].fits, w.sysRoot()); };
        FakeWorld::writeAt(sys + u"/class/dmi/id/sys_vendor"_s, "Micro-Star International Co., Ltd.\n");
        QCOMPARE(fit(), Fit::No);
        FakeWorld::writeAt(sys + u"/class/hwmon/hwmon77/name"_s, "wmi\n");
        FakeWorld::writeAt(sys + u"/class/hwmon/hwmon77/pwm1_enable"_s, "2\n");
        QCOMPARE(fit(), Fit::No);                                // (one of its files isn't there)
        FakeWorld::writeAt(sys + u"/class/hwmon/hwmon77/pwm1_auto_point1_pwm"_s, "90\n");
        QCOMPARE(fit(), Fit::Yes);
        FakeWorld::writeAt(sys + u"/class/dmi/id/sys_vendor"_s, "HP\n");
        QCOMPARE(fit(), Fit::No);                                // (what else is asked must hold too)
        FakeWorld::writeAt(sys + u"/class/dmi/id/sys_vendor"_s, "Micro-Star International Co., Ltd.\n");
        QVERIFY(QFile::remove(sys + u"/class/hwmon/hwmon77/pwm1_enable"_s));
        QCOMPARE(fit(), Fit::No);
        FakeWorld::writeAt(sys + u"/devices/platform/ec/boost"_s, "off\n");
        QCOMPARE(fit(), Fit::Yes);
        QVERIFY(QFile::remove(sys + u"/devices/platform/ec/boost"_s));
        FakeWorld::writeAt(sys + u"/class/hwmon/hwmon78/name"_s, "plain\n");
        QCOMPARE(fit(), Fit::Yes);
    }
    void installedPlugins()
    {
        QTemporaryDir d;
        const QString root = d.path();
        FakeWorld::writeAt(root + u"/HP/a.plugin.json"_s, "{}");
        FakeWorld::writeAt(root + u"/HP/a.json"_s, "{\"id\": \"HP/a\", \"commit\": \"c\", \"source\": \"catalog\", \"repository\": \"r\"}");
        FakeWorld::writeAt(root + u"/NBFC/nbfc.so"_s, "x");       // a C++ one of Solwind 1.2, installed by hand: no record
        FakeWorld::writeAt(root + u"/a/b/c.plugin.json"_s, "{}");          // too deep: not a plugin of the tool
        FakeWorld::writeAt(root + u"/top.plugin.json"_s, "{}");
        const QList<Installed> l = installed(root);
        QCOMPARE(l.size(), 2);
        QCOMPARE(l[0].id, u"HP/a"_s);
        QCOMPARE(l[0].commit, u"c"_s);
        QCOMPARE(l[0].source, u"catalog"_s);
        QCOMPARE(l[1].id, u"NBFC/nbfc"_s);
        QCOMPARE(l[1].source, QString());
        QVERIFY(l[1].old && !l[0].old);
        QVERIFY(l[0].enabled);
        FakeWorld::writeAt(root + u"/HP/a.disabled"_s, "");       // turned off
        QVERIFY(!installed(root)[0].enabled);
        QVERIFY(installed(root)[1].enabled);
    }
    // A JSON plugin from a local folder: checked as solwindd checks it, copied (nothing built), listed, removed
    void jsonPluginFromAFolder()
    {
        QTemporaryDir d;
        const QString src = d.path() + u"/src"_s, plugins = d.path() + u"/plugins"_s;
        FakeWorld::writeAt(src + u"/Test/kbd/kbd.plugin.json"_s, R"({"solwind": 1, "id": "Test/kbd", "kind": "keyboard",
            "version": "1.0.0", "keyboard": {"backend": "led-mono", "lights": "named", "name": "x::kbd_backlight"}})");
        FakeWorld::writeAt(src + u"/Test/bad/bad.plugin.json"_s, R"({"solwind": 1, "id": "Test/bad", "kind": "keyboard"})");
        Options o;
        o.pluginDir = plugins;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        QDir().mkpath(o.cacheDir);
        I18n i18n;
        QString outText, errText;
        QTextStream out(&outText), err(&errText);
        FakeWorld::writeAt(plugins + u"/Test/kbd.so"_s, "the C++ plugin it was before");
        QCOMPARE(run({ u"install"_s, u"--source"_s, src, u"Test/kbd"_s }, o, i18n, out, err), 0);
        QVERIFY2(QFileInfo::exists(plugins + u"/Test/kbd.plugin.json"_s), qPrintable(errText));
        QVERIFY(!QFileInfo::exists(plugins + u"/Test/kbd.so"_s));     // (only one of them can be loaded)
        const QList<Installed> l = installed(plugins);
        QCOMPARE(l.size(), 1);
        QCOMPARE(l[0].id, u"Test/kbd"_s);
        QCOMPARE(l[0].source, u"local"_s);
        QCOMPARE(run({ u"install"_s, u"--source"_s, src, u"Test/bad"_s }, o, i18n, out, err), 1);
        QVERIFY(errText.contains(u"isn't a valid JSON plugin: the file: \"version\" is missing"_s));
        QVERIFY(!QFileInfo::exists(plugins + u"/Test/bad.plugin.json"_s));
        // One too big is said to be, not cut off and called broken
        FakeWorld::writeAt(src + u"/Test/big/big.plugin.json"_s, R"({"solwind": 1, "id": "Test/big", "kind": "keyboard",
            "version": "1.0.0", "keyboard": {"backend": "led-mono", "lights": "named", "name": "x::kbd_backlight"}})" + QByteArray(256 * 1024, ' '));
        errText.clear();
        QCOMPARE(run({ u"install"_s, u"--source"_s, src, u"Test/big"_s }, o, i18n, out, err), 1);
        QVERIFY2(errText.contains(u"bigger than 256 KiB"_s), qPrintable(errText));
        QCOMPARE(run({ u"disable"_s, u"Test/kbd"_s }, o, i18n, out, err), 0);
        QVERIFY(!installed(plugins)[0].enabled);
        QCOMPARE(run({ u"remove"_s, u"Test/kbd"_s }, o, i18n, out, err), 0);
        QVERIFY(installed(plugins).isEmpty());
    }
    // solwind plugins (and --json, the window's Plugins page) shows the fan helper's plugins, and that an installed fan
    // plugin of the user's folder comes after them for the fans (turning it on doesn't make it drive the fans)
    void listShowsTheFanHelper()
    {
        QTemporaryDir d;
        const QString plugins = d.path() + u"/plugins"_s, helper = d.path() + u"/helper"_s;
        FakeWorld::writeAt(d.path() + u"/catalog.json"_s,
                           catalogWith(entry({}, "NBFC/nbfc").replace("keyboard", "fan") + ", " + entry({}, "HP/k")));
        FakeWorld::writeAt(plugins + u"/NBFC/nbfc.so"_s, "x");
        FakeWorld::writeAt(plugins + u"/NBFC/nbfc.disabled"_s, "");
        FakeWorld::writeAt(plugins + u"/HP/k.plugin.json"_s, "{}");
        FakeWorld::writeAt(helper + u"/HP/hp-wmi-fan.plugin.json"_s, R"({"solwind": 1, "id": "HP/hp-wmi-fan", "kind": "fan",
            "version": "1", "description": "helper fans",
            "fan": {"trust": "untested", "hwmon": {"name": "hp"}, "mode": {"file": "pwm1_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "CPU", "pwm": "pwm1"}], "minPercent": 42}})");
        FakeWorld::writeAt(helper + u"/HP/kbd.plugin.json"_s, R"({"solwind": 1, "id": "HP/kbd", "kind": "keyboard",
            "version": "1", "keyboard": {"backend": "led-mono", "lights": "named", "name": "x::kbd_backlight"}})");
        // a second one, asked before it (priority 10, though its file comes after), and one others could change (not
        // loaded by solwindd, so not listed)
        const QByteArray other = R"({"solwind": 1, "id": "ID", "kind": "fan", "version": "1", "description": "DESC", PRIO
            "fan": {"trust": "untested", "hwmon": {"name": "x"}, "mode": {"file": "pwm1_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "CPU", "pwm": "pwm1"}], "minPercent": 42}})";
        FakeWorld::writeAt(helper + u"/HP/zz.plugin.json"_s, QByteArray(other).replace("ID", "HP/zz").replace("DESC", "zz fans")
                                                                  .replace("PRIO", "\"priority\": 10,"));
        FakeWorld::writeAt(helper + u"/HP/open.plugin.json"_s, QByteArray(other).replace("ID", "HP/open").replace("DESC", "o").replace("PRIO", ""));
        QFile::setPermissions(helper + u"/HP/open.plugin.json"_s, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::WriteGroup);
        Options o;
        o.catalog = d.path() + u"/catalog.json"_s;
        o.pluginDir = plugins;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        I18n i18n;
        const auto list = [&](const QStringList &args) {
            QString outText, errText;
            QTextStream out(&outText), err(&errText);
            const int rc = run(args, o, i18n, out, err);
            out.flush();
            return rc == 0 ? outText : u"<failed: "_s + errText + u'>';
        };
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(helper));
        const auto unset = qScopeGuard([] { qunsetenv("SOLWIND_HELPER_PLUGINS"); });
        const QString text = list({ u"list"_s });
        QVERIFY2(text.contains(u"The fan helper's plugins (%1), asked first for the fans:\nHP/zz  (fans)\n    zz fans\n"_s.arg(helper)),
                 qPrintable(text));
        QVERIFY2(text.contains(u"\nHP/hp-wmi-fan  (fans)\n    helper fans\n"_s), qPrintable(text));
        QCOMPARE(text.count(u"a C++ plugin of an older Solwind, not used any more: solwind plugin update"_s), 1);
        QCOMPARE(text.count(u"Not used for the fans while the fan helper's HP/zz finds its fans"_s), 1);   // (NBFC's only)
        QVERIFY(!text.contains(u"HP/kbd"_s));
        QVERIFY(!text.contains(u"HP/open"_s));
        const QJsonObject j = QJsonDocument::fromJson(list({ u"list"_s, u"--json"_s }).toUtf8()).object();
        const QJsonArray hs = j.value(u"helper"_s).toArray();
        QCOMPARE(hs.size(), 2);
        QCOMPARE(hs[0].toObject().value(u"id"_s).toString(), u"HP/zz"_s);
        QCOMPARE(hs[1].toObject().value(u"id"_s).toString(), u"HP/hp-wmi-fan"_s);
        const QJsonArray ps = j.value(u"plugins"_s).toArray();
        QCOMPARE(ps.size(), 2);
        QCOMPARE(ps[0].toObject().value(u"helperFirst"_s).toString(), u"HP/zz"_s);   // NBFC/nbfc
        QCOMPARE(ps[0].toObject().value(u"state"_s).toString(), u"sdk"_s);            // (the window offers its update)
        QCOMPARE(ps[1].toObject().value(u"helperFirst"_s).toString(), QString());             // HP/k, a keyboard plugin
        // Without a plugin of the fan helper: nothing of it
        qputenv("SOLWIND_HELPER_PLUGINS", QFile::encodeName(d.path() + u"/none"_s));
        QVERIFY(!list({ u"list"_s }).contains(u"fan helper"_s));
        const QJsonObject n = QJsonDocument::fromJson(list({ u"list"_s, u"--json"_s }).toUtf8()).object();
        QVERIFY(n.value(u"helper"_s).toArray().isEmpty());
        QCOMPARE(n.value(u"plugins"_s).toArray()[0].toObject().value(u"helperFirst"_s).toString(), QString());
    }
    // solwind plugin test: only an untested fan plugin, asked first (--yes outside a terminal)
    void testingAPlugin()
    {
        QTemporaryDir d;
        const QString plugins = d.path() + u"/plugins"_s;
        FakeWorld::writeAt(plugins + u"/Test/fan.plugin.json"_s, R"({"solwind": 1, "id": "Test/fan", "kind": "fan", "version": "1",
            "fan": {"trust": "untested", "hwmon": {"name": "acer"}, "mode": {"file": "pwm{n}_enable", "manual": 1, "auto": 2},
                    "fans": [{"name": "CPU", "pwm": "pwm1"}, {"name": "GPU", "pwm": "pwm2"}], "minPercent": 25}})");
        FakeWorld::writeAt(plugins + u"/Test/kbd.plugin.json"_s, R"({"solwind": 1, "id": "Test/kbd", "kind": "keyboard",
            "version": "1", "keyboard": {"backend": "led-mono", "lights": "named", "name": "x::kbd_backlight"}})");
        Options o;
        o.pluginDir = plugins;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        QDir().mkpath(o.cacheDir);
        I18n i18n;
        QString outText, errText;
        QTextStream out(&outText), err(&errText);
        QCOMPARE(run({ u"test"_s, u"Test/kbd"_s, u"--yes"_s }, o, i18n, out, err), 1);
        QCOMPARE(run({ u"test"_s, u"Test/fan"_s, u"--yes"_s }, o, i18n, out, err), 0);
        QVERIFY(QFileInfo::exists(plugins + u"/Test/fan.testing"_s));
        QCOMPARE(run({ u"test"_s, u"Test/fan"_s, u"off"_s }, o, i18n, out, err), 0);
        QVERIFY(!QFileInfo::exists(plugins + u"/Test/fan.testing"_s));
        QCOMPARE(run({ u"test"_s, u"Test/none"_s, u"--yes"_s }, o, i18n, out, err), 1);
        // Asked in a terminal: what was typed before the question is no answer to it, nor a second line after the last one's
        const int terminal = ::posix_openpt(O_RDWR | O_NOCTTY);
        QVERIFY(::grantpt(terminal) == 0 && ::unlockpt(terminal) == 0);
        const int typed = ::open(::ptsname(terminal), O_RDWR | O_NOCTTY), before = ::dup(0);
        QVERIFY(typed >= 0 && ::dup2(typed, 0) == 0);
        const auto back = qScopeGuard([&] { ::dup2(before, 0); for (int fd : { before, typed, terminal }) ::close(fd); });
        Typist typist(terminal);
        QTextStream asks(&typist);
        QCOMPARE(::write(terminal, "evet\n", 5), 5);
        for (const auto &[answer, code] : { std::pair("no\n", 1), std::pair("evet\nevet\n", 0), std::pair("no\n", 1) }) {
            typist.answer = answer;
            QCOMPARE(run({ u"test"_s, u"Test/fan"_s }, o, i18n, asks, err), code);
            QCOMPARE(QFile::remove(plugins + u"/Test/fan.testing"_s), code == 0);
        }
    }
    // solwind-plugin fetch: a JSON fan plugin of the catalog, downloaded at its commit from a repository as GitHub
    // serves it (a bare one that allows partial fetches by commit id), checked, its text only on stdout
    void fetchForTheHelper()
    {
        QTemporaryDir d;
        const QString work = d.path() + u"/work"_s, bare = d.path() + u"/repo.git"_s;
        auto git = [&](const QStringList &args, const QString &in = {}) {
            QProcess p;
            p.setWorkingDirectory(in.isEmpty() ? work : in);
            p.start(u"git"_s, args);
            p.waitForFinished(30000);
            return p.exitCode() == 0 ? QString::fromUtf8(p.readAllStandardOutput()).trimmed() : u"<failed>"_s;
        };
        QDir().mkpath(work);
        QVERIFY(git({ u"init"_s, u"-q"_s }) != u"<failed>"_s);
        git({ u"config"_s, u"user.name"_s, u"test"_s });
        git({ u"config"_s, u"user.email"_s, u"test@invalid"_s });
        const QByteArray fan = R"({ "solwind": 1, "id": "HP/x-fan", "kind": "fan", "version": "1.0.0",
  "fan": { "trust": "untested", "hwmon": { "name": "hp" }, "mode": { "file": "pwm1_enable", "manual": 1, "auto": 2 },
    "fans": [ { "name": "Fan", "pwm": "pwm1" } ], "minPercent": 40 } }
)";
        FakeWorld::writeAt(work + u"/HP/x-fan/x-fan.plugin.json"_s, fan);
        FakeWorld::writeAt(work + u"/HP/kbd/kbd.plugin.json"_s, R"({ "solwind": 1, "id": "HP/kbd", "kind": "keyboard", "version": "1",
            "keyboard": { "backend": "led-rgb", "lights": "single", "rgb": true } })");
        FakeWorld::writeAt(work + u"/HP/cpp/CMakeLists.txt"_s, "project(x)\n");
        FakeWorld::writeAt(work + u"/HP/cpp/plugin.json.in"_s, "{}");
        FakeWorld::writeAt(work + u"/HP/bad/bad.plugin.json"_s, "{ \"solwind\": 1, \"id\": \"HP/bad\" }");
        // a folder that is a link to another one of the download
        QVERIFY(QFile::link(u"x-fan"_s, work + u"/HP/linked"_s));
        QVERIFY(QFile::link(u"x-fan.plugin.json"_s, work + u"/HP/x-fan/linked.plugin.json"_s));
        git({ u"add"_s, u"-A"_s });
        git({ u"commit"_s, u"-qm"_s, u"plugins"_s });
        const QString commit = git({ u"rev-parse"_s, u"HEAD"_s });
        QCOMPARE(commit.size(), 40);
        QVERIFY(git({ u"clone"_s, u"-q"_s, u"--bare"_s, work, bare }, d.path()) != u"<failed>"_s);
        git({ u"config"_s, u"uploadpack.allowFilter"_s, u"true"_s }, bare);
        git({ u"config"_s, u"uploadpack.allowAnySHA1InWant"_s, u"true"_s }, bare);
        QByteArray entries;
        for (const char *id : { "HP/x-fan", "HP/cpp", "HP/bad", "HP/linked" })
            entries += "{\"id\": \"" + QByteArray(id) + "\", \"kind\": \"fan\", \"description\": \"x\", \"commit\": \"" + commit.toLatin1()
                       + "\", \"needs\": \"1.0.0\", \"fits\": {\"vendors\": [\"HP\"]}},";
        entries += "{\"id\": \"HP/kbd\", \"kind\": \"keyboard\", \"description\": \"x\", \"commit\": \"" + commit.toLatin1()
                   + "\", \"needs\": \"1.0.0\", \"fits\": {\"vendors\": [\"HP\"]}}";
        const QString catalog = d.path() + u"/catalog.json"_s;
        FakeWorld::writeAt(catalog, catalogWith(entries, "file://" + QFile::encodeName(bare)));
        Options o;
        o.catalog = catalog;
        o.pluginDir = d.path() + u"/plugins"_s;
        o.cacheDir = d.path() + u"/cache"_s;
        o.lang = u"en"_s;
        QDir().mkpath(o.cacheDir);
        I18n i18n;
        auto fetch = [&](const QString &id, QString *errText = nullptr) {
            QString outText, e;
            QTextStream out(&outText), err(&e);
            const int rc = run({ u"fetch"_s, id }, o, i18n, out, err);
            out.flush();
            err.flush();
            if (errText) *errText = e;
            return std::pair{ rc, outText };
        };
        QString e;
        auto [rc, text] = fetch(u"HP/x-fan"_s, &e);
        QVERIFY2(rc == 0, qPrintable(e));
        QCOMPARE(text.toUtf8(), fan);                          // the file, only that
        QVERIFY2(e.contains(u"Downloading HP/x-fan"_s), qPrintable(e));
        QVERIFY(!QDir(o.cacheDir + u"/HP-x-fan-fetch"_s).exists());   // (cleaned up)
        QCOMPARE(fetch(u"HP/kbd"_s, &e).first, 1);             // not a fan plugin
        QVERIFY2(e.contains(u"has no fan files for the fan helper to write"_s), qPrintable(e));
        QCOMPARE(fetch(u"HP/cpp"_s, &e).first, 1);             // (a C++ plugin of before)
        QVERIFY2(e.contains(u"isn't a JSON plugin"_s), qPrintable(e));
        QCOMPARE(fetch(u"HP/bad"_s, &e).first, 1);
        QVERIFY2(e.contains(u"isn't a valid JSON plugin"_s), qPrintable(e));
        QCOMPARE(fetch(u"HP/linked"_s, &e).first, 1);          // (the folder is a link)
        QCOMPARE(fetch(u"HP/none"_s, &e).first, 2);
        QVERIFY(fetch(u"HP/bad"_s).second.isEmpty());
        // One of your own in your plugin folder, in no catalog: what solwindd sends you to the fan helper with
        const QByteArray own = QByteArray(fan).replace("HP/x-fan", "HP/own");
        FakeWorld::writeAt(o.pluginDir + u"/HP/own.plugin.json"_s, own);
        std::tie(rc, text) = fetch(u"HP/own"_s, &e);
        QVERIFY2(rc == 0, qPrintable(e));
        QCOMPARE(text.toUtf8(), own);
        QVERIFY2(e.contains(o.pluginDir + u"/HP/own.plugin.json"_s), qPrintable(e));
        FakeWorld::writeAt(o.pluginDir + u"/HP/wrong.plugin.json"_s, own);   // (another id inside)
        QCOMPARE(fetch(u"HP/wrong"_s, &e).first, 1);
        QVERIFY(QFile::link(o.pluginDir + u"/HP/own.plugin.json"_s, o.pluginDir + u"/HP/link.plugin.json"_s));
        QCOMPARE(fetch(u"HP/link"_s, &e).first, 2);
        FakeWorld::writeAt(o.pluginDir + u"/HP/x-fan.plugin.json"_s, own);   // (the catalog's name stays the catalog's)
        std::tie(rc, text) = fetch(u"HP/x-fan"_s, &e);
        QCOMPARE(text.toUtf8(), fan);
    }
};

QTEST_GUILESS_MAIN(TstCatalog)
#include "tst_catalog.moc"

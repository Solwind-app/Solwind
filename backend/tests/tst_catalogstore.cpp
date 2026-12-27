// Which plugin catalog is used (cli/CatalogStore): the one that came with Solwind or a published one, from a real git
// repository on disk and real OpenSSH signatures. What must not get through: another key, a changed text, a signature
// made for something else, an older catalog given out again, two texts with one number, a key taken back, a changed
// copy in the home folder. Whatever the server says, the last good one stays.
#include "TestEnv.h"
#include "cli/CatalogStore.h"
#include "cli/PluginTool.h"
#include "core/I18n.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace PluginTool;
using Refresh = CatalogStore::Refresh;

class TstCatalogStore : public QObject
{
    Q_OBJECT

    QTemporaryDir keys;                    // (made once: ours, another one's)
    std::unique_ptr<QTemporaryDir> d;

    QString root(const QString &p) const { return d->path() + u'/' + p; }
    static QByteArray run(const QString &program, const QStringList &args, const QByteArray &in = {}, bool *ok = nullptr)
    {
        QProcess p;
        p.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        p.start(program, args);
        p.write(in);
        p.closeWriteChannel();
        const bool good = p.waitForFinished(30000) && p.exitCode() == 0;
        if (ok) *ok = good;
        else if (!good) qWarning() << program << args << "failed";
        return p.readAllStandardOutput();
    }
    QByteArray publicKey(const QString &name) const
    {
        QFile f(keys.path() + u'/' + name + u".pub"_s);
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
    }
    void signers(const QStringList &names)
    {
        QByteArray s = "# keys\n";
        for (const QString &n : names) s += "catalog@solwind namespaces=\"plugin-catalog@solwind\" " + publicKey(n) + "\n";
        FakeWorld::writeAt(root(u"signers"_s), s);
    }
    // A catalog with one plugin, named after what it is
    QByteArray text(qint64 serial, const QByteArray &name) const
    {
        return "{\"version\": 1, \"serial\": " + QByteArray::number(serial) + ", \"date\": \"2026-12-26\", \"repository\": \"file://"
             + QFile::encodeName(root(u"repo.git"_s)) + "\", \"plugins\": [{\"id\": \"T/" + name
             + "\", \"kind\": \"fan\", \"description\": \"d\", \"commit\": \"" + QByteArray(40, 'a') + "\", \"sha256\": \"" + QByteArray(64, '0') + "\"}]}";
    }
    QByteArray sign(const QByteArray &t, const QString &key = u"ours"_s, const QString &purpose = u"plugin-catalog@solwind"_s) const
    {
        return run(u"ssh-keygen"_s, { u"-q"_s, u"-Y"_s, u"sign"_s, u"-f"_s, keys.path() + u'/' + key, u"-n"_s, purpose }, t);
    }
    // The server's branch holds these two files (an empty one: left out)
    void server(const QByteArray &json, const QByteArray &sig, const QString &branch = u"catalog"_s)
    {
        const QString g = root(u"repo.git"_s);
        auto git = [&](const QStringList &a, const QByteArray &in = {}) { return run(u"git"_s, QStringList{ u"-C"_s, g } + a, in).trimmed(); };
        QByteArray tree;
        if (!json.isEmpty()) tree += "100644 blob " + git({ u"hash-object"_s, u"-w"_s, u"--stdin"_s }, json) + "\tcatalog.json\n";
        if (!sig.isEmpty()) tree += "100644 blob " + git({ u"hash-object"_s, u"-w"_s, u"--stdin"_s }, sig) + "\tcatalog.json.sig\n";
        const QByteArray t = git({ u"mktree"_s }, tree);
        const QByteArray c = git({ u"-c"_s, u"user.name=t"_s, u"-c"_s, u"user.email=t@invalid"_s, u"commit-tree"_s, u"-m"_s, u"c"_s, QString::fromUtf8(t) });
        git({ u"update-ref"_s, u"refs/heads/"_s + branch, QString::fromUtf8(c) });
    }
    void publish(qint64 serial, const QByteArray &name) { const QByteArray t = text(serial, name); server(t, sign(t)); }
    CatalogStore store() const { return CatalogStore({ root(u"bundled.json"_s), root(u"signers"_s), root(u"home/catalog.signed"_s) }); }
    // "<the plugin's name> <serial>", and "published" if it isn't the bundled one
    QString used() const
    {
        QString why;
        const auto l = store().load(&why);
        if (!l) return u"none: "_s + why;
        return l->catalog.plugins.value(0).id.section(u'/', 1) + u' ' + QString::number(l->catalog.serial) + (l->published ? u" published"_s : QString());
    }
    CatalogStore::Asked ask(qint64 maxAge = 0) const { return store().refresh(maxAge, 20000); }

    // A solwind-plugin command: what it prints; said: what it says on stderr
    QString tool(const QStringList &args, int *code = nullptr, QString *said = nullptr) const
    {
        Options o;
        o.catalog = root(u"bundled.json"_s);
        o.signers = root(u"signers"_s);
        o.keptCatalog = root(u"home/catalog.signed"_s);
        o.pluginDir = root(u"plugins"_s);
        o.cacheDir = root(u"cache"_s);
        o.lang = u"en"_s;
        I18n i18n;
        QString outText, errText;
        QTextStream out(&outText), err(&errText);
        const int rc = PluginTool::run(args, o, i18n, out, err);
        out.flush();
        err.flush();
        if (code) *code = rc;
        if (said) *said = errText;
        return outText;
    }

    // The same with a git that only notes that it ran (whatever goes online goes through git): did it?
    bool asksTheServer(const QStringList &args, QString *outText = nullptr, int *code = nullptr, QString *said = nullptr) const
    {
        const QByteArray path = qgetenv("PATH");
        const auto back = qScopeGuard([&] { qputenv("PATH", path); });
        if (!QFileInfo::exists(root(u"bin/git"_s))) {
            FakeWorld::writeAt(root(u"bin/git"_s), "#!/bin/sh\n: > '" + QFile::encodeName(root(u"git-ran"_s)) + "'\nexit 1\n");
            QFile::setPermissions(root(u"bin/git"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QFile::link(QStandardPaths::findExecutable(u"ssh-keygen"_s), root(u"bin/ssh-keygen"_s));
        }
        QFile::remove(root(u"git-ran"_s));
        qputenv("PATH", QFile::encodeName(root(u"bin"_s)));
        const QString text = tool(args, code, said);
        if (outText) *outText = text;
        return QFileInfo::exists(root(u"git-ran"_s));
    }

private slots:
    void initTestCase()
    {
        for (const char *k : { "ours", "next", "theirs" })
            run(u"ssh-keygen"_s, { u"-q"_s, u"-t"_s, u"ed25519"_s, u"-N"_s, u""_s, u"-C"_s, QLatin1String(k), u"-f"_s, keys.path() + u'/' + QLatin1String(k) });
        QVERIFY(!publicKey(u"ours"_s).isEmpty());
    }
    void init()
    {
        d = std::make_unique<QTemporaryDir>();
        run(u"git"_s, { u"init"_s, u"-q"_s, u"--bare"_s, root(u"repo.git"_s) });
        FakeWorld::writeAt(root(u"bundled.json"_s), text(3, "bundled"));
        signers({ u"ours"_s });
    }

    void bundledOnly()
    {
        QCOMPARE(used(), u"bundled 3"_s);
        publish(9, "new");
        FakeWorld::writeAt(root(u"signers"_s), "# no key yet\n\n");
        QCOMPARE(ask().what, Refresh::Off);
        QVERIFY(QFile::remove(root(u"signers"_s)));
        QCOMPARE(ask().what, Refresh::Off);
        QCOMPARE(used(), u"bundled 3"_s);
        FakeWorld::writeAt(root(u"bundled.json"_s), "{");
        QVERIFY(used().startsWith(u"none: "_s));
    }
    void published()
    {
        publish(4, "four");
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"four 4 published"_s);
        QCOMPARE(ask().what, Refresh::Same);
        publish(5, "five");
        QCOMPARE(ask(3600).what, Refresh::Recent);                 // (asked a moment ago)
        QCOMPARE(used(), u"four 4 published"_s);
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"five 5 published"_s);
        // A newer Solwind brings a newer one: that is used, until something newer is published
        FakeWorld::writeAt(root(u"bundled.json"_s), text(8, "bundled"));
        QCOMPARE(used(), u"bundled 8"_s);
        publish(9, "nine");
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"nine 9 published"_s);
    }
    // Nothing of these is used, and the last good one stays
    void refused_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QByteArray>("sig");
        QTest::addColumn<QString>("why");
        // (the texts hold the repository's path: made in the test, named here)
        for (const char *n : { "another key", "changed after signing", "signed for something else", "no signature", "not a signature",
                               "no catalog", "older", "same number, other text", "no number", "not a catalog", "too big" })
            QTest::newRow(n) << QByteArray() << QByteArray() << QString();
    }
    void refused()
    {
        publish(6, "good");
        QCOMPARE(ask().what, Refresh::New);
        const QByteArray n = QTest::currentDataTag();
        QByteArray t = text(7, "bad"), s;
        if (n == "another key") s = sign(t, u"theirs"_s);
        else if (n == "changed after signing") { s = sign(t); t.replace("T/bad", "T/BAD"); }
        else if (n == "signed for something else") s = sign(t, u"ours"_s, u"file"_s);
        else if (n == "no signature") {}
        else if (n == "not a signature") s = "x";
        else if (n == "no catalog") { s = sign(t); t.clear(); }
        else if (n == "older") { t = text(5, "bad"); s = sign(t); }
        else if (n == "same number, other text") { t = text(6, "bad"); s = sign(t); }
        else if (n == "no number") { t.replace("\"serial\": 7, ", ""); s = sign(t); }
        else if (n == "not a catalog") { t = "{\"version\": 1, \"serial\": 7}"; s = sign(t); }
        else if (n == "too big") { t.chop(1); t += ", \"x\": \"" + QByteArray(1100000, 'x') + "\"}"; s = sign(t); }
        server(t, s);
        const CatalogStore::Asked a = ask();
        QCOMPARE(a.what, Refresh::Refused);
        QVERIFY(!a.why.isEmpty());
        qInfo("%s", qPrintable(a.why));
        QCOMPARE(used(), u"good 6 published"_s);
        publish(8, "next");                                        // (and it isn't stuck)
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"next 8 published"_s);
    }
    // ssh-keygen also takes a signature without its last line end, or with something after it: whatever the server makes of
    // the one that is here already, it must not take that one away (an older one would count as newer then)
    void theSameOneSignedALittleDifferently()
    {
        publish(9, "nine");
        QCOMPARE(ask().what, Refresh::New);
        const QByteArray t = text(9, "nine"), s = sign(t);
        for (const QByteArray &sig : { s.trimmed(), s + "x\n", s + s, "\n" + s }) {
            server(t, sig);
            ask();
            QCOMPARE(used(), u"nine 9 published"_s);
            publish(4, "old");
            QCOMPARE(ask().what, Refresh::Refused);
            QCOMPARE(used(), u"nine 9 published"_s);
        }
    }
    // Far more than a catalog: given up while it comes, not after it filled the disk
    void aServerThatSendsTooMuch()
    {
        QByteArray much(40 << 20, 0);
        QRandomGenerator::global()->fillRange(reinterpret_cast<quint32 *>(much.data()), much.size() / 4);
        server(text(4, "four"), much);
        const CatalogStore::Asked a = ask();
        QCOMPARE(a.what, Refresh::Failed);
        QVERIFY2(!a.why.isEmpty(), qPrintable(a.why));
        qInfo("%s", qPrintable(a.why));
        QCOMPARE(used(), u"bundled 3"_s);
    }
    void olderThanTheBundledOne()
    {
        publish(2, "old");
        QCOMPARE(ask().what, Refresh::Refused);
        QCOMPARE(used(), u"bundled 3"_s);
    }
    // Couldn't ask: said, and what is here is used. Not remembered as asked
    void noServer()
    {
        CatalogStore::Asked a = ask();                             // no such branch
        QCOMPARE(a.what, Refresh::Failed);
        QVERIFY(!a.why.isEmpty());
        QVERIFY(QDir().rename(root(u"repo.git"_s), root(u"gone"_s)));
        QCOMPARE(ask().what, Refresh::Failed);
        QCOMPARE(used(), u"bundled 3"_s);
        QVERIFY(QDir().rename(root(u"gone"_s), root(u"repo.git"_s)));
        publish(4, "four");
        QCOMPARE(ask(3600).what, Refresh::New);
    }
    void withoutTheTools()
    {
        publish(4, "four");
        const QByteArray path = qgetenv("PATH");
        const auto back = qScopeGuard([&] { qputenv("PATH", path); });
        QDir().mkpath(root(u"bin"_s));
        QFile::link(QStandardPaths::findExecutable(u"git"_s), root(u"bin/git"_s));
        qputenv("PATH", QFile::encodeName(root(u"bin"_s)));
        const CatalogStore::Asked a = ask();
        QCOMPARE(a.what, Refresh::Failed);
        QVERIFY2(a.why.contains(u"ssh-keygen"_s), qPrintable(a.why));
        QCOMPARE(used(), u"bundled 3"_s);
    }
    // A new key next to the old one; then the old one taken back: what it signed doesn't count any more
    void keysChange()
    {
        publish(4, "four");
        QCOMPARE(ask().what, Refresh::New);
        signers({ u"ours"_s, u"next"_s });
        const QByteArray t = text(5, "five");
        server(t, sign(t, u"next"_s));
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"five 5 published"_s);
        signers({ u"ours"_s });
        QCOMPARE(used(), u"bundled 3"_s);
        publish(4, "four");                                        // (the one that doesn't count isn't "newer" either)
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"four 4 published"_s);
    }
    // The plugin's newest version needs a newer Solwind: the one that came with this Solwind stays; one it never had
    // is listed but not for this Solwind
    void forANewerSolwind()
    {
        auto needing = [](QByteArray t) { return t.replace("\"kind\"", "\"needs\": \"999.0\", \"kind\"").replace(QByteArray(40, 'a'), QByteArray(40, 'b')); };
        QByteArray t = needing(text(4, "bundled"));
        server(t, sign(t));
        QCOMPARE(ask().what, Refresh::New);
        QString why;
        auto l = store().load(&why);
        QVERIFY(l && l->published);
        QCOMPARE(l->catalog.plugins[0].commitHere(), QString(40, u'a'));
        t = needing(text(5, "new"));
        server(t, sign(t));
        QCOMPARE(ask().what, Refresh::New);
        l = store().load(&why);
        QVERIFY(l && l->catalog.plugins[0].commitHere().isEmpty());
    }
    // Somebody has a published version newer than the one that came with this Solwind, then one is published that needs
    // a newer Solwind: what they have stays, and is never "updated" to the older one
    void neverBackToAnOlderVersion()
    {
        const QString plugins = root(u"plugins"_s);
        FakeWorld::writeAt(plugins + u"/T/bundled.plugin.json"_s, "{}");
        FakeWorld::writeAt(plugins + u"/T/bundled.json"_s, "{\"source\": \"catalog\", \"commit\": \"" + QByteArray(40, 'c') + "\"}");
        const QByteArray t = text(4, "bundled").replace("\"kind\"", "\"needs\": \"999.0\", \"kind\"").replace(QByteArray(40, 'a'), QByteArray(40, 'b'));
        server(t, sign(t));
        const QJsonObject list = QJsonDocument::fromJson(tool({ u"list"_s, u"--json"_s }).toUtf8()).object();
        QCOMPARE(list.value(u"plugins"_s).toArray()[0].toObject().value(u"state"_s).toString(), u"current"_s);
        int code = 1;
        const QString outText = tool({ u"update"_s }, &code);
        QCOMPARE(code, 0);
        QVERIFY2(outText.contains(u"the newest one needs Solwind 999.0"_s) && !outText.contains(u"Downloading"_s), qPrintable(outText));
    }
    // The commands: a new plugin is there without a new Solwind; what went wrong is said, and the list still comes
    void commands()
    {
        QString said;
        auto run = [&](const QStringList &args, int *code = nullptr) { return tool(args, code, &said); };
        publish(4, "four");
        QVERIFY(run({ u"list"_s }).contains(u"T/four  (fans)"_s));
        QVERIFY2(said.isEmpty(), qPrintable(said));
        publish(5, "five");
        QVERIFY(!run({ u"list"_s }).contains(u"T/five"_s));         // (asked a moment ago)
        int code = 0;
        run({ u"install"_s, u"T/none"_s }, &code);                  // a name it doesn't know: asked again
        QCOMPARE(code, 2);
        QVERIFY(run({ u"list"_s }).contains(u"T/five"_s));
        publish(6, "six");
        run({ u"update"_s }, &code);                                // always asks
        QCOMPARE(code, 0);
        QVERIFY(run({ u"list"_s }).contains(u"The plugin list is of 2026-12-26"_s));
        QByteArray t = text(7, "bad").replace("\"kind\"", "\"needs\": \"999.0\", \"kind\"");
        server(t, sign(t));
        run({ u"install"_s, u"T/bad"_s }, &code);
        QCOMPARE(code, 1);
        QVERIFY2(said.contains(u"T/bad needs Solwind 999.0 or newer"_s), qPrintable(said));
        QVERIFY(run({ u"list"_s }).contains(u"needs Solwind 999.0 or newer"_s));
        // Another key: said, in the window's list too
        server(text(8, "evil"), sign(text(8, "evil"), u"theirs"_s));
        QVERIFY(!run({ u"update"_s }, &code).contains(u"Everything is up to date"_s));
        QCOMPARE(code, 1);
        QVERIFY2(said.contains(u"isn't trusted"_s), qPrintable(said));
        QVERIFY(QFile::remove(root(u"home/catalog.signed"_s)));
        const QJsonObject j = QJsonDocument::fromJson(run({ u"list"_s, u"--json"_s }).toUtf8()).object();
        QVERIFY(j.value(u"catalog"_s).toObject().value(u"note"_s).toString().contains(u"isn't trusted"_s));
        QCOMPARE(j.value(u"plugins"_s).toArray()[0].toObject().value(u"id"_s).toString(), u"T/bundled"_s);
        // No network
        QVERIFY(QDir().rename(root(u"repo.git"_s), root(u"gone"_s)));
        QVERIFY(run({ u"list"_s }).contains(u"T/bundled"_s));
        QVERIFY2(said.contains(u"Couldn't get a newer plugin list"_s), qPrintable(said));
    }
    // `list --offline`, what a window asks before anyone agreed to going online: the list that is here, never the server
    void listOffline()
    {
        const QStringList offline{ u"list"_s, u"--json"_s, u"--offline"_s };
        const QString kept = root(u"home/catalog.signed"_s);
        QString outText, said;
        int code = -1;
        auto first = [&] {
            const QJsonObject j = QJsonDocument::fromJson(outText.toUtf8()).object();
            return j.value(u"plugins"_s).toArray().at(0).toObject().value(u"id"_s).toString();
        };
        auto bytes = [&] { QFile f(kept); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };

        // Nothing kept yet: the one that came with Solwind, and nothing is written
        publish(4, "four");
        QVERIFY(!asksTheServer(offline, &outText, &code, &said));
        QCOMPARE(code, 0);
        QCOMPARE(first(), u"T/bundled"_s);
        QVERIFY2(said.isEmpty(), qPrintable(said));
        QVERIFY(!QFileInfo::exists(root(u"home"_s)));
        QVERIFY(asksTheServer({ u"list"_s, u"--json"_s }));        // (that git is the one a list asks with)

        // A kept one, asked long ago, the server has a newer one: the kept one, and it still counts as asked long ago
        QCOMPARE(ask().what, Refresh::New);
        const QString online = tool({ u"list"_s, u"--json"_s });
        publish(5, "five");
        const QDateTime old = QDateTime::currentDateTime().addDays(-30);
        {
            QFile f(kept);
            QVERIFY(f.open(QIODevice::ReadWrite) && f.setFileTime(old, QFileDevice::FileModificationTime));
        }
        const QDateTime before = QFileInfo(kept).lastModified();
        QVERIFY(!asksTheServer(offline, &outText, &code, &said));
        QCOMPARE(first(), u"T/four"_s);
        QCOMPARE(outText, online);                                 // (the same answer as with the server)
        QCOMPARE(QFileInfo(kept).lastModified(), before);
        QVERIFY(!asksTheServer({ u"list"_s, u"--offline"_s }, &outText, &code, &said));
        QVERIFY2(outText.contains(u"T/four  (fans)"_s) && said.isEmpty(), qPrintable(outText + said));
        QVERIFY(!asksTheServer({ u"list"_s, u"--offline"_s, u"--json"_s }, &outText));
        QCOMPARE(first(), u"T/four"_s);
        QVERIFY(asksTheServer({ u"list"_s, u"--json"_s }));

        // A newer Solwind came with a newer one than the kept one
        FakeWorld::writeAt(root(u"bundled.json"_s), text(8, "bundled"));
        QVERIFY(!asksTheServer(offline, &outText));
        QCOMPARE(first(), u"T/bundled"_s);
        FakeWorld::writeAt(root(u"bundled.json"_s), text(3, "bundled"));

        // The kept one's signature doesn't fit (changed here, or its key taken back): not used, not touched
        const QByteArray good = bytes();
        QJsonObject o = QJsonDocument::fromJson(good).object();
        o.insert(u"catalog.json"_s, QString::fromLatin1(text(9, "evil").toBase64()));
        const QByteArray evil = QJsonDocument(o).toJson();
        FakeWorld::writeAt(kept, evil);
        QVERIFY(!asksTheServer(offline, &outText, &code));
        QCOMPARE(code, 0);
        QCOMPARE(first(), u"T/bundled"_s);
        QCOMPARE(bytes(), evil);
        FakeWorld::writeAt(kept, good);
        QVERIFY(!asksTheServer(offline, &outText));
        QCOMPARE(first(), u"T/four"_s);
        signers({ u"next"_s });
        QVERIFY(!asksTheServer(offline, &outText));
        QCOMPARE(first(), u"T/bundled"_s);
    }
    // Only the list can be had without the server: the others say so and do nothing
    void offlineOnlyForTheList()
    {
        publish(4, "four");
        for (const QStringList &args : { QStringList{ u"install"_s, u"T/four"_s, u"--offline"_s }, { u"install"_s, u"--offline"_s, u"T/four"_s },
                                         { u"update"_s, u"--offline"_s }, { u"fetch"_s, u"T/four"_s, u"--offline"_s },
                                         { u"remove"_s, u"T/four"_s, u"--offline"_s } }) {
            QString outText, said;
            int code = -1;
            QVERIFY(!asksTheServer(args, &outText, &code, &said));
            QCOMPARE(code, 2);
            QVERIFY2(outText.isEmpty() && said.startsWith(u"--offline is only for"_s), qPrintable(args.join(u' ') + u": "_s + said));
        }
    }
    void changedInTheHomeFolder()
    {
        publish(4, "four");
        QCOMPARE(ask().what, Refresh::New);
        QFile f(root(u"home/catalog.signed"_s));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        o.insert(u"catalog.json"_s, QString::fromLatin1(text(9, "evil").toBase64()));
        const QByteArray t = QJsonDocument(o).toJson();
        QVERIFY(o.contains(u"catalog.json.sig"_s) && f.seek(0) && f.resize(0) && f.write(t) == t.size());
        f.close();
        QCOMPARE(used(), u"bundled 3"_s);
        QCOMPARE(ask().what, Refresh::New);
        QCOMPARE(used(), u"four 4 published"_s);
    }
};

QTEST_GUILESS_MAIN(TstCatalogStore)
#include "tst_catalogstore.moc"

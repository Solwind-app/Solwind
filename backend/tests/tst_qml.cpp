// The QML module (import Solwind) in a real QML engine, with a real solwindd on a private bus: bindings that work before
// solwindd is there and after it went, without a warning; send() with plain JavaScript values; refusals; the graph.
#include "ClientWorld.h"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QSignalSpy>

using namespace Qt::StringLiterals;

class TstQml : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        if (!ClientWorld::privateBus()) QSKIP("run through ctest (dbus-run-session): these tests must not touch the user's session bus");
        QLocale::setDefault(QLocale::English);
    }
    void bindingsAndCalls()
    {
        ClientWorld w;
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(QML_DIR));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &l) { for (const auto &e : l) warnings << e.toString(); });
        QQmlComponent c(&engine);
        // (as a panel would be written: no "is it there yet", no default values)
        c.setData(R"(
            import QtQml
            import Solwind
            QtObject {
                id: root
                readonly property bool connected: Solwind.connected
                readonly property int count: Solwind.fans.Fans.length
                readonly property string names: Solwind.fans.Fans.map(f => f.name + ":" + f.state).join(" ")
                readonly property string why: Solwind.fans.WriteBlocked.reason
                readonly property bool canWrite: Solwind.fans.WriteBlocked.code === ""
                readonly property string color: Solwind.keyboard.Color
                readonly property int samples: Solwind.history.length
                property var answer: null
                property string refused
                property string refusedCode
                property string answerCode
                function startService() { Solwind.send("fans", "StartService", [], r => root.answerCode = r.code ?? "none") }
                function startServiceQuietly() { Solwind.send("fans", "StartService", []) }
                function fixed(i, v) { Solwind.send("fans", "ChangeFan", [Solwind.fans.Fans[i].id, { mode: 1, fixed: v }], r => root.answer = r) }
                function curve(i) { Solwind.send("fans", "ChangeFan", [Solwind.fans.Fans[i].id, { mode: 2, curve: [{ t: 40, s: 30 }, { t: 90, s: 100 }] }]) }
                function wrong() { Solwind.send("fans", "SetSafety", [20]) }
                readonly property Connections c: Connections { target: Solwind; function onRefused(m, e, code) { root.refused = m + ": " + e; root.refusedCode = code ?? "none" } }
                Component.onCompleted: Solwind.watch("fans", true)
            })", QUrl(u"file:///panel.qml"_s));
        std::unique_ptr<QObject> o(c.create());
        QVERIFY2(o, qPrintable(c.errorString()));
        const auto p = [&](const char *n) { return o->property(n); };
        QCOMPARE(p("connected").toBool(), false);
        QCOMPARE(p("count").toInt(), 0);
        QCOMPARE(p("canWrite").toBool(), false);
        QCOMPARE(p("why").toString(), u"Solwind isn't running (to start it: solwind start)"_s);

        auto d = w.solwindd();
        QTRY_COMPARE_WITH_TIMEOUT(p("names").toString(), u"CPU Fan:auto GPU Fan:auto"_s, 8000);
        QTRY_VERIFY_WITH_TIMEOUT(p("canWrite").toBool() && p("samples").toInt() > 0, 8000);
        QCOMPARE(p("connected").toBool(), true);
        QTRY_VERIFY(QMetaObject::invokeMethod(o.get(), "fixed", Q_ARG(QVariant, 0), Q_ARG(QVariant, 0.6)));
        QTRY_VERIFY(!p("answer").isNull());
        // (one mode file for both fans: the other one can't be automatic now, it runs with the first)
        QTRY_COMPARE(p("names").toString(), u"CPU Fan:fixed GPU Fan:linked"_s);
        QVERIFY(QMetaObject::invokeMethod(o.get(), "curve", Q_ARG(QVariant, 1)));
        QTRY_COMPARE(p("names").toString(), u"CPU Fan:fixed GPU Fan:curve"_s);
        QCOMPARE(p("refused").toString(), QString());
        QVERIFY(QMetaObject::invokeMethod(o.get(), "wrong"));
        QTRY_COMPARE(p("refused").toString(), u"SetSafety: the safety limit is 70..95 °C"_s);
        QCOMPARE(p("refusedCode").toString(), QString());                    // (a wrong argument has no code)
        // A refusal's code, in the callback's answer and in refused()
        QVERIFY(QMetaObject::invokeMethod(o.get(), "startService"));
        QTRY_COMPARE(p("answerCode").toString(), u"unsupported"_s);
        QVERIFY(QMetaObject::invokeMethod(o.get(), "startServiceQuietly"));
        QTRY_COMPARE(p("refusedCode").toString(), u"unsupported"_s);

        w.quit(*d);
        QTRY_COMPARE(p("connected").toBool(), false);
        QCOMPARE(p("count").toInt(), 0);
        QCOMPARE(p("samples").toInt(), 0);
        QCOMPARE(warnings, QStringList());
        emit engine.quit();                               // (as Qt.quit(): nothing reaches the bindings any more)
        d = w.solwindd();
        QTRY_VERIFY_WITH_TIMEOUT(w.nameOwned(), 8000);
        QTest::qWait(300);
        QCOMPARE(p("connected").toBool(), false);
        w.quit(*d);
    }
};

QTEST_GUILESS_MAIN(TstQml)
#include "tst_qml.moc"

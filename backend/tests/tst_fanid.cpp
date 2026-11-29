// FanId: the forms of a fan's id, what the core accepts, and the object path element (compared with what systemd's
// sd_bus_path_encode gave on this machine for the same ids, libsystemd 262).
#include "core/FanId.h"

#include <QTest>

using namespace Qt::StringLiterals;

class TstFanId : public QObject
{
    Q_OBJECT
private slots:
    void forms()
    {
        QCOMPARE(FanId::json(u"HP/hp-wmi-fan"_s, u"platform/hp-wmi"_s, u"pwm1"_s), u"json:HP/hp-wmi-fan:platform/hp-wmi:pwm1"_s);
        QCOMPARE(FanId::nbfc(u"HP Victus 16-r0xxx"_s, 0), u"nbfc:HP Victus 16-r0xxx:0"_s);
        // A config name that isn't plain ASCII, or too long: still a good id, the same every time
        QCOMPARE(FanId::nbfc(u"Acer Nitro ü"_s, 1), u"nbfc:Acer Nitro %C3%BC:1"_s);
        QCOMPARE(FanId::nbfc(u"50% fan "_s, 0), u"nbfc:50%25 fan%20:0"_s);
        const QString longId = FanId::nbfc(QString(300, u'x'), 0);
        QCOMPARE(FanId::check(longId), QString());
        QCOMPARE(longId, FanId::nbfc(QString(300, u'x'), 0));
        QVERIFY(longId != FanId::nbfc(QString(299, u'x') + u'y', 0));   // (the hash tells them apart)
        QCOMPARE(FanId::check(FanId::nbfc(u"ü"_s.repeated(120), 0)), QString());
        QCOMPARE(FanId::positional(3), u"#3"_s);
        QCOMPARE(FanId::position(u"#3"_s), std::optional<int>(3));
        QVERIFY(!FanId::position(u"#03"_s));                  // one spelling
        QVERIFY(!FanId::position(u"#"_s));
        QVERIFY(!FanId::position(u"json:x"_s));
    }
    void checks()
    {
        QCOMPARE(FanId::check(u"nbfc:HP Victus 16-r0xxx:0"_s), QString());
        QCOMPARE(FanId::check(QString()), u"empty"_s);
        QCOMPARE(FanId::check(QString(201, u'a')), u"longer than 200 characters"_s);
        QVERIFY(FanId::check(QString(200, u'a')).isEmpty());
        QCOMPARE(FanId::check(u"a\nb"_s), u"a character that isn't printable ASCII"_s);
        QCOMPARE(FanId::check(u"ü"_s), u"a character that isn't printable ASCII"_s);
        QCOMPARE(FanId::check(u" a"_s), u"a space at an end"_s);
        QCOMPARE(FanId::check(u"#1"_s), u"starts with # (positions are the core's)"_s);
        QCOMPARE(FanId::checkAll({ u"a"_s, u"b"_s }), QString());
        QCOMPARE(FanId::checkAll({ u"a"_s, u"b"_s, u"a"_s }), u"\"a\" given twice"_s);
        QCOMPARE(FanId::checkAll({ u"a"_s, QString() }), u"\"\": empty"_s);
    }
    // Expected: sd_bus_path_encode("/x", id) on this machine, the part after "/x/"
    void pathElement_data()
    {
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("element");
        QTest::newRow("json") << u"json:HP/hp-wmi-fan:platform/hp-wmi:pwm1"_s << u"json_3aHP_2fhp_2dwmi_2dfan_3aplatform_2fhp_2dwmi_3apwm1"_s;
        QTest::newRow("nbfc") << u"nbfc:HP Victus 16-r0xxx:0"_s << u"nbfc_3aHP_20Victus_2016_2dr0xxx_3a0"_s;
        QTest::newRow("underscore") << u"a_b"_s << u"a_5fb"_s;
        QTest::newRow("leading digit") << u"1abc"_s << u"_31abc"_s;
        QTest::newRow("plain") << u"AbC9"_s << u"AbC9"_s;
        QTest::newRow("utf-8") << u"ü"_s << u"_c3_bc"_s;
        QTest::newRow("empty") << QString() << u"_"_s;
    }
    void pathElement()
    {
        QFETCH(QString, id);
        QFETCH(QString, element);
        QCOMPARE(FanId::pathElement(id), element);
        QCOMPARE(FanId::fromPathElement(element), std::optional<QString>(id));
    }
    void notAnElement()
    {
        QVERIFY(!FanId::fromPathElement(u"a_5"_s));           // cut short
        QVERIFY(!FanId::fromPathElement(u"a_5F"_s));          // upper case hex: not how it is written
        QVERIFY(!FanId::fromPathElement(u"a_61"_s));          // "a" escaped: another spelling of "aa"
        QVERIFY(!FanId::fromPathElement(u"1a"_s));            // a leading digit is always escaped
        QVERIFY(!FanId::fromPathElement(u"a-b"_s));
    }
};

QTEST_GUILESS_MAIN(TstFanId)
#include "tst_fanid.moc"

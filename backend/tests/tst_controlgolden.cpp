// The fan control loop against recorded behaviour: control_probe runs every scenario of data/control_scenarios.jsonl
// and each answer (what was sent to the plugin, what the loop and FanState show, the settings, after every step) must
// hash to the line of data/control_golden.sha256 recorded from an earlier, checked build. A change of behaviour that is
// meant: SOLWIND_UPDATE_GOLDEN=1 writes the file again (say why in the commit). To see what differs, run control_probe
// of the golden's revision and of this one on the same scenario and compare the two lines.
#include <QCryptographicHash>
#include <QFile>
#include <QProcess>
#include <QTest>

using namespace Qt::StringLiterals;

class TstControlGolden : public QObject
{
    Q_OBJECT
private slots:
    void sameAsRecorded()
    {
        QFile scenarios(QStringLiteral(DATA_DIR "/control_scenarios.jsonl"));
        QVERIFY(scenarios.open(QIODevice::ReadOnly));
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(u"LANG"_s, u"en_US.UTF-8"_s);
        env.remove(u"LC_ALL"_s);
        env.remove(u"LC_MESSAGES"_s);
        env.remove(u"SOLWIND_LANG"_s);
        p.setProcessEnvironment(env);
        p.start(QStringLiteral(CONTROL_PROBE));
        QVERIFY(p.waitForStarted(5000));
        p.write(scenarios.readAll());
        p.closeWriteChannel();
        QVERIFY(p.waitForFinished(300000));
        QCOMPARE(p.exitCode(), 0);
        QByteArrayList hashes;
        for (const QByteArray &line : p.readAllStandardOutput().split('\n'))
            if (!line.isEmpty()) hashes << QCryptographicHash::hash(line, QCryptographicHash::Sha256).toHex();
        const QString golden = QStringLiteral(DATA_DIR "/control_golden.sha256");
        if (qEnvironmentVariable("SOLWIND_UPDATE_GOLDEN") == u"1"_s) {
            QFile f(golden);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(hashes.join('\n') + '\n');
            QSKIP("golden file written");
        }
        QFile f(golden);
        QVERIFY2(f.open(QIODevice::ReadOnly), "data/control_golden.sha256 is missing: SOLWIND_UPDATE_GOLDEN=1");
        const QByteArrayList want = f.readAll().trimmed().split('\n');
        QCOMPARE(hashes.size(), want.size());
        QStringList differ;
        for (qsizetype i = 0; i < want.size(); ++i) if (hashes[i] != want[i]) differ << QString::number(i + 1);
        QVERIFY2(differ.isEmpty(), qPrintable(u"scenarios that behave differently (line numbers): "_s + differ.join(u", "_s)));
    }
};

QTEST_GUILESS_MAIN(TstControlGolden)
#include "tst_controlgolden.moc"

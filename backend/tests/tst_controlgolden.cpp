// The fan control loop against recorded behaviour: control_probe runs every scenario of data/control_scenarios.jsonl
// (made by data/control_scenarios.py). The fixed scenarios (the first `fixedScenarios` lines) are compared step by
// step with data/control_golden_fixed.jsonl, one step a line, so a change shows in `git diff`; the random ones by a
// SHA-256 each, data/control_golden.sha256. Both were recorded from an earlier, checked build. A change of behaviour
// that is meant: SOLWIND_UPDATE_GOLDEN=1 writes both again (say in the commit why, and which scenarios changed).
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>

using namespace Qt::StringLiterals;

class TstControlGolden : public QObject
{
    Q_OBJECT
    // the scenarios of fixed() in control_scenarios.py, first in the file
    static constexpr int fixedScenarios = 17;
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
        QByteArrayList answers;
        for (const QByteArray &line : p.readAllStandardOutput().split('\n')) if (!line.isEmpty()) answers << line;
        QVERIFY(answers.size() > fixedScenarios);
        // The fixed ones, a step a line: {"scenario": n, "step": m, ...the snapshot}
        QByteArrayList steps;
        for (int n = 0; n < fixedScenarios; ++n) {
            const QJsonArray st = QJsonDocument::fromJson(answers[n]).object().value(u"steps"_s).toArray();
            for (qsizetype m = 0; m < st.size(); ++m) {
                QJsonObject o = st[m].toObject();
                o.insert(u"scenario"_s, n + 1);
                o.insert(u"step"_s, int(m));
                steps << QJsonDocument(o).toJson(QJsonDocument::Compact);
            }
        }
        QByteArrayList hashes;
        for (qsizetype n = fixedScenarios; n < answers.size(); ++n)
            hashes << QCryptographicHash::hash(answers[n], QCryptographicHash::Sha256).toHex();
        const QString fixedFile = QStringLiteral(DATA_DIR "/control_golden_fixed.jsonl");
        const QString hashFile = QStringLiteral(DATA_DIR "/control_golden.sha256");
        if (qEnvironmentVariable("SOLWIND_UPDATE_GOLDEN") == u"1"_s) {
            QFile a(fixedFile), b(hashFile);
            QVERIFY(a.open(QIODevice::WriteOnly) && b.open(QIODevice::WriteOnly));
            a.write(steps.join('\n') + '\n');
            b.write(hashes.join('\n') + '\n');
            QSKIP("golden files written");
        }
        QFile a(fixedFile), b(hashFile);
        QVERIFY2(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly), "a golden file is missing: SOLWIND_UPDATE_GOLDEN=1");
        const QByteArrayList wantSteps = a.readAll().trimmed().split('\n');
        for (qsizetype i = 0; i < qMin(wantSteps.size(), steps.size()); ++i)
            QVERIFY2(steps[i] == wantSteps[i], qPrintable(u"control_golden_fixed.jsonl line %1 differs:\n  recorded %2\n  now      %3"_s
                                                                .arg(i + 1).arg(QString::fromUtf8(wantSteps[i].left(600)), QString::fromUtf8(steps[i].left(600)))));
        QCOMPARE(steps.size(), wantSteps.size());
        const QByteArrayList want = b.readAll().trimmed().split('\n');
        QCOMPARE(hashes.size(), want.size());
        QStringList differ;
        for (qsizetype i = 0; i < want.size(); ++i) if (hashes[i] != want[i]) differ << QString::number(fixedScenarios + i + 1);
        QVERIFY2(differ.isEmpty(), qPrintable(u"random scenarios that behave differently (lines of control_scenarios.jsonl): "_s + differ.join(u", "_s)));
    }
};

QTEST_GUILESS_MAIN(TstControlGolden)
#include "tst_controlgolden.moc"

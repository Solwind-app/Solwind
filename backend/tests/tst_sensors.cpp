// The Sensors service: reading in the worker thread, hardware names first, how often it reads, no stale values.
#include "TestEnv.h"
#include "core/Sensors.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSignalSpy>

#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

class TstSensors : public QObject
{
    Q_OBJECT
    FakeWorld w;

    Paths paths() const
    {
        Paths p;
        p.sysRoot = w.sysRoot();
        return p;
    }

private slots:
    void initTestCase()
    {
        w.applyToThisProcess();
        w.hwmon(0, "coretemp", { { 1, "Package id 0", "52000\n" } });
        w.hwmon(1, "hp", {}, { { 1, "3100\n" }, { 2, "3400\n" } });
        w.pci(u"0000:0e:00.0"_s, "0x10de", "0x030000", "active");
        w.write(u"smi-temp"_s, "47\n");
        w.write(u"lspci/0000:0e:00.0"_s, "Device:\tNVIDIA GeForce RTX 3050 6GB Laptop GPU\n");
    }

    void readsWhenActive()
    {
        Sensors s(paths());
        s.start();
        QSignalSpy changed(&s, &Sensors::changed);
        QTest::qWait(300);
        QVERIFY(s.state().readings.isEmpty());                // not active: nothing read
        s.setActive(true);                                    // reads at once (triggeredOnStart)
        QTRY_COMPARE(s.state().cpu(), 52.0);
        QTRY_COMPARE(s.state().gpu(), 47.0);                  // fast by default: the GPU every round
        QCOMPARE(s.state().hw.gpu, u"GeForce RTX 3050 6GB Laptop GPU"_s);   // names came first
        QCOMPARE(s.state().readings[0].model.isEmpty(), false);
        QCOMPARE(s.state().rpms, (QList<double>{ 3100, 3400 }));
        QVERIFY(changed.count() >= 1);
        // Turned off: values gone at once, and a round that was still running doesn't bring them back
        s.setActive(false);
        QVERIFY(std::isnan(s.state().cpu()));
        QVERIFY(s.state().rpms.isEmpty());
        QTest::qWait(500);
        QVERIFY(std::isnan(s.state().cpu()));
    }
    // The iGPU's usage is read only while somebody looks
    void igpuUsageWhileWatched()
    {
        const QString igpu = u"0000:00:02.0"_s;
        w.pci(igpu, "0x8086", "0x030000", "active");
        w.drmNodes(igpu, { u"renderD128"_s });
        w.write(u"lspci/0000:00:02.0"_s, "Device:\tRaptor Lake-P [Iris Xe Graphics]\n");
        w.fd(100, 3, "/dev/dri/renderD128", "drm-driver:\ti915\ndrm-client-id:\t7\ndrm-engine-render:\t5000 ns\n");
        Sensors s(paths());
        const auto usage = [&] {
            for (const Reading &r : s.state().readings)
                if (r.label == u"iGPU"_s) return r.usage;
            return -1.0;                                      // no such row
        };
        s.start();
        s.setActive(true);                                    // notifications on: read, but nobody looks
        QTRY_VERIFY(!s.state().hw.igpu.isEmpty());
        for (int i = 0; i < 3; ++i) { s.pollNow(); QTest::qWait(100); }
        QVERIFY(std::isnan(usage()));
        s.setWatched(true);
        QTRY_VERIFY_WITH_TIMEOUT((s.pollNow(), usage() == 0.0), 3000);        // known, and idle
        s.setWatched(false);
        QTRY_VERIFY_WITH_TIMEOUT((s.pollNow(), std::isnan(usage())), 3000);
        QDir(w.sysRoot() + u"/proc"_s).removeRecursively();
        QDir(w.sysRoot() + u"/sys/bus/pci/devices/"_s + igpu).removeRecursively();
    }
    // A read in /proc that never returns (a fifo nobody writes, in an fdinfo's place): the temperatures go on being read,
    // only the usage is unknown, quitting doesn't wait for it, and what it brings after all is too old to count
    void stuckScanHoldsNothingUp()
    {
        const QString igpu = u"0000:00:02.0"_s;
        const QByteArray client = "drm-driver:\ti915\ndrm-client-id:\t7\ndrm-engine-render:\t5000 ns\n";
        const QString temp = w.sysRoot() + u"/sys/class/hwmon/hwmon0/temp1_input"_s;
        w.pci(igpu, "0x8086", "0x030000", "active");
        w.drmNodes(igpu, { u"renderD128"_s });
        w.write(u"lspci/0000:00:02.0"_s, "Device:\tRaptor Lake-P [Iris Xe Graphics]\n");
        w.fd(100, 3, "/dev/dri/renderD128", "");
        const QByteArray info = QFile::encodeName(w.sysRoot() + u"/proc/100/fdinfo/3"_s);
        QVERIFY(::unlink(info.constData()) == 0 && ::mkfifo(info.constData(), 0600) == 0);
        std::unique_ptr<Sensors> s;
        // The reader gets `what` and the end of the file ("": nothing). Nothing to do if nobody is reading
        const auto release = [&](const QByteArray &what) {
            const int fd = ::open(info.constData(), O_WRONLY | O_NONBLOCK);
            if (fd < 0) return false;
            const bool written = ::write(fd, what.constData(), size_t(what.size())) == what.size();
            ::close(fd);
            return written;
        };
        const auto cleanUp = qScopeGuard([&] {             // (before `s` goes: a failed test must not hang here)
            release("");
            FakeWorld::writeAt(temp, "52000\n");
            QDir(w.sysRoot() + u"/proc"_s).removeRecursively();
            QDir(w.sysRoot() + u"/sys/bus/pci/devices/"_s + igpu).removeRecursively();
        });
        const auto usage = [](const Sensors &sensors) {
            for (const Reading &r : sensors.state().readings)
                if (r.label == u"iGPU"_s) return r.usage;
            return -1.0;                                      // no such row
        };
        s = std::make_unique<Sensors>(paths());
        qint64 clock = 1000000;
        s->now = [&clock] { return clock; };
        s->start();
        s->setWatched(true);
        s->setActive(true);
        QTRY_VERIFY(!s->state().hw.igpu.isEmpty());
        QTRY_COMPARE(s->state().cpu(), 52.0);
        for (int i = 0; i < 3; ++i) { s->pollNow(); QTest::qWait(150); }   // the look through /proc is stuck by now
        FakeWorld::writeAt(temp, "61000\n");
        QTRY_COMPARE_WITH_TIMEOUT((s->pollNow(), s->state().cpu()), 61.0, 3000);
        QVERIFY(std::isnan(usage(*s)));
        // Off and on while it is stuck: what it read belongs to before
        s->setActive(false);
        s->setActive(true);
        QTRY_COMPARE(s->state().cpu(), 61.0);
        QVERIFY(release(client));
        QTest::qWait(300);
        QVERIFY(QFile::remove(QFile::decodeName(info)));
        FakeWorld::writeAt(QFile::decodeName(info), client);
        s->pollNow();
        QTest::qWait(300);
        QVERIFY2(std::isnan(usage(*s)), "compared with a look from before the sensors were off");
        QTRY_COMPARE_WITH_TIMEOUT((s->pollNow(), usage(*s)), 0.0, 3000);
        // Stuck again: the number stays for the moment, and goes once it is too old to be shown as current
        QTest::qWait(200);
        QVERIFY(QFile::remove(QFile::decodeName(info)));
        QVERIFY(::mkfifo(info.constData(), 0600) == 0);
        for (int i = 0; i < 3; ++i) { s->pollNow(); QTest::qWait(150); }
        QCOMPARE(usage(*s), 0.0);
        clock += 3000;
        QTRY_VERIFY_WITH_TIMEOUT((s->pollNow(), std::isnan(usage(*s))), 1000);
        // ... and quitting
        QElapsedTimer t;
        t.start();
        s.reset();
        QVERIFY2(t.elapsed() < 2500, qPrintable(QString::number(t.elapsed())));
        QVERIFY(release(""));                             // the look was left behind: it ends now, on its own
        QTest::qWait(200);
    }
    void pace()
    {
        Sensors s(paths());
        s.start();
        QCOMPARE(s.interval(), 3000);
        s.setFast(false);
        QCOMPARE(s.interval(), 5000);
        s.setFast(true);
        QCOMPARE(s.interval(), 3000);
    }
    void slowSkipsGpu()
    {
        // Not fast: the first round reads the GPU (tick 0), the next three don't (nvidia||skip keeps the last value)
        Sensors s(paths());
        s.start();
        s.setFast(false);
        w.write(u"calls.log"_s, "");
        s.setActive(true);
        QTRY_COMPARE(s.state().gpu(), 47.0);
        QCOMPARE(w.count("nvidia-smi"), 1);
        for (int i = 0; i < 3; ++i) {                         // rounds 2-4: skipped, the value is kept
            s.pollNow();
            QTRY_VERIFY(!s.state().readings.isEmpty());
            QTest::qWait(150);
        }
        QCOMPARE(w.count("nvidia-smi"), 1);
        QCOMPARE(s.state().gpu(), 47.0);
        s.pollNow();                                          // round 5: read again
        QTRY_COMPARE(w.count("nvidia-smi"), 2);
    }
    void staleRoundDropped()
    {
        // A round started before the sensors were turned off and on again must not count as fresh
        Sensors s(paths());
        SensorReader::Options o;
        o.smiTimeoutMs = 600;                                 // a hanging nvidia-smi makes the round slow
        o.smiKillMs = 100;
        s.setReaderOptions(o);
        s.start();
        w.write(u"smi-hang"_s, "");
        s.setActive(true);                                    // round 1 starts (GPU, hangs ~0.6 s)
        QTest::qWait(150);
        FakeWorld::writeAt(w.sysRoot() + u"/sys/class/hwmon/hwmon0/temp1_input"_s, "61000\n");
        QFile::remove(w.cct() + u"/smi-hang"_s);
        s.setActive(false);
        s.setActive(true);                                    // round 1 is still running
        QList<double> seen;
        connect(&s, &Sensors::changed, this, [&] { seen << s.state().cpu(); });
        QTRY_COMPARE_WITH_TIMEOUT(s.state().cpu(), 61.0, 4000);
        QVERIFY2(!seen.contains(52.0), "the stale round's 52 °C was shown");
    }
    void shutdownIsPrompt()
    {
        // Destroyed while nvidia-smi hangs: doesn't wait for its time limit
        auto s = std::make_unique<Sensors>(paths());
        s->start();
        w.write(u"smi-hang"_s, "");
        s->setActive(true);
        QTest::qWait(300);
        QElapsedTimer t;
        t.start();
        s.reset();
        QVERIFY2(t.elapsed() < 1500, qPrintable(QString::number(t.elapsed())));
        QFile::remove(w.cct() + u"/smi-hang"_s);
    }
};

QTEST_GUILESS_MAIN(TstSensors)
#include "tst_sensors.moc"

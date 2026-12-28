// SensorReader on a fake /sys: the lines it reads (hwmon temperatures, fan speeds, NVIDIA, CPU and GPU names).
#include "TestEnv.h"
#include "core/SensorReader.h"
#include "core/Sensors.h"
#include "plugins/Sysfs.h"

#include <QElapsedTimer>
#include <QRegularExpression>

#include <unistd.h>

using namespace Qt::StringLiterals;

class TstReader : public QObject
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
        // hwmon numbers chosen so byte order differs from number order (hwmon10 before hwmon2)
        w.hwmon(0, "ACAD", {});
        w.hwmon(1, "acpitz", { { 1, "", "27800\n" }, { 2, "", "10000\n" } });
        w.hwmon(10, "coretemp", { { 1, "Package id 0", "52000\n" }, { 10, "Core 8", "49000\n" }, { 2, "Core 0", "50000\n" } });
        w.hwmon(2, "hp", { { 1, "", "1000\n" } }, { { 1, "3100\n" }, { 2, "3400\n" }, { 3, "1234" } });   // fan3: no new line
        w.hwmon(3, "nvme", { { 1, "Composite", "40000\n" } });
        w.hwmon(4, "k10temp", { { 1, "", "61000" }, { 2, " Tctl ", " 62000 \n" } });
        FakeWorld::writeAt(w.sysRoot() + u"/sys/class/hwmon/hwmon4/name"_s, "  k10temp \n");       // read -r trims
        w.hwmon(5, "amdgpu", { { 1, "edge", "45000\n" } });
        if (::geteuid() != 0) {                                   // [ -r ] is always true for root
            w.hwmon(6, "i915", { { 1, "", "41000\n" } });
            ::chmod(QFile::encodeName(w.sysRoot() + u"/sys/class/hwmon/hwmon6/temp1_input"_s).constData(), 0);
        }
        // Display devices: an Intel one, an awake NVIDIA card, a sleeping NVIDIA 3D controller, NVIDIA audio
        w.pci(u"0000:00:02.0"_s, "0x8086", "0x030000");
        w.pci(u"0000:0e:00.0"_s, "0x10de", "0x030000", "active");
        w.pci(u"0000:0f:00.0"_s, "0x10de", "0x030200", "suspended");
        w.pci(u"0000:10:00.1"_s, "0x10de", "0x040300", "active");
    }

    void hwmonLines()
    {
        const QString out = SensorReader::round(paths(), false);
        // (first /proc/stat's counters: the real ones, usage|cpu|total|idle)
        QVERIFY2(out.startsWith(u"usage|cpu|"_s) && out.section(u'\n', 0, 0).split(u'|').size() == 4, qPrintable(out));
        const QString hw = out.mid(out.indexOf(u'\n') + 1).section(u"nvidia"_s, 0, 0);
        QCOMPARE(hw, u"acpitz||27800\nacpitz||10000\n"
                     "coretemp|Core 8|49000\ncoretemp|Package id 0|52000\ncoretemp|Core 0|50000\n"
                     "fan|hp|1|3100\nfan|hp|2|3400\n"
                     "k10temp|Tctl|62000\n"
                     "amdgpu|edge|45000\n"_s);
    }

    // A graphics card that sleeps isn't read: amdgpu (before Linux 6.18), xe and i915 would wake it for the answer
    void sleepingCardIsLeftAlone()
    {
        FakeWorld one;
        Paths p;
        p.sysRoot = one.sysRoot();
        const QString power = one.sysRoot() + u"/sys/class/hwmon/hwmon%1/device/power/runtime_status"_s;
        one.hwmon(0, "k10temp", { { 1, "Tctl", "50000\n" } });
        int n = 1;
        for (const char *drv : { "amdgpu", "xe", "i915" }) {
            one.hwmon(n, drv, { { 1, "edge", "45000\n" } }, { { 1, "900\n" } });
            FakeWorld::writeAt(power.arg(n++), "suspended\n");
        }
        const auto lines = [&] {
            QStringList out;
            for (const QString &l : SensorReader::round(p, false).split(u'\n', Qt::SkipEmptyParts))
                if (!l.startsWith(u"usage|"_s) && !l.startsWith(u"nvidia|"_s)) out << l;
            return out;
        };
        QCOMPARE(lines(), (QStringList{ u"k10temp|Tctl|50000"_s, u"amdgpu||asleep"_s, u"xe||asleep"_s, u"i915||asleep"_s }));
        FakeWorld::writeAt(power.arg(1), "active\n");
        QCOMPARE(lines().mid(1, 2), (QStringList{ u"amdgpu|edge|45000"_s, u"fan|amdgpu|1|900"_s }));
    }
    // A card's DRM clients among the processes' file descriptors: once per client, only that card's, nothing while it sleeps
    void drmClientsOfOneCard()
    {
        FakeWorld one;
        Paths p;
        p.sysRoot = one.sysRoot();
        const QString igpu = u"0000:00:02.0"_s;
        one.pci(igpu, "0x8086", "0x030000", "active");
        one.drmNodes(igpu, { u"card1"_s, u"renderD128"_s });
        const QByteArray i915 = "pos:\t0\ndrm-driver:\ti915\ndrm-client-id:\t7\ndrm-pdev:\t0000:00:02.0\n"
                                "drm-total-system0:\t12 KiB\n"
                                "drm-engine-render:\t5000 ns\ndrm-engine-video:\t40 ns\ndrm-engine-capacity-video:\t2\n";
        one.fd(100, 3, "/dev/dri/renderD128", i915);
        one.fd(100, 4, "/dev/dri/renderD128", i915);                       // the same client again (dup)
        one.fd(200, 9, "/dev/dri/card1", i915);                            // ... and in another process
        one.fd(200, 5, "/dev/dri/renderD129", "drm-driver:\ti915\ndrm-client-id:\t8\ndrm-engine-render:\t1 ns\n");   // another card
        one.fd(200, 6, "/dev/null", "drm-driver:\ti915\ndrm-client-id:\t9\ndrm-engine-render:\t1 ns\n");
        one.fd(200, 7, "/dev/dri/card1", "drm-driver:\tsomething\ndrm-client-id:\t10\ndrm-engine-render:\t1 ns\n");   // unknown
        one.fd(200, 8, "/dev/dri/card1", "pos:\t0\nflags:\t02\n");         // says nothing
        const auto lines = [&] {
            QStringList out = SensorReader::drmClients(p, igpu).split(u'\n', Qt::SkipEmptyParts);
            // (drm|client|time: the time is the real clock's)
            for (QString &l : out)
                if (l.count(u'|') == 2) l = l.section(u'|', 0, 1) + (l.section(u'|', 2).toLongLong() > 0 ? u"|t"_s : u"|?"_s);
            out.sort();
            return out;
        };
        QCOMPARE(lines(), (QStringList{ u"drm|7|render|5000||1"_s, u"drm|7|t"_s, u"drm|7|video|40||2"_s }));

        // xe counts GPU cycles, with the total next to them
        one.fd(300, 3, "/dev/dri/renderD128",
               "drm-driver:\txe\ndrm-client-id:\t11\ndrm-cycles-rcs:\t30\ndrm-total-cycles-rcs:\t900\ndrm-engine-capacity-rcs:\t3\n");
        QCOMPARE(lines().filter(u"|11|"_s), (QStringList{ u"drm|11|rcs|30|900|3"_s, u"drm|11|t"_s }));
        // amdgpu names an engine only once the client has used it
        one.fd(301, 3, "/dev/dri/renderD128", "drm-driver:\tamdgpu\ndrm-client-id:\t12\n");
        QCOMPARE(lines().filter(u"|12|"_s), QStringList{ u"drm|12|t"_s });

        // Asleep (or going to sleep): nothing is read, reading an xe client's fdinfo would wake it
        for (const char *state : { "suspended\n", "suspending\n" }) {
            FakeWorld::writeAt(one.sysRoot() + u"/sys/bus/pci/devices/"_s + igpu + u"/power/runtime_status"_s, state);
            QCOMPARE(SensorReader::drmClients(p, igpu), QString());
        }
        FakeWorld::writeAt(one.sysRoot() + u"/sys/bus/pci/devices/"_s + igpu + u"/power/runtime_status"_s, "unsupported\n");
        QVERIFY(!lines().isEmpty());
        QCOMPARE(SensorReader::drmClients(p, u"0000:99:00.0"_s), QString());   // no such card
        QCOMPARE(SensorReader::drmClients(p, QString()), QString());
        const std::atomic<bool> stop{ true };                              // quitting: the look ends
        QCOMPARE(SensorReader::drmClients(p, igpu, &stop), QString());
    }
    // The CPU temperature a fan plugin and the fan helper go by comes from the same drivers as the one that is shown
    void cpuDriversOfTheFansAndOfTheReadings()
    {
        for (const char *drv : { "coretemp", "k10temp", "zenpower" }) {
            FakeWorld one;
            one.hwmon(3, drv, { { 1, "", "51000\n" } });
            Paths p;
            p.sysRoot = one.sysRoot();
            SensorParser shown;
            shown.parse(SensorReader::round(p, false), 0);
            QCOMPARE(shown.cpu(), 51.0);
            QCOMPARE(sysfs::readMilliCelsius(sysfs::cpuTempFile(p)), 51.0);
        }
    }

    // A CPU sensor that answers without measuring is left out, and another one of the CPU's tells
    void implausibleCpuTemperature()
    {
        for (const char *bad : { "0\n", "-5000\n", "125001\n", "4294967295\n" }) {
            FakeWorld one;
            one.hwmon(0, "acpitz", { { 1, "", bad }, { 2, "", "40000\n" } });
            one.hwmon(1, "coretemp", { { 1, "Package id 0", bad }, { 2, "Core 0", "71000\n" } });
            Paths p;
            p.sysRoot = one.sysRoot();
            SensorParser shown;
            shown.parse(SensorReader::round(p, false), 0);
            QCOMPARE(shown.cpu(), 71.0);
            one.hwmon(1, "coretemp", { { 2, "Core 0", bad } });
            shown.parse(SensorReader::round(p, false), 0);
            QCOMPARE(shown.cpu(), 40.0);
            one.hwmon(0, "acpitz", { { 2, "", bad } });
            shown.parse(SensorReader::round(p, false), 0);
            QVERIFY(std::isnan(shown.cpu()));
            one.hwmon(1, "coretemp", { { 1, "Package id 0", "125000\n" } });
            shown.parse(SensorReader::round(p, false), 0);
            QCOMPARE(shown.cpu(), 125.0);
        }
    }

    void nvidiaNotAGpuRound()
    {
        w.write(u"calls.log"_s, "");
        const QString out = SensorReader::round(paths(), false);
        QVERIFY(out.endsWith(u"nvidia||skip\nnvidia||asleep\n"_s));
        QCOMPARE(w.count("nvidia-smi"), 0);
    }
    void nvidiaValue()
    {
        w.write(u"calls.log"_s, "");
        w.write(u"smi-temp"_s, "50\n48\n");                      // two cards: the first one's, like ${t%%[!0-9]*}
        const QString out = SensorReader::round(paths(), true);
        QVERIFY2(out.endsWith(u"nvidia||50000\nnvidia||asleep\n"_s), qPrintable(out));
        QCOMPARE(w.count("nvidia-smi --query-gpu=temperature.gpu,utilization.gpu --format=csv,noheader,nounits"), 1);
        QFile::remove(w.cct() + u"/smi-temp"_s);
    }
    void nvidiaFails()
    {
        w.write(u"smi-temp"_s, " 50\n");                         // not starting with a digit
        QVERIFY(SensorReader::round(paths(), true).endsWith(u"nvidia||fail\nnvidia||asleep\n"_s));
        QFile::remove(w.cct() + u"/smi-temp"_s);
        QVERIFY(SensorReader::round(paths(), true).endsWith(u"nvidia||fail\nnvidia||asleep\n"_s));   // no output
    }
    void nvidiaHangs()
    {
        w.write(u"smi-hang"_s, "");
        SensorReader::Options o;
        o.smiTimeoutMs = 300;
        o.smiKillMs = 300;
        QElapsedTimer t;
        t.start();
        QVERIFY(SensorReader::round(paths(), true, o).endsWith(u"nvidia||fail\nnvidia||asleep\n"_s));
        QVERIFY(t.elapsed() < 3000);
        QFile::remove(w.cct() + u"/smi-hang"_s);
    }
    void nvidiaNotInstalled()
    {
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", "/nonexistent");
        const QString out = SensorReader::round(paths(), true);
        qputenv("PATH", path);
        QVERIFY2(out.endsWith(u"amdgpu|edge|45000\nnvidia||asleep\n"_s), qPrintable(out));   // command -v fails: no line
    }

    void hwInfo()
    {
        w.write(u"lspci/0000:00:02.0"_s, "Slot:\t00:02.0\nSDevice:\tSub\nDevice:\tRaptor Lake-P [Iris Xe Graphics]\tx\n");
        w.write(u"lspci/0000:0e:00.0"_s, "Device:\tNVIDIA GeForce RTX 3050\n");
        const QStringList l = SensorReader::hwInfo(paths()).split(u'\n');
        QVERIFY2(QRegularExpression(u"^cpu\\|.*\\|[0-9]+$"_s).match(l[0]).hasMatch(), qPrintable(l[0]));
        QCOMPARE(l[1], u"gpu|0x8086|0000:00:02.0|Raptor Lake-P [Iris Xe Graphics]"_s);
        QCOMPARE(l[2], u"gpu|0x10de|0000:0e:00.0|NVIDIA GeForce RTX 3050"_s);   // no driver file: lspci
        QCOMPARE(l[3], u"gpu|0x10de|0000:0f:00.0|NVIDIA GPU"_s);                // asleep: lspci is not run
        QCOMPARE(l.size(), 5);                                                   // (the audio device isn't a display)
        QVERIFY(!w.calls().contains("lspci -s 0000:0f:00.0"));
    }
};

QTEST_GUILESS_MAIN(TstReader)
#include "tst_reader.moc"

#pragma once

// The driver files a JsonFanSpec names, in the hwmon folder it matched (Qt Core only): finding the folder, checking it
// is still that driver's, what the files say, and writing modes and speeds by the spec's rules. solwindd's JsonFan and
// solwind-helper use this one copy, so both write the same values the same way, and neither knows what a file's number
// means: they speak of modes and per cent.

#include "JsonFanSpec.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

class FanDriver
{
public:
    enum class Problem { None, NotThere, Nbfc, NotWritable, WriteFailed };
    // What decides a fan's speed now
    enum class Mode {
        Unknown,                           // the file couldn't be read this time
        Untold,                            // the driver never tells: its mode file can only be written (dell_smm)
        Automatic,                         // the firmware
        Manual,                            // the speed written to it
        Other,                             // neither value of the spec (pwm<N>_enable 0: full speed)
    };

    // %: solwindd takes a fan given this speed or more that reads 0 RPM for a stopped one and hands it back
    // (JsonFan::notTurning). Below it nobody notices, so solwind plugin measure offers less only where it saw every fan start
    static constexpr int mustTurnFrom = 50;

    FanDriver(JsonFanSpec spec, Paths paths);
    // The spec's driver folder on this laptop ("" if it isn't there, or the DMI match fails)
    static QString find(const JsonFanSpec &spec, const Paths &paths);
    static QStringList needs(const JsonFanSpec &spec);   // the files that folder must have

    const JsonFanSpec &spec() const { return m_spec; }
    JsonFanSpec &spec() { return m_spec; }
    const Paths &paths() const { return m_paths; }
    const QString &dir() const { return m_dir; }
    // The driver loaded again can come back as another hwmon<n>, and its old number can be another driver's now:
    // looked up again when the folder isn't this driver's any more. true: the folder changed
    bool relocate();
    bool sameDriver() const;               // dir() is still the driver's folder (its name, its mode file)
    // ---------- what the files say ----------
    QList<Mode> modes() const;             // one per fan (one mode file for all: the same for each); see distrust()
    // How fast it runs, %: pwm<N> says it. The other kinds of speed files only say what was asked of the fan: its RPM of
    // the driver's top one then. nullopt: the driver doesn't tell
    std::optional<double> speed(int fan) const;
    // What a Clevo's firmware tells of a fan (Speed::Clevo, as root only; nullopt with every other kind)
    struct Told { double percent, celsius; };
    std::optional<Told> told(int fan) const;
    std::optional<qint64> rpm(int fan) const;     // nullopt: no "rpm" file, or it couldn't be read
    bool standsStill() const;              // no fan turns: every "rpm" file that can be read says 0, and one can
    // What each fan runs at for these speeds (-1: automatic). With one mode file for all of them a fan asked to be
    // automatic next to one with a speed runs at the highest speed asked
    QList<int> runsAt(const QList<int> &pct) const;
    // ---------- writing ----------
    QStringList modeFiles() const;         // one, or one per fan
    QStringList speedFiles(int fan) const; // one, or every point of its curve
    QStringList writeFiles() const;        // the mode files and every speed file
    // The values a fan's speed file takes from Solwind: for 0 % (the plugin's and the driver's lower limit; never one
    // that means automatic) and for 100 %, in steps: an RPM target the driver keeps only multiples of (fan<N>_div) is
    // rounded up here, or it would be rounded down there. nullopt: the driver doesn't say (fan<N>_min, fan<N>_max)
    struct Range { int low, high, step = 1; };
    std::optional<Range> range(int fan) const;
    std::optional<int> valueOf(int fan, int percent) const;
    int lowestPercent(int fan) const;      // what a lower percentage runs at
    // Writes the speeds (per fan, -1: automatic). mode: as last known, per fan, updated with what was written.
    // writable / nbfc: as last seen. On a failed write *error is the system's message.
    Problem apply(const QList<int> &pct, QList<Mode> &mode, bool writable, bool nbfc, QString *error);
    // Every fan that isn't automatic goes there. What failed, "<file>: <the system's message>"; empty: all are.
    // (The message can be empty: a curve's factory points didn't come back, but every write that was left worked)
    QStringList handBack();
    // Mode files whose "automatic" proves nothing: that write failed (hp-wmi, the DKMS module 0.0.4, hp_wmi_hwmon_write: it notes the
    // new mode before it sends the command, so a refused 2 reads 2, and the fan runs on as before). modes() says Manual for
    // them, until a write to the file takes. Only this object knows it: another one for the same fans has to be told, and so
    // has one after a process that died, by whoever knows that the fans were its (distrust(modeFiles()))
    const QStringList &distrusted() const { return m_distrusted; }
    void distrust(const QStringList &files);     // (those that aren't mode files of this plugin don't count)
    bool unsure() const { return !m_distrusted.isEmpty(); }
    // Every mode file on manual, or that doesn't prove it isn't, goes to automatic (a hand-back for fans nothing
    // watches: after a crash "not known" must not be taken for "automatic")
    struct LeftManual { QStringList done, failed; };       // the files; "<file>: <the system's message>"
    LeftManual handBackLeftManual();
    // The command that does it without this process, exit code 1 if a fan didn't go back (no shell expansion of anything
    // from the file)
    QStringList handBackCommand() const;

private:
    std::optional<double> written(int fan) const; // %, what the speed file says; nullopt: it couldn't be read
    std::optional<qint64> value(const QString &file) const;
    QByteArray text(int value) const;             // a value as the file takes it
    bool put(const QString &file, int value, QString *error) const;
    bool putClevo(const QList<int> &run, QString *error) const;        // every fan's speed, in one command
    bool putAutomatic(const QString &modeFile, QString *error);        // (the only one that writes it, and notes how it went)
    // What a mode file reads proves that the firmware drives the fan
    bool provesAutomatic(const QString &modeFile, std::optional<qint64> value) const;
    // Fans that share a mode file switch together: all of them, or each one alone
    QList<QList<int>> groups() const;
    // One group: back to automatic / at these speeds (runsAt()). mode follows what was written
    bool release(const QList<int> &fans, QList<Mode> &mode, QString *error);
    bool drive(const QList<int> &fans, const QList<int> &run, QList<Mode> &mode, QString *error);

    JsonFanSpec m_spec;
    Paths m_paths;
    QString m_dir;
    mutable QString m_rpmDir;              // rpmHwmon's folder, as last found
    QStringList m_distrusted;
};

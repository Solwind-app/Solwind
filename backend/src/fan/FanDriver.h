#pragma once

// The driver files a JsonFanSpec names, in the hwmon folder it matched (Qt Core only): finding the folder, checking it
// is still that driver's, and writing modes and speeds by the spec's rules. solwindd's JsonFan and solwind-helper use
// this one copy, so both write the same values the same way.

#include "JsonFanSpec.h"

#include <QList>
#include <QString>
#include <QStringList>

class FanDriver
{
public:
    enum class Problem { None, NotThere, Nbfc, NotWritable, WriteFailed };

    FanDriver(JsonFanSpec spec, Paths paths);
    // The spec's driver folder on this laptop ("" if it isn't there, or the DMI match fails)
    static QString find(const JsonFanSpec &spec, const Paths &paths);

    const JsonFanSpec &spec() const { return m_spec; }
    JsonFanSpec &spec() { return m_spec; }
    const Paths &paths() const { return m_paths; }
    const QString &dir() const { return m_dir; }
    // The driver loaded again can come back as another hwmon<n>, and its old number can be another driver's now:
    // looked up again when the folder isn't this driver's any more. true: the folder changed
    bool relocate();
    bool sameDriver() const;               // dir() is still the driver's folder (its name, its mode file)
    QStringList modeFiles() const;         // one, or one per fan
    QStringList writeFiles() const;        // the mode files and every pwm file
    int pwmOf(int percent) const;          // the value a percentage is written as, the lower limit included
    bool put(const QString &file, int value, QString *error) const;
    // Writes the speeds (per fan, -1: automatic). mode: the mode files' values as last known (one, or one per fan),
    // updated with what was written. writable / nbfc: as last seen. On a failed write *error is the system's message.
    Problem apply(const QList<int> &pct, QList<int> &mode, bool writable, bool nbfc, QString *error) const;
    // Every mode file found on manual goes to automatic (a hand-back for fans nothing watches); the files written
    QStringList handBackLeftManual() const;
    // The command that does the same without this process (no shell expansion of anything from the file)
    QStringList handBackCommand() const;

private:
    JsonFanSpec m_spec;
    Paths m_paths;
    QString m_dir;
};

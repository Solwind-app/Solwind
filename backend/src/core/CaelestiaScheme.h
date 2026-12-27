#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QStringList>

// The colours of Caelestia's current scheme the keyboard's "theme" source uses (only read:
// ~/.local/state/caelestia/scheme.json; Caelestia's files are never written). Followed through edits, a replace by
// rename, a delete and a re-create. A file that can't be read or parsed keeps the colours from before; until one is
// read, Caelestia's default colours.
class CaelestiaScheme : public QObject
{
    Q_OBJECT
public:
    explicit CaelestiaScheme(const QString &path, QObject *parent = nullptr);

    bool found() const { return m_found; }      // a scheme was read (else the colours are only the defaults)
    QColor primary() const { return m_primary; }
    QColor secondary() const { return m_secondary; }
    QColor tertiary() const { return m_tertiary; }
    QStringList accents() const { return m_accents; }   // "#rrggbb", in the order of the scheme's accent keys

signals:
    void changed();

private:
    void load();
    void watch();

    QString m_path;
    bool m_found = false;
    QFileSystemWatcher m_watcher;
    QColor m_primary{ QColor::fromString(u"#d0bcff") }, m_secondary{ QColor::fromString(u"#ccc2dc") },
        m_tertiary{ QColor::fromString(u"#efb8c8") };
    QStringList m_accents;
};

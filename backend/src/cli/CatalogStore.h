#pragma once

#include "Catalog.h"

#include <optional>

// Which plugin catalog is used: the one that came with this Solwind, or a newer one the project published since. A
// published one counts only if it is signed with a key this Solwind knows and isn't older than what is here already, so
// neither the server nor an account on it can give out plugins the project didn't sign (docs/PLUGINS.md "How a plugin
// gets to you").
//
// Published: the branch `catalog` of the catalog's repository, with catalog.json and catalog.json.sig, an OpenSSH
// signature (ssh-keygen -Y sign) for exactly this purpose. Kept in your home and checked again at every use.
namespace PluginTool {
class CatalogStore
{
public:
    struct Files {
        QString bundled;                  // the catalog that came with this Solwind (plugin-catalog.json)
        QString signers;                  // the keys (ssh-keygen's allowed signers). None in it: only the bundled one is used
        QString kept;                     // the file a published one is kept in, with its signature
    };
    explicit CatalogStore(Files files) : m_files(std::move(files)) {}

    struct Loaded {
        Catalog catalog;
        bool published = false;           // else the bundled one
    };
    // The newest one here; nullopt and why: there is none that can be read. A plugin whose newest version needs a newer
    // Solwind also has the commit that came with this one, if it had it (Entry::older)
    std::optional<Loaded> load(QString *why) const;

    enum class Refresh {
        Off,                              // no key: nothing is published for this Solwind
        Recent,                           // asked less than maxAgeS ago
        Same, New,                        // asked: nothing newer / a newer one is here now
        Failed,                           // couldn't ask (no network, no git)
        Refused,                          // what the server has may not be used
    };
    struct Asked { Refresh what; QString why = {}; };
    // Asks the server for a newer one. What is here stays whatever comes back
    Asked refresh(qint64 maxAgeS, int timeoutMs) const;

private:
    // A catalog with the text it was read from (what a signature is of, and what two with one number are compared by)
    struct Text {
        QByteArray json;
        Catalog catalog;
    };
    struct Signed { QByteArray json, signature; };

    bool hasKeys() const;
    bool signedWell(const Signed &s, QString *why) const;
    std::optional<Text> bundled(QString *why) const;
    std::optional<Text> kept() const;     // nullopt: none, or it doesn't count (any more)
    bool keep(const Signed &s, QString *why) const;
    // What the server has; nullopt: *asked says what went wrong
    std::optional<Signed> download(const QString &repository, int timeoutMs, Asked *asked) const;

    Files m_files;
};
}

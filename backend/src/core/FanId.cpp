#include "FanId.h"

#include <QCryptographicHash>
#include <QSet>

using namespace Qt::StringLiterals;

namespace FanId {

QString json(const QString &pluginId, const QString &device, const QString &speedFile)
{
    return u"json:"_s + pluginId + u':' + device + u':' + speedFile;
}

QString escaped(const QString &part)
{
    const QByteArray b = part.toUtf8();
    QString out;
    for (qsizetype i = 0; i < b.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(b[i]);
        const bool end = (i == 0 || i == b.size() - 1) && c == ' ';
        if (c < 0x20 || c > 0x7e || c == '%' || end) out += u'%' + QString::number(c, 16).rightJustified(2, u'0').toUpper();
        else out += QLatin1Char(char(c));
    }
    // (an id is at most 200 characters: a long part keeps its start and a hash of the whole)
    if (out.size() > 150) {
        const QString h = QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex().left(16));
        out = out.left(130) + u'~' + h;
    }
    return out;
}

QString nbfc(const QString &config, int fan) { return u"nbfc:"_s + escaped(config) + u':' + QString::number(fan); }

QString positional(int fan) { return u"#"_s + QString::number(fan); }

std::optional<int> position(const QString &key)
{
    if (!key.startsWith(u'#') || key.size() < 2) return std::nullopt;
    bool ok = false;
    const int n = key.mid(1).toInt(&ok);
    return ok && n >= 0 && positional(n) == key ? std::optional<int>(n) : std::nullopt;
}

QString check(const QString &id)
{
    if (id.isEmpty()) return u"empty"_s;
    if (id.size() > 200) return u"longer than 200 characters"_s;
    for (const QChar c : id)
        if (c.unicode() < 0x20 || c.unicode() > 0x7e) return u"a character that isn't printable ASCII"_s;
    if (id.front() == u' ' || id.back() == u' ') return u"a space at an end"_s;
    if (id.front() == u'#') return u"starts with # (positions are the core's)"_s;
    return QString();
}

QString checkAll(const QStringList &ids)
{
    QSet<QString> seen;
    for (const QString &id : ids) {
        if (const QString why = check(id); !why.isEmpty()) return u"\"%1\": %2"_s.arg(id, why);
        if (seen.contains(id)) return u"\"%1\" given twice"_s.arg(id);
        seen.insert(id);
    }
    return QString();
}

namespace {
bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool digit(char c) { return c >= '0' && c <= '9'; }
int hex(QChar c)
{
    const char16_t u = c.unicode();
    if (u >= '0' && u <= '9') return u - '0';
    if (u >= 'a' && u <= 'f') return u - 'a' + 10;
    return -1;                                            // (sd_bus_path_encode writes lower case only)
}
}

QString pathElement(const QString &id)
{
    if (id.isEmpty()) return u"_"_s;
    const QByteArray b = id.toUtf8();
    QString out;
    static const char digits[] = "0123456789abcdef";
    for (qsizetype i = 0; i < b.size(); ++i) {
        const char c = b[i];
        if (alpha(c) || (i > 0 && digit(c))) out += QLatin1Char(c);
        else {
            const unsigned char u = static_cast<unsigned char>(c);
            out += u'_';
            out += QLatin1Char(digits[u >> 4]);
            out += QLatin1Char(digits[u & 15]);
        }
    }
    return out;
}

std::optional<QString> fromPathElement(const QString &element)
{
    if (element == u"_"_s) return QString();
    QByteArray b;
    for (qsizetype i = 0; i < element.size(); ++i) {
        const QChar c = element[i];
        if (c == u'_') {
            if (i + 2 >= element.size()) return std::nullopt;
            const int h = hex(element[i + 1]), l = hex(element[i + 2]);
            if (h < 0 || l < 0) return std::nullopt;
            b += char(h * 16 + l);
            i += 2;
        } else if (c.unicode() < 128 && (alpha(char(c.unicode())) || (i > 0 && digit(char(c.unicode()))))) {
            b += char(c.unicode());
        } else {
            return std::nullopt;
        }
    }
    const QString s = QString::fromUtf8(b);
    return pathElement(s) == element ? std::optional<QString>(s) : std::nullopt;   // (one spelling only)
}

}

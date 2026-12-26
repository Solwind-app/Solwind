#include "Api.h"

#include <QFile>
#include <QXmlStreamReader>

#include <limits>

using namespace Qt::StringLiterals;

const QString solwindapi::service = u"solwind.Daemon"_s;

namespace {
solwindapi::Object read(const QString &name, const QString &path, const QString &iface)
{
    solwindapi::Object o{ name, path, iface, {}, {} };
    QFile f(u":/solwind/api/"_s + iface + u".xml"_s);
    if (!f.open(QIODevice::ReadOnly)) qFatal("solwind: the interface description of %s isn't built in", qPrintable(iface));
    QXmlStreamReader x(&f);
    QString method;
    while (!x.atEnd()) {
        if (x.readNext() == QXmlStreamReader::EndElement && x.name() == "method"_L1) method.clear();
        if (!x.isStartElement()) continue;
        const auto a = [&](QLatin1StringView n) { return x.attributes().value(n).toString(); };
        if (x.name() == "property"_L1) o.properties.insert(a("name"_L1), a("type"_L1));
        else if (x.name() == "method"_L1) { method = a("name"_L1); o.methods.insert(method, {}); }
        else if (x.name() == "arg"_L1 && !method.isEmpty() && a("direction"_L1) == "in"_L1)
            o.methods[method].append({ a("name"_L1), a("type"_L1) });
    }
    return o;
}
} // namespace

QVariantMap solwindapi::Object::empty() const
{
    QVariantMap m;
    for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
        const QString &t = it.value();
        m.insert(it.key(), t == u"b"_s ? QVariant(false)
                         : t == u"s"_s ? QVariant(QString())
                         : t == u"d"_s ? QVariant(std::numeric_limits<double>::quiet_NaN())
                         : t == u"a{sv}"_s ? QVariant(QVariantMap())
                         : t.startsWith(u'a') ? QVariant(QVariantList())
                                              : QVariant(0));
    }
    return m;
}

const QList<solwindapi::Object> &solwindapi::objects()
{
    static const QList<Object> all{ read(u"daemon"_s, u"/solwind"_s, u"solwind.Daemon"_s), read(u"fans"_s, u"/solwind/Fans"_s, u"solwind.Fans"_s),
                                    read(u"sensors"_s, u"/solwind/Sensors"_s, u"solwind.Sensors"_s),
                                    read(u"keyboard"_s, u"/solwind/Keyboard"_s, u"solwind.Keyboard"_s) };
    return all;
}

const solwindapi::Object *solwindapi::object(const QString &name)
{
    for (const Object &o : objects()) if (o.name == name) return &o;
    return nullptr;
}

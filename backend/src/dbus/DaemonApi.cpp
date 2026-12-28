#include "DaemonApi.h"

#include "ClientHints.h"

#include "core/I18n.h"
#include "core/Paths.h"
#include "core/PluginDraft.h"
#include "core/PluginLoader.h"
#include "core/Settings.h"

#include <QCoreApplication>
#include <QDBusMessage>
#include <QThread>
#include <QTimer>

using namespace Qt::StringLiterals;

DaemonApi::DaemonApi(const Paths &paths, Settings &settings, const I18n &i18n, bool settingsLoaded, ClientHints *hints,
                     QObject *parent)
    : QObject(parent), m_paths(paths), m_settings(settings), m_i18n(i18n), m_settingsLoaded(settingsLoaded), m_hints(hints)
{
}

QString DaemonApi::version() const { return QStringLiteral(SOLWIND_VERSION); }
QString DaemonApi::language() const { return m_i18n.lang(); }
QString DaemonApi::savedLanguage() const { return m_settings.uiLang(); }
bool DaemonApi::notifyEnabled() const { return m_settings.notifyOn(u"enabled"_s); }
bool DaemonApi::notifyProfile() const { return m_settings.notifyOn(u"profile"_s); }
bool DaemonApi::trayEnabled() const { return m_settings.uiOn(u"tray"_s); }

VariantMapList DaemonApi::plugins() const
{
    VariantMapList out;
    if (loader)
        for (const PluginLoader::Plugin &p : loader->plugins())
            out.append({ { u"id"_s, p.id }, { u"brand"_s, p.brand }, { u"module"_s, p.module }, { u"kind"_s, p.kind },
                         { u"version"_s, p.version }, { u"description"_s, p.description }, { u"file"_s, p.file },
                         { u"used"_s, p.used }, { u"format"_s, p.format }, { u"testing"_s, p.testing } });
    return out;
}

VariantMapList DaemonApi::pluginFailures() const
{
    VariantMapList out;
    if (loader) for (const PluginLoader::Failure &f : loader->failures()) out.append({ { u"file"_s, f.file }, { u"why"_s, f.why } });
    return out;
}

QVariantMap DaemonApi::Status() const
{
    QVariantMap m{
        { u"version"_s, version() },
        { u"apiVersion"_s, apiVersion() },
        { u"pid"_s, QCoreApplication::applicationPid() },
        { u"settingsPath"_s, m_settings.path() },
        { u"settingsLoaded"_s, m_settingsLoaded },
        { u"sysRoot"_s, m_paths.sysRoot },
        { u"mode"_s, mode() },
    };
    if (extraStatus) m.insert(extraStatus());
    return m;
}

void DaemonApi::Watch(const QString &topic)
{
    if (!calledFromDBus() || !m_hints) return;
    if (!ClientHints::validTopic(topic)) {
        sendErrorReply(QDBusError::InvalidArgs, u"unknown topic: "_s + topic + u" (window | fans)"_s);
        return;
    }
    m_hints->watch(message().service(), topic);
}

void DaemonApi::Unwatch(const QString &topic)
{
    if (!calledFromDBus() || !m_hints) return;
    if (!ClientHints::validTopic(topic)) {
        sendErrorReply(QDBusError::InvalidArgs, u"unknown topic: "_s + topic + u" (window | fans)"_s);
        return;
    }
    m_hints->unwatch(message().service(), topic);
}

QVariantMap DaemonApi::LastRefusal() const
{
    return calledFromDBus() && m_hints ? m_hints->lastRefusal(message().service()) : QVariantMap();
}

void DaemonApi::SetNotify(const QString &key, bool on)
{
    if (!calledFromDBus()) return;
    if (key != u"enabled"_s && key != u"profile"_s) {
        sendErrorReply(QString(DBusUtil::errUsage), u"notify: enabled | profile"_s);
        return;
    }
    m_settings.setNotify(key, on);
}

void DaemonApi::SetLanguage(const QString &lang)
{
    if (!calledFromDBus()) return;
    if (!lang.isEmpty() && lang != u"tr"_s && lang != u"en"_s) {
        sendErrorReply(QString(DBusUtil::errUsage), u"tr | en"_s);
        return;
    }
    m_settings.setUiLang(lang);
}

void DaemonApi::SetUi(const QString &key, bool on)
{
    if (!calledFromDBus()) return;
    if (key != u"tray"_s) {
        sendErrorReply(QString(DBusUtil::errUsage), u"ui: tray"_s);
        return;
    }
    m_settings.setUi(key, on);
}

VariantMapList DaemonApi::ProbePlugins(QStringList &)
{
    if (!calledFromDBus()) return {};
    setDelayedReply(true);
    const QDBusMessage msg = QDBusContext::message();
    QDBusConnection conn = connection();
    // (copies only: the thread touches nothing of solwindd's; the texts in today's language)
    const Paths paths = m_paths;
    // (the language's dictionary copied, implicitly shared: nothing of solwindd's is read from the thread, which may
    // outlive a quit)
    const QHash<QString, QString> dict = m_i18n.lang() == u"en"_s ? QHash<QString, QString>() : m_i18n.dict().value(m_i18n.lang());
    QThread *worker = QThread::create([msg, conn, paths, dict]() mutable {
        const auto t = [&](const QString &s) { return dict.value(s, s); };
        QStringList notes;
        VariantMapList out;
        const auto add = [&](const QList<plugindraft::Draft> &ds, const QString &kind) {
            for (const plugindraft::Draft &d : ds)
                out.append({ { u"id"_s, d.id }, { u"kind"_s, kind }, { u"dir"_s, d.dir }, { u"json"_s, QString::fromUtf8(d.json) },
                             { u"read"_s, d.read }, { u"verify"_s, d.verify } });
        };
        add(plugindraft::fans(paths, &notes, t), u"fan"_s);
        add(plugindraft::keyboard(paths, &notes, t), u"keyboard"_s);
        conn.send(msg.createReply(QVariantList{ QVariant::fromValue(out), notes }));
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    return {};
}

void DaemonApi::Quit()
{
    // Queued: the D-Bus reply to this call goes out first
    QTimer::singleShot(0, this, &DaemonApi::quitRequested);
}

#include "ToolProcess.h"

#include <QFile>
#include <QProcess>

#include <csignal>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace PluginTool {

QProcessEnvironment toolEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString &k : env.keys()) if (k.startsWith(u"GIT_"_s)) env.remove(k);
    env.insert(u"GIT_CONFIG_NOSYSTEM"_s, u"1"_s);
    env.insert(u"GIT_CONFIG_GLOBAL"_s, u"/dev/null"_s);
    env.insert(u"GIT_TERMINAL_PROMPT"_s, u"0"_s);
    env.insert(u"GIT_ALLOW_PROTOCOL"_s, u"https:file"_s);
    env.insert(u"LC_ALL"_s, u"C"_s);
    return env;
}

int runLogged(const QString &program, const QStringList &args, const QString &dir, int timeoutMs, const QString &log)
{
    QFile l(log);
    if (l.open(QIODevice::Append)) l.write((u"$ "_s + program + u' ' + args.join(u' ') + u'\n').toUtf8());
    l.close();
    QProcess p;
    p.setProcessEnvironment(toolEnvironment());
    // A group of its own: on a time-out the whole build goes (make / ninja and the compilers), not only cmake
    p.setChildProcessModifier([] { ::setpgid(0, 0); });
    p.setWorkingDirectory(dir);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.setStandardOutputFile(log, QIODevice::Append);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(program, args);
    if (!p.waitForStarted(10000)) return -1;
    if (!p.waitForFinished(timeoutMs)) {
        if (p.processId() > 0) ::kill(-pid_t(p.processId()), SIGKILL);
        p.waitForFinished(5000);
        return -1;
    }
    return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}
}

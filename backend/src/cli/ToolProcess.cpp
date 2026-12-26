#include "ToolProcess.h"

#include <QFile>
#include <QProcess>
#include <QRegularExpression>

#include <csignal>
#include <sys/resource.h>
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

std::optional<QByteArray> toolOutput(const QString &program, const QStringList &args, int timeoutMs, QString *error, const QByteArray &input,
                                     qint64 maxFile)
{
    QProcess p;
    p.setProcessEnvironment(toolEnvironment());
    p.setChildProcessModifier([maxFile] {
        ::setpgid(0, 0);
        const rlimit most{ rlim_t(maxFile), rlim_t(maxFile) };
        if (maxFile > 0) ::setrlimit(RLIMIT_FSIZE, &most);
    });
    p.start(program, args);
    if (!p.waitForStarted(10000)) { *error = u"%1: %2"_s.arg(program, p.errorString()); return std::nullopt; }
    if (!input.isEmpty()) p.write(input);
    p.closeWriteChannel();
    if (!p.waitForFinished(timeoutMs)) {
        if (p.processId() > 0) ::kill(-pid_t(p.processId()), SIGKILL);
        p.waitForFinished(5000);
        *error = u"no answer in %1 s"_s.arg(timeoutMs / 1000);
        return std::nullopt;
    }
    if (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) return p.readAllStandardOutput();
    // (git says why on its "fatal:" line and goes on after it)
    QByteArray text = p.readAllStandardError().trimmed();
    if (text.isEmpty()) text = p.readAllStandardOutput().trimmed();   // (ssh-keygen, about a key it doesn't know)
    const QStringList said = QString::fromUtf8(text).split(u'\n');
    const QStringList fatal = said.filter(QRegularExpression(u"\\A(fatal|error): "_s));
    *error = !fatal.isEmpty() ? fatal.first() : !said.last().isEmpty() ? said.last() : u"%1 failed"_s.arg(program);
    return std::nullopt;
}
}

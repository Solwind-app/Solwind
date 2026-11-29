// solwind-helper: the root helper that writes fan files (docs/HELPER.md).
//   solwind-helper              serve (systemd socket activation: solwind-helper.socket; else $SOLWIND_HELPER_SOCKET
//                               or /run/solwind/helper.sock)
//   solwind-helper --hand-back  every mode file of a plugin that may write, left on manual, back to automatic
//                               (the service's ExecStopPost, after a crash or a kill)
#include "HelperServer.h"
#include "core/SystemdWatchdog.h"
#include "core/UnixSignals.h"

#include <QCoreApplication>

#include <csignal>
#include <cstdio>
#include <unistd.h>

using namespace Qt::StringLiterals;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    HelperServer server(HelperOptions::fromEnvironment());
    if (args == QStringList{ u"--hand-back"_s }) {
        server.handBackLeftManual();
        return 0;
    }
    if (!args.isEmpty()) {
        std::fprintf(stderr, "usage: solwind-helper [--hand-back]\n");
        return 2;
    }
    // (left by a helper that died: nothing watches those fans)
    server.handBackLeftManual();
    bool listening = false;
    const QByteArray pid = qgetenv("LISTEN_PID"), fds = qgetenv("LISTEN_FDS");
    for (const char *v : { "LISTEN_PID", "LISTEN_FDS", "LISTEN_FDNAMES" }) qunsetenv(v);
    if (!pid.isEmpty() && pid.toLongLong() == qint64(::getpid())) {
        if (fds != "1") { std::fprintf(stderr, "solwind-helper: expected one socket from systemd, got %s\n", fds.constData()); return 1; }
        listening = server.listenFd(3);                   // SD_LISTEN_FDS_START
    } else {
        const QString path = qEnvironmentVariable("SOLWIND_HELPER_SOCKET", u"/run/solwind/helper.sock"_s);
        listening = server.listenPath(path);
    }
    if (!listening) { std::fprintf(stderr, "solwind-helper: can't listen on its socket\n"); return 1; }
    UnixSignals unixSignals;
    QObject::connect(&unixSignals, &UnixSignals::received, &app, [&](int) {
        server.endLease(u"the helper stops"_s);
        app.quit();
    });
    SystemdWatchdog watchdog;
    watchdog.start();
    return app.exec();
}

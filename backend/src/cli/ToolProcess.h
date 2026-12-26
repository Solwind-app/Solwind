#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

// Running git, cmake and the like for solwind-plugin.
namespace PluginTool {
// For git and cmake: nothing of your shell or your git configuration steers git (GIT_DIR and the like, url.*.insteadOf,
// filter drivers, fsmonitor); never ask for a password (the repository is public); only https or a local path,
// nothing that runs a command (ext::). (A proxy still works through http_proxy / https_proxy.)
QProcessEnvironment toolEnvironment();
// Runs a program, its output into the log file; the exit code, -1 if it didn't start or took too long
int runLogged(const QString &program, const QStringList &args, const QString &dir, int timeoutMs, const QString &log);
}

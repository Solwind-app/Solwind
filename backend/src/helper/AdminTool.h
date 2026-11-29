#pragma once

// solwind-helper's administrator commands (run as root through pkexec / sudo by `solwind helper ...`; docs/HELPER.md):
// they change only the helper's own files, after checking them like the helper does.
//   --allow <uid> / --deny <uid>   helper.conf's "allow" list
//   --install                      a JSON fan plugin from stdin (never a path: nothing root reads is chosen by a link),
//                                  checked, written as <plugins>/<Brand>/<name>.plugin.json, owner's, 0644
//   --remove <Brand>/<name>        that file
//   --test <Brand>/<name> [off]    the test mode mark in /run (2 h, this boot)

#include "HelperServer.h"

#include <QStringList>
#include <QTextStream>

int adminCommand(const HelperOptions &o, const QStringList &args, const QByteArray &stdinText, QTextStream &out, QTextStream &err);

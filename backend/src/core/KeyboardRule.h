#pragma once

// The write permission for the keyboard light: a udev rule for the user who asked, and what root runs to put it there or
// take it away. The rule template ships with the app (dist/90-solwind.rules); @UID@ becomes the user who authenticated
// (PKEXEC_UID, set by pkexec itself), so only that user gets write access. The rendered rule is written to a root-owned
// file first and checked line by line (scripts/kbd-rule-check.sh: only the expected chown lines); nothing is changed if
// the check fails. Then the old world-writable permissions (0666, earlier versions) are reset, the rule goes to
// /etc/udev/rules.d and udev applies it right away.

#include <QStringList>

struct Paths;

namespace kbdrule {
// Granting only runs and reads files nobody but root can have changed (false from a source folder)
bool filesSafe(const Paths &paths);
// The pkexec command line that puts the rule there / removes it
QStringList command(const Paths &paths, bool grant);
}

#pragma once

#include <QStringList>

// `solwindd --call <object> <method> [<signature> <argument>...]` and `solwindd --get <object> <property>`: the
// terminal commands' way to a running solwindd (bin/solwind), without a D-Bus tool whose output would need parsing.
// object: daemon | fans | sensors | keyboard. The signature gives each argument's D-Bus type (s i u x d b, one per
// argument; "as": all of them as one list). A string answer is printed as it is, others as text; an error's message goes to stderr.
namespace CallClient {

enum Exit { Ok = 0, Refused = 1, Usage = 2, NotRunning = 4 };

// args: what follows --call / --get. Returns the exit code.
int call(const QStringList &args);
int get(const QStringList &args);
// `solwindd --fan <n|all> auto | fixed <percent> | curve <°C:%>... [--source cpu|gpu|max] | off` (bin/solwind fan):
// one fan's setting (n from 1, as the status shows them) or the one of all of them (ChangeFan, ChangeAllFans: the parts
// not given stay). solwindd checks every value. Exit as call(); 2 wrong usage. Prints one line saying what is set now,
// in the language of SOLWIND_LANG; on stderr when a fan was set while the Global setting ruled it: that is off now.
int fan(const QStringList &args);

} // namespace CallClient

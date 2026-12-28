#pragma once

// `solwindd --watch [daemon|fans|sensors|keyboard|history]...` (bin/solwind watch): solwindd's state for programs that
// don't speak D-Bus, one JSON object a line (docs/WRITING-A-UI.md "solwind watch"):
//  - {"connected": true, "fans": {...}, ...}: the objects asked for (default: all but history), each as a whole, first
//    all of them and then the ones that changed; the names and values are the D-Bus properties' (an unknown number is
//    null). While solwindd doesn't run, "connected" is false and the values are empty; it is followed when it comes back.
//  - a line on standard input calls a method: {"call": "fans.ChangeFan", "args": ["#0", {"mode": 0}], "id": 7}; the
//    answer is a line {"answer": 7, "ok": true, "value": ...} or {"answer": 7, "ok": false, "error": "...", "errorName":
//    "...", "code": "..."} (code: of a solwind.Error.Failed, else ""; "id" is yours: any value, null if none was given).
//    The state that came with the change is written before it.
// It ends when nobody reads its output any more; the end of standard input doesn't end it.
namespace Watch {
int run(int argc, char **argv);            // argv[1] is --watch. The exit code: 0, or 2 wrong usage
}

#pragma once

#include <QString>

class I18n;
class KeyboardController;

// The keyboard light in words, for solwind kbd and the D-Bus texts: only says what the controller knows
namespace kbdtext {
QString kind(const KeyboardController &k, const I18n &i18n);
QString support(const KeyboardController &k, const I18n &i18n);
QString note(const KeyboardController &k, const QString &note, const I18n &i18n);   // one of k.notes()
QString noPermission(const I18n &i18n);
QString zoneList(const KeyboardController &k);                       // the zones in the order their colours are given
QString zoneColors(const KeyboardController &k, const I18n &i18n);   // "Zone colors: left #FF0000 · ..."
QString status(const KeyboardController &k, const I18n &i18n);
// The detection step by step (solwind kbd info), for bug reports
QString info(const KeyboardController &k, const I18n &i18n);
}

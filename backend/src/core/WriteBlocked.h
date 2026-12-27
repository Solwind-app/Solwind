#pragma once

// Why Solwind can't write the fans, or the keyboard light, now, for clients (Fans.WriteBlocked, Keyboard.WriteBlocked,
// docs/DBUS.md): a code a program can act on, the reason in the user's language, the command the user can run to fix it
// and the D-Bus method a client may call itself. The same order as the refusals of SetFan & co.: what this says is what a
// change would get (but for the keyboard's "busy": a change is still taken while the permission is being given).

#include <QString>
#include <QVariantMap>

class FanPlugin;
class FanController;
class I18n;
class KeyboardController;

struct WriteBlock {
    QString code;      // "" = it can write; see docs/DBUS.md for the list
    QString reason;    // in the user's language
    QString command;   // a command for the user ("" = none: wait, or nothing to run)
    QString action;    // a method of the same interface a client can call to fix it ("" = none)
    QVariantMap map() const;
};

// pluginId: "" when no fan plugin works (NoFanPlugin)
WriteBlock writeBlocked(const FanPlugin &plugin, const FanController &control, const I18n &i18n, const QString &pluginId);
WriteBlock writeBlocked(const KeyboardController &keyboard, const I18n &i18n);

// A fan plugin file that throws while making its fan plugin: counted as failed, the next one is asked (tst_daemon)
#include "plugins/SolwindPlugin.h"

#include <stdexcept>

class ThrowFanPlugin : public QObject, public SolwindPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID SolwindPlugin_iid FILE "plugin.json")
    Q_INTERFACES(SolwindPlugin)
public:
    FanPlugin *createFan(const PluginHost &, QObject *) override { throw std::runtime_error("boom"); }
};

#include "Plugin.moc"

// Springer, compiled into Aquanode Modular: the plugin's sources (Aquanode
// Modular's own copy, in Source/Plugins/Springer/Code) inside namespace
// aqp_springer (see PluginPrelude.h), and its GUI module.
#include "PluginSpringerConfig.h"

namespace aqp_springer
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (SpringerGuiModule, "springer", aqp_springer)

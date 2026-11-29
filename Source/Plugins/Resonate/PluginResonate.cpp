// Resonate, compiled into Aquanode Modular: the plugin's sources (Aquanode
// Modular's own copy, in Source/Plugins/Resonate/Code) inside namespace aqp_resonate
// (see PluginPrelude.h), and its GUI module.
#include "PluginResonateConfig.h"

namespace aqp_resonate
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (ResonateGuiModule, "resonate", aqp_resonate)

// Frequency Drawer, compiled into Aquanode Modular: the plugin's sources (Aquanode
// Modular's own copy, in Source/Plugins/FrequencyDrawer/Code) inside namespace
// aqp_frequencydrawer (see PluginPrelude.h), and its GUI module.
#include "PluginFrequencyDrawerConfig.h"

namespace aqp_frequencydrawer
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (FrequencyDrawerGuiModule, "frequencydrawer", aqp_frequencydrawer)

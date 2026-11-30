// PrecisionUtility, compiled into Aquanode Modular: the plugin's sources (Aquanode
// Modular's own copy, in Source/Plugins/PrecisionUtility/Code) inside namespace aqp_precisionutility
// (see PluginPrelude.h), and its GUI module.
#include "PluginPrecisionUtilityConfig.h"

namespace aqp_precisionutility
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (PrecisionUtilityGuiModule, "precisionutility", aqp_precisionutility)

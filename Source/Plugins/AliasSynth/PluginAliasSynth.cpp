// AliasSynth, compiled into Aquanode Modular: the plugin's sources (Aquanode
// Modular's own copy, in Source/Plugins/AliasSynth/Code) inside namespace aqp_aliassynth
// (see PluginPrelude.h), and its GUI module.
#include "PluginAliasSynthConfig.h"

namespace aqp_aliassynth
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (AliasSynthGuiModule, "aliassynth", aqp_aliassynth)

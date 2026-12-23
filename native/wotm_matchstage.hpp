// ABOUTME: What an online PC does with a WOTM_MATCH stage its mods/ folder doesn't have: it can never play that fight, so it refuses itself
// ABOUTME: before joining, with a line naming the stage (wotm_overrides.cpp reads the stage field; wotm_sync.inc shows it). Tested in native/tests.
#pragma once

#include <string>

namespace wotm::matchstage
{
// How WOTM_MATCH's stage field was found in mods/: a number or a stage there, nothing there, or a map whose base is not a stage
enum class Lookup
{
    Found,
    NotFound,
    BaseNotStage
};

// The network is on: an address (WOTM_NET) and the fixed step (WOTM_FIXEDSTEP; without it wotm_sync.inc turns the network off)
inline bool networkOn(const char *net, const char *fixedStep) { return net && *net && fixedStep && *fixedStep; }

// The line an online PC (networkOn) shows instead of joining, or "" when it can join. `customStage`: the field was "@<id>" (a custom
// stage) rather than a map id
inline std::string onlineRefusal(bool online, Lookup lookup, const std::string &id, bool customStage)
{
    if (!online || lookup == Lookup::Found)
        return {};
    const std::string what = std::string(customStage ? "the custom stage" : "the map") + " \"" + id + "\"";
    return "This match is on " + what +
           (lookup == Lookup::BaseNotStage ? ", whose base in your mods folder is not a stage" : ", which is not in your mods folder") +
           ": you can't join it";
}
}   // namespace wotm::matchstage

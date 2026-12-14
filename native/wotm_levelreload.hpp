// ABOUTME: Offline level reload helpers (MODS.md, "Level patches"): parses WOTM_SPAWN and WOTM_LEVELRELOAD trigger files and
// ABOUTME: enforces the offline-only gate (disabled in online, thin, headless, or WOTM_MAPEDIT sessions).
#pragma once
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>

namespace wotm::levelreload
{
struct Spawn
{
    bool on = false;
    float x = 0.f, y = 0.f, z = 0.f, heading = 0.f, ring = 0.f;
};

// Reload is strictly offline only: never active during online netplay, thin spectator/player, headless server copy, or map editor.
inline bool reloadAllowed(bool netActive, bool thin, bool headless, bool mapEditEnabled = false)
{
    return !netActive && !thin && !headless && !mapEditEnabled;
}

// F10 reload also requires an active level patch or WOTM_LEVELRELOAD set so a stray F10 never restarts a stock offline fight.
inline bool f10Allowed(bool netActive, bool thin, bool headless, bool mapEditEnabled, bool hasPatch, bool hasWatchFile)
{
    return reloadAllowed(netActive, thin, headless, mapEditEnabled) && (hasPatch || hasWatchFile);
}

// Parses WOTM_SPAWN="x,y,z,heading[,ring]". Returns false when missing or malformed.
inline bool parseSpawnEnv(const char *s, Spawn &out)
{
    out = Spawn{};
    if (!s || !*s)
        return false;
    std::istringstream is(s);
    std::string tok;
    float v[5] = {0.f, 0.f, 0.f, 0.f, 0.f};
    int n = 0;
    while (std::getline(is, tok, ','))
    {
        if (n >= 5 || tok.empty())
            return false;
        char *end = nullptr;
        const float f = std::strtof(tok.c_str(), &end);
        if (!end || end == tok.c_str() || *end != '\0' || !std::isfinite(f))
            return false;
        v[n++] = f;
    }
    if (n != 4 && n != 5)
        return false;
    out = Spawn{true, v[0], v[1], v[2], v[3], v[4] > 0.f ? v[4] : 0.f};
    return true;
}

// Parses WOTM_LEVELRELOAD file contents: "<STAGE> <counter> [x y z heading [ring]]". Returns false when no stage token is present.
inline bool parseReloadFile(const std::string &text, std::string &stage, Spawn &out)
{
    stage.clear();
    out = Spawn{};
    for (char c : text)
    {
        if (std::isspace(static_cast<unsigned char>(c)))
        {
            if (!stage.empty())
                break;
            continue;
        }
        stage += char(std::toupper(static_cast<unsigned char>(c)));
    }
    if (stage.empty())
        return false;
    std::istringstream is(text);
    std::string s0, s1;
    float v[5] = {0.f, 0.f, 0.f, 0.f, 0.f};
    is >> s0 >> s1;
    if (is >> v[0] >> v[1] >> v[2] >> v[3])
    {
        if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) || !std::isfinite(v[3]))
            return true;
        if (is >> v[4])
        {
            if (!std::isfinite(v[4]) || v[4] < 0.f)
                v[4] = 0.f;
        }
        out = Spawn{true, v[0], v[1], v[2], v[3], v[4] > 0.f ? v[4] : 0.f};
    }
    return true;
}
} // namespace wotm::levelreload

// ABOUTME: The global world's stage rotation and vote: the list of city stages, which one follows the current one, and a tally of the members'
// ABOUTME: votes for the next city (most votes; a tie or no votes goes by the rotation's order). Pure data, shared by wotm_server and its tests.
#pragma once

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace wotm::worldstages
{
// the stock city stages (Midtown Park, Gamblers Gulch, Metro City, Baytown, Tsunopolis, Capitol), in rotation order
inline constexpr const char *kDefaultCities = "1,2,4,7,9,11";

// "1,4,9": at least two stock stage numbers, none twice (a saved map's files are not on every PC, so no map ids); false leaves `out` alone
inline bool parseList(const std::string &text, std::vector<std::string> &out)
{
    std::vector<std::string> list;
    size_t at = 0;
    while (at <= text.size())
    {
        size_t end = text.find(',', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string item = text.substr(at, end - at);
        if (item.empty() || item.size() > 2 || !std::all_of(item.begin(), item.end(), [](char c) { return c >= '0' && c <= '9'; }) || item[0] == '0')
            return false;
        if (std::find(list.begin(), list.end(), item) != list.end())
            return false;
        list.push_back(item);
        at = end + 1;
    }
    if (list.size() < 2)
        return false;
    out = std::move(list);
    return true;
}

inline int indexOf(const std::vector<std::string> &list, const std::string &stage)
{
    const auto it = std::find(list.begin(), list.end(), stage);
    return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

// the stage after `current` in the list, wrapping; a stage not on the list: the list's first
inline std::string nextInRotation(const std::vector<std::string> &list, const std::string &current)
{
    const int at = indexOf(list, current);
    return list[static_cast<size_t>(at < 0 ? 0 : (at + 1) % static_cast<int>(list.size()))];
}

// Each member's vote for the next stage (members are identified by any int the caller keeps stable, e.g. a connection index)
class Vote
{
public:
    // false when `stage` is not a choice: not on the list, or the stage already running; a member who votes again moves their vote
    bool cast(const std::vector<std::string> &list, const std::string &current, int member, const std::string &stage)
    {
        if (stage == current || indexOf(list, stage) < 0)
            return false;
        drop(member);
        votes_.emplace_back(member, stage);
        return true;
    }
    void drop(int member)
    {
        votes_.erase(std::remove_if(votes_.begin(), votes_.end(), [member](const auto &v) { return v.first == member; }), votes_.end());
    }
    std::string choiceOf(int member) const
    {
        for (const auto &v : votes_)
            if (v.first == member)
                return v.second;
        return {};
    }
    void clear() { votes_.clear(); }
    // keeps the votes of the members `keep(member)` accepts: a member who left the world takes theirs back
    template <class Keep> void retain(Keep keep)
    {
        votes_.erase(std::remove_if(votes_.begin(), votes_.end(), [&](const auto &v) { return !keep(v.first); }), votes_.end());
    }

    // every stage of the list with its votes, in list order
    std::vector<std::pair<std::string, int>> tally(const std::vector<std::string> &list, const std::string &) const
    {
        std::vector<std::pair<std::string, int>> out;
        for (const std::string &s : list)
            out.emplace_back(s, static_cast<int>(std::count_if(votes_.begin(), votes_.end(), [&](const auto &v) { return v.second == s; })));
        return out;
    }

    // the stage with the most votes; among stages with the same count (none voted: all of them) the first one after `current` in the list's order
    std::string winner(const std::vector<std::string> &list, const std::string &current) const
    {
        const auto counts = tally(list, current);
        int best = 0;
        for (const auto &[s, n] : counts)
            if (s != current)
                best = std::max(best, n);
        const int from = indexOf(list, current);
        const int size = static_cast<int>(list.size());
        for (int step = 1; step <= size; ++step)
        {
            const auto &[s, n] = counts[static_cast<size_t>((from < 0 ? -1 + step : from + step) % size)];
            if (s != current && n == best)
                return s;
        }
        return nextInRotation(list, current);
    }

private:
    std::vector<std::pair<int, std::string>> votes_;
};
}

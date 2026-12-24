// Schedule automatic and on-demand menu bar quote refreshes.
#pragma once

#include <algorithm>
#include <cstdint>

namespace atrium {
// All deadlines are monotonic. The daily polling window follows the local wall clock.
class StockRefresh {
public:
    static constexpr unsigned start = 9 * 60 * 60 * 1000;
    static constexpr unsigned cutoff = (15 * 60 + 40) * 60 * 1000;

    void Request() { manual_ = true; }

    unsigned Delay(unsigned today, uint64_t now) const
    {
        if (manual_)
            return 0;
        if (today < start)
            return start - today;
        if (today >= cutoff)
            return 24 * 60 * 60 * 1000 - today + start;
        return due_ > now ? std::min(unsigned(due_ - now), cutoff - today) : 0;
    }

    void Started(uint64_t now, int seconds)
    {
        manual_ = false;
        due_ = now + seconds * 1000ULL;
    }

private:
    bool manual_{};
    uint64_t due_{};
};
} // namespace atrium

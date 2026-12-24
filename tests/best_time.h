// BestTime for the timing checks of cave_layout_test and cave_levels_test.
#pragma once

#include <algorithm>
#include <chrono>
#include <thread>

// Other programs can slow down a whole series of runs (the tests run at idle priority), they never
// speed one up. So a time over its limit is measured again for up to 2 s, and the best one counts:
// code that is too slow stays over the limit every time. `measure` returns the time.
inline constexpr int kTimingTries = 8;
template <typename Measure>
double BestTime(double limit, Measure measure, std::chrono::milliseconds pause = std::chrono::milliseconds(250))
{
    double best = measure();
    for (int i = 1; i < kTimingTries && best >= limit; ++i)
    {
        std::this_thread::sleep_for(pause);
        best = (std::min)(best, measure());
    }
    return best;
}

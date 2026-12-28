#pragma once
#include <algorithm>
#include <chrono>

// All times are steady-clock instants from capture ingress, not GUI delivery.
// No delayed preview can move the first closing deadline into the future.
struct RingVideoDeadline {
    using Clock=std::chrono::steady_clock;
    using Time=Clock::time_point;
    static constexpr auto grace=std::chrono::seconds(2);
    static constexpr auto idle=std::chrono::seconds(8);
    static constexpr auto limit=std::chrono::minutes(15);
    Time start{},last{},boundary=Time::max();
    Time expires() const {
        auto deadline=std::min(start+limit,last+idle);
        if(boundary!=Time::max()) deadline=std::min(deadline,boundary+grace);
        return deadline;
    }
    Time cutoff(Time now) const { return std::min(std::min(now,expires()),boundary); }
    void close(Time when) { boundary=std::min(boundary,when); }
    bool accept(Time now) {
        if(now>=expires()) return false;
        last=now;
        return true;
    }
};

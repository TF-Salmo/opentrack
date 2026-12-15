#pragma once

#include "compat/timer.hpp"

namespace video {

// Decides when to open a camera again after it stopped sending frames,
// for instance because of a USB dropout.
class reconnect_timer final
{
    Timer t;
    bool lost = false;

public:
    static constexpr double interval = 2; // seconds

    // call after each frame
    void frame_received() { lost = false; }

    // call after each failed attempt to get a frame
    bool should_reconnect()
    {
        if (!lost)
        {
            // it may be a hiccup, don't reopen right away
            lost = true;
            t.start();
            return false;
        }

        if (t.elapsed_seconds() < interval)
            return false;

        t.start();
        return true;
    }
};

} // ns video

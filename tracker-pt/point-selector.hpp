#pragma once

#include "cv/numeric.hpp"
#include "compat/timer.hpp"

#include <array>
#include <vector>

namespace pt_impl {

using namespace numeric_types;

// Keeps following the same three points when others show up, such as
// reflections. Otherwise whichever points are the brightest would be used.
//
// It only steps in after exactly three points were visible for a while, since
// that's when we know which ones are ours. Once in doubt it lets go and the
// brightest points are used again.
class PointSelector final
{
public:
    static constexpr unsigned N = 3;

    // Moves the points to use to the front, without changing the others' order.
    // Must be sorted by decreasing brightness. Needs at least N points.
    void prioritize(std::vector<vec2>& points);

    // same, with the time passed since the last call in seconds
    void prioritize(std::vector<vec2>& points, f dt);

private:
    using triple = std::array<vec2, N>;

    void follow(const std::vector<vec2>& points);

    Timer timer;
    triple last {};
    f trust = 0; // how long we've been sure about `last', in seconds
};

} // ns pt_impl

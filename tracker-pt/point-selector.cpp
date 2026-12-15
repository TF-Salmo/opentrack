#include "point-selector.hpp"

#include <algorithm>
#include <limits>

namespace pt_impl {

// how long exactly three points have to be visible
static constexpr f trust_time = f(.5);
// forget the last points when there weren't enough of them for this long
static constexpr f max_gap = f(.25);
// How far points can move between two frames, as sum of squared distances
// relative to the squared distance between the two points farthest apart.
static constexpr f max_movement = f(.05);
// how much better than the brightest points the followed ones have to match
static constexpr f min_improvement = f(.1);

static f sqdist(const vec2& a, const vec2& b)
{
    const vec2 d = a - b;
    return d.dot(d);
}

void PointSelector::prioritize(std::vector<vec2>& points)
{
    const f dt = (f)timer.elapsed_seconds();
    timer.start();
    prioritize(points, dt);
}

void PointSelector::prioritize(std::vector<vec2>& points, f dt)
{
    if (points.size() < N)
        return;

    if (dt > max_gap)
        trust = 0;

    const f size = std::max({ sqdist(last[0], last[1]), sqdist(last[1], last[2]), sqdist(last[0], last[2]) });

    // the closest match for each of the last points
    std::array<unsigned, N> match {};
    f match_dist = 0;

    for (unsigned i = 0; i < N; i++)
    {
        f best = std::numeric_limits<f>::max();
        for (unsigned k = 0; k < points.size(); k++)
            if (const f dist = sqdist(last[i], points[k]); dist < best)
            {
                best = dist;
                match[i] = k;
            }
        match_dist += best;
    }

    const bool matches = match[0] != match[1] && match[1] != match[2] && match[0] != match[2] &&
                         match_dist < max_movement * size;

    if (points.size() == N)
    {
        // if one of them jumped, it may be a reflection while ours is hidden
        trust = matches ? std::min(trust + dt, trust_time) : f(0);
        follow(points);
        return;
    }

    if (!matches || trust < trust_time)
    {
        trust = 0;
        follow(points);
        return;
    }

    // the brightest points in the order that matches best
    std::array<unsigned, N> order { 0, 1, 2 };
    f brightest_dist = std::numeric_limits<f>::max();

    do
    {
        f dist = 0;
        for (unsigned i = 0; i < N; i++)
            dist += sqdist(last[i], points[order[i]]);
        brightest_dist = std::min(brightest_dist, dist);
    }
    while (std::next_permutation(order.begin(), order.end()));

    if (match_dist < min_improvement * brightest_dist)
    {
        std::sort(match.begin(), match.end());
        // each one moves forward past the points we don't use
        for (unsigned i = 0; i < N; i++)
            std::rotate(points.begin() + i, points.begin() + match[i], points.begin() + match[i] + 1);
    }

    follow(points);
}

void PointSelector::follow(const std::vector<vec2>& points)
{
    std::copy_n(points.begin(), N, last.begin());
}

} // ns pt_impl

#include "platform/pointer_history.hpp"

#include <algorithm>

#include "platform/env.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace lsp {

#if defined(_WIN32)

namespace {

// The most positions the system keeps.
constexpr int kRecordSize = 64;

struct Stamp {
    long x = 0;
    long y = 0;
    unsigned long time = 0;
};

// Where the pointer was, and when, for the message being handled.
Stamp message_stamp() {
    const DWORD position = GetMessagePos();
    return {static_cast<short>(LOWORD(position)), static_cast<short>(HIWORD(position)),
            static_cast<unsigned long>(GetMessageTime())};
}

// Times are milliseconds on a counter that wraps around.
bool later(unsigned long a, unsigned long b) { return static_cast<long>(static_cast<DWORD>(a - b)) > 0; }

// Set LS_NO_POINTER_HISTORY to compare with the toolkit's own moves.
bool disabled() {
    static const bool off = env_value("LS_NO_POINTER_HISTORY").has_value();
    return off;
}

}  // namespace

void PointerHistory::mark() {
    const Stamp now = message_stamp();
    m_x = now.x;
    m_y = now.y;
    m_time = now.time;
    m_known = true;
}

std::vector<Point2f> PointerHistory::recover() {
    const Stamp now = message_stamp();
    const bool known = m_known;
    const unsigned long before = m_time;
    mark();
    if (!known || disabled()) return {};

    MOUSEMOVEPOINT at{};
    at.x = static_cast<int>(now.x & 0xFFFF);
    at.y = static_cast<int>(now.y & 0xFFFF);
    at.time = static_cast<DWORD>(now.time);
    MOUSEMOVEPOINT found[kRecordSize];
    int count = GetMouseMovePointsEx(sizeof(MOUSEMOVEPOINT), &at, found, kRecordSize, GMMP_USE_DISPLAY_POINTS);
    if (count < 0) {
        // Without the time, the position alone picks the latest matching sample.
        at.time = 0;
        count = GetMouseMovePointsEx(sizeof(MOUSEMOVEPOINT), &at, found, kRecordSize, GMMP_USE_DISPLAY_POINTS);
    }
    if (count < 2) return {};
    // The newest sample must be the one this event reports, or the rest cannot
    // be placed relative to it.
    if (static_cast<short>(found[0].x) != now.x || static_cast<short>(found[0].y) != now.y) return {};

    std::vector<Point2f> trail;
    for (int i = 1; i < count; ++i) {
        if (!later(found[i].time, before)) break;
        const float dx = static_cast<float>(static_cast<short>(found[i].x) - now.x);
        const float dy = static_cast<float>(static_cast<short>(found[i].y) - now.y);
        if (dx == 0.0f && dy == 0.0f) continue;
        if (!trail.empty() && trail.back().x == dx && trail.back().y == dy) continue;
        trail.push_back({dx, dy});
    }
    std::reverse(trail.begin(), trail.end());
    return trail;
}

#else

void PointerHistory::mark() {}

std::vector<Point2f> PointerHistory::recover() { return {}; }

#endif

}  // namespace lsp

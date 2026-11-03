#pragma once

#include <vector>

#include "core/types.hpp"

namespace lsp {

// Recovers the pointer positions a busy application never got to see. A
// toolkit may report only the latest of the moves that arrive while it is
// drawing a frame; the system can still know where the pointer went between.
class PointerHistory {
public:
    // Takes the event being handled as the one later events continue from.
    void mark();

    // Where the pointer was between the previous event and this one, as
    // offsets in physical pixels from this one, oldest first. Empty where the
    // system keeps no such record or it cannot be matched to this event.
    [[nodiscard]] std::vector<Point2f> recover();

private:
    [[maybe_unused]] bool m_known = false;
    [[maybe_unused]] long m_x = 0;
    [[maybe_unused]] long m_y = 0;
    [[maybe_unused]] unsigned long m_time = 0;
};

}  // namespace lsp

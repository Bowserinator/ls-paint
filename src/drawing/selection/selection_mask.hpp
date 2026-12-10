#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "core/document/region_mask.hpp"
#include "util/types.hpp"

namespace lsp {

// Cells [x0, x1) of one row.
struct MaskRun {
    int x0 = 0;
    int x1 = 0;

    friend bool operator==(const MaskRun&, const MaskRun&) = default;
};

// The selected cells of one row.
class MaskRow {
public:
    // A row that restricts nothing.
    MaskRow() = default;

    [[nodiscard]] static MaskRow of(std::span<const MaskRun> runs) noexcept {
        MaskRow row;
        row.m_unrestricted = false;
        row.m_data = runs.data();
        row.m_count = runs.size();
        return row;
    }

    [[nodiscard]] static MaskRow single(MaskRun run) noexcept {
        MaskRow row;
        row.m_unrestricted = false;
        row.m_single = run;
        row.m_count = run.x1 > run.x0 ? 1 : 0;
        return row;
    }

    // Whether every cell may be written to, because no selection covers this row.
    [[nodiscard]] bool unrestricted() const noexcept { return m_unrestricted; }

    [[nodiscard]] std::span<const MaskRun> runs() const noexcept {
        return m_data ? std::span<const MaskRun>{m_data, m_count} : std::span<const MaskRun>{&m_single, m_count};
    }

    [[nodiscard]] bool contains(int x) const noexcept {
        if (m_unrestricted) return true;
        const std::span<const MaskRun> all = runs();
        const auto it = std::partition_point(all.begin(), all.end(), [x](const MaskRun& run) { return run.x1 <= x; });
        return it != all.end() && it->x0 <= x;
    }

    // Calls `visit(begin, end)` for each selected stretch inside [from, to).
    template <typename Visit>
    void for_each_run(int from, int to, Visit&& visit) const {
        if (m_unrestricted) {
            if (from < to) visit(from, to);
            return;
        }
        for (const MaskRun& run : runs()) {
            const int begin = std::max(run.x0, from);
            const int end = std::min(run.x1, to);
            if (begin < end) visit(begin, end);
        }
    }

private:
    bool m_unrestricted = true;
    const MaskRun* m_data = nullptr;
    std::size_t m_count = 0;
    MaskRun m_single;
};

// A 1/0 coverage mask over the canvas.
//
// A mask with empty bounds means "no selection", and a canvas with no
// selection is writable everywhere.
class SelectionMask {
public:
    SelectionMask() = default;
    SelectionMask(int width, int height) : m_width(width), m_height(height) {}

    [[nodiscard]] bool active() const noexcept { return m_kind != Kind::None; }
    [[nodiscard]] bool empty() const noexcept { return m_bounds.empty(); }
    [[nodiscard]] RectI bounds() const noexcept { return m_bounds; }

    friend bool operator==(const SelectionMask& a, const SelectionMask& b);

    [[nodiscard]] bool contains(int x, int y) const noexcept {
        if (m_kind == Kind::None || m_bounds.empty()) return true;
        if (x < 0 || y < 0 || x >= m_width || y >= m_height) return false;
        if (m_kind == Kind::Rect) return m_bounds.contains(x, y);
        return stored_row(y).contains(x);
    }

    void clear();

    // Names the cells the mask holds: two masks with the same revision hold the
    // same cells, and any change gives the mask a revision it has not had.
    [[nodiscard]] std::uint64_t revision() const noexcept { return m_revision; }

    // Bytes the mask holds.
    [[nodiscard]] std::size_t memory_bytes() const noexcept;

    // Keeps only the cells that `other` also selects. A mask with no
    // selection leaves everything as it is.
    void intersect(const SelectionMask& other);

    void fill_rect(RectI rect);
    void fill_polygon(std::span<const Point2f> points);
    void invert();

    // Overwrites the mask inside `region` with `cells` (laid out for the
    // unclipped region, row-major).
    void replace_region(RectI region, const RegionMask& cells);
    void replace_region(RectI region, const std::vector<std::uint8_t>& bytes);

    // Makes the mask hold the cells `cells` give inside `region` (laid out for
    // the unclipped region, row-major) and nothing outside it.
    void assign_region(RectI region, const RegionMask& cells);
    void assign_region(RectI region, const std::vector<std::uint8_t>& bytes);

    // Reads the mask inside `region` as 0/1 bytes laid out for the unclipped
    // region; positions outside the canvas read as 0.
    [[nodiscard]] std::vector<std::uint8_t> extract_region(RectI region) const;

    // The cells inside `region`, cheap to take when they are all selected.
    [[nodiscard]] RegionMask region_mask(RectI region) const;

    // The selected cells of row `y`. Unrestricted when the mask holds no cells
    // or the row is off the canvas.
    [[nodiscard]] MaskRow row(int y) const noexcept;

private:
    enum class Kind : std::uint8_t { None, Rect, Runs };

    struct Rows {
        std::vector<std::uint32_t> starts;  // height + 1 offsets into runs
        std::vector<MaskRun> runs;

        friend bool operator==(const Rows&, const Rows&) = default;
    };
    class RowsBuilder;

    [[nodiscard]] static std::uint64_t next_revision() noexcept;

    // The selected cells of row `y`, which are none for a mask with no cells.
    [[nodiscard]] MaskRow stored_row(int y) const noexcept;
    void adopt(Rows rows);
    template <typename CellAt>
    void write_region(RectI region, const CellAt& cell_at, bool full, bool keep_outside);

    int m_width = 0;
    int m_height = 0;
    Kind m_kind = Kind::None;
    std::shared_ptr<const Rows> m_rows;
    RectI m_bounds;
    std::uint64_t m_revision = 0;
};

}  // namespace lsp

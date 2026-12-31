// ANTS-7893 — bottom-anchored terminal rows.
#pragma once

#include <optional>
#include <utility>
#include <vector>

class FoldedView {
public:
    // Hidden ranges are sorted, disjoint and half-open.
    FoldedView(const std::vector<std::pair<int, int>> &hidden, int total, int rows, int bottom);

    // -1 for a spare row or a line outside the view.
    int lineAt(int row) const {
        if (row < 0 || row >= m_count) return -1;
        return m_gaps.empty() ? m_position + row : globalLine(m_position + row);
    }
    int rowOf(int line) const {
        const int row = m_gaps.empty() ? line - m_position : relativeRow(line).value_or(-1);
        return row >= 0 && row < m_count ? row : -1;
    }
    int count() const { return m_count; }
    // Images can start above the view, but never on a hidden line.
    std::optional<int> relativeRow(int line) const;

    // Scroll bar positions count visible lines from the top. Offsets count
    // all lines from the live bottom, including folded output.
    int position() const { return m_position; }
    int maximum() const { return m_maximum; }
    bool hiddenFrom(int line) const { return !m_gaps.empty() && m_gaps.back().end > line; }
    int offsetAt(int position) const;
    int positionOf(int line) const;
    int globalLine(int position) const;

private:
    struct Gap {
        int first;
        int end;
        int position;  // visible lines preceding this gap
    };
    std::vector<Gap> m_gaps;
    int m_total;
    int m_count;
    int m_maximum;
    int m_position;
};

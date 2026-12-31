// ANTS-7893
#include "foldedview.h"

#include <algorithm>
#include <iterator>

FoldedView::FoldedView(const std::vector<std::pair<int, int>> &hidden,
                       int total, int rows, int bottom) : m_total(total) {
    int skipped = 0;
    m_gaps.reserve(hidden.size());
    for (const auto &[first, end] : hidden) {
        m_gaps.push_back({first, end, first - skipped});
        skipped += end - first;
    }
    const int visible = total - skipped;
    m_count = std::min(rows, visible);
    m_maximum = visible - m_count;
    m_position = std::clamp(positionOf(bottom + 1) - m_count, 0, m_maximum);
}

// Count visible lines before a global line, even inside a gap.
int FoldedView::positionOf(int line) const {
    const auto next = std::lower_bound(m_gaps.begin(), m_gaps.end(), line,
        [](const Gap &g, int l) { return g.first < l; });
    if (next == m_gaps.begin()) return line;
    const auto &gap = *std::prev(next);
    return gap.position + std::max(0, line - gap.end);
}

int FoldedView::globalLine(int position) const {
    const auto next = std::upper_bound(m_gaps.begin(), m_gaps.end(), position,
        [](int p, const Gap &g) { return p < g.position; });
    if (next == m_gaps.begin()) return position;
    const auto &gap = *std::prev(next);
    return gap.end + (position - gap.position);
}

std::optional<int> FoldedView::relativeRow(int line) const {
    const int pos = positionOf(line);
    if (globalLine(pos) != line) return std::nullopt;
    return pos - m_position;
}

int FoldedView::offsetAt(int position) const {
    if (position >= m_maximum || !m_count) return 0;
    return m_total - 1 - globalLine(std::max(0, position) + m_count - 1);
}

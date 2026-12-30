// How much of the user's Claude plan is used (ANTS-5182). Ants's add-on for
// Claude Code writes the figures (packaging/claude-mod/hooks/limits.js); the
// status bar shows them.
// Contract: tests/features/plan_usage/spec.md.

#pragma once

#include <QList>
#include <QString>

#include <optional>

struct PlanUsage {
    enum class Limit { FiveHours, Week, Spend };
    struct Window {
        Limit  limit = Limit::FiveHours;
        double percentUsed = 0;
        qint64 resetsMs = 0;   // 0 when Claude Code did not say
    };

    QList<Window> windows;   // in the order shown
    qint64 readMs = 0;       // when a figure last moved, by the file's date

    static QString path();
    // No value where the file is not JSON, as when it is part-written.
    static std::optional<PlanUsage> read(const QString &file);

    // The pill's text and hover text. A window that has reset since the reading
    // is left out, and so is every one of a reading more than a day old; both
    // are empty when none is left.
    QString face(qint64 nowMs) const;
    QString tooltip(qint64 nowMs) const;

private:
    QList<Window> current(qint64 nowMs) const;
};

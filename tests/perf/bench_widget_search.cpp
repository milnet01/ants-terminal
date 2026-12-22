// bench_widget_search — wall time of the REAL TerminalWidget::performSearch
// over a full scrollback (ANTS-2000).
//
// bench_search_throughput reproduces the scan loop over a pre-built vector of
// QStrings, so it never pays for building each line's text from the grid's
// cells — which is the part the real search does per line, per query. It
// also cannot catch a regression in the widget. This drives the widget.
//
// performSearch() is private. It is reached the way a user reaches it: text in
// the search bar's line edit, then the regex toggle, whose handler cancels the
// keystroke debounce and starts a scan. Each toggle is one full scan, timed
// until its last slice.
//
// Cases vary what plausibly costs, so a regression says WHERE:
//
//   literal_term   a needle on 1 line in 8
//   regex_term     a character-class regex on the same lines
//   single_space   one space — more matches than the search keeps, so the
//                  scan stops at its cap (ANTS-6494) and its rate is the
//                  capped scan's, over fewer lines than `lines` says
//
// Output is one CSV line per case:
//
//   case,lines,cols,matches,scans,ms_per_scan,scan_lines_per_sec,paint_ms
//
// Scrollback depth: ANTS_PERF_LINES (default 50000, the scrollback default;
// the grid clamps to [1000, 1000000]). Scans per case: ANTS_PERF_SCANS
// (default 5). One case only: ANTS_PERF_CASE=<name>. Exits 2 if a case finds no matches — a search that matched
// nothing measured nothing.

#include "terminalwidget.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QString>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "perf_env.h"
#include "perf_metric.h"

namespace {

// Log-shaped lines, 1 in 8 carrying the needle — the same mix
// bench_search_throughput uses, so the two are comparable.
std::string buildCorpus(int lines) {
    static const char *kPlain[] = {
        "[2026-07-09 10:15:03] worker idle, waiting for tasks",
        "  at std::__invoke (functional:61) frame 0x7ffe12ab",
        "the quick brown fox jumps over the lazy dog again",
        "resolved 4096 entries in 12ms, cache hit rate 0.94",
    };
    static const char *kNeedle =
        "[2026-07-09 10:15:04] ERROR connection reset by peer (host.example.com)";
    std::string buf;
    buf.reserve(static_cast<size_t>(lines) * 64);
    for (int i = 0; i < lines; ++i) {
        buf += (i % 8 == 0) ? kNeedle : kPlain[i % 4];
        buf += "\r\n";
    }
    return buf;
}

// The label reads "current/total"; total is the match count, with a trailing
// "+" when the search stopped at its cap (ANTS-6494).
long matchCount(const QLabel *label) {
    QString t = label->text();
    const int slash = t.indexOf(QLatin1Char('/'));
    if (slash < 0) return -1;
    if (t.endsWith(QLatin1Char('+'))) t.chop(1);
    return t.mid(slash + 1).toLong();
}

// ANTS-5418 — a long search runs in slices between event-loop turns, and
// the label's total ends in "…" until the last one. Time the whole scan. A
// scan that never finishes fails the run instead of hanging it.
void drainScan(const QLabel *label) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (label->text().endsWith(QChar(0x2026))) {
        if (std::chrono::steady_clock::now() > deadline) {
            std::fprintf(stderr, "STUCK: a search did not finish in 60 s (label '%s')\n",
                         qPrintable(label->text()));
            std::exit(2);
        }
        QCoreApplication::processEvents();
    }
}

}  // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    const int lines = AntsPerf::envPositiveInt("ANTS_PERF_LINES", 50000);
    const int scans = AntsPerf::envPositiveInt("ANTS_PERF_SCANS", 5);

    // Grid width matters: the scan builds every line's text cell by cell, so
    // cost scales with columns. Default 50x200, matching bench_full_paint.
    const int rows = AntsPerf::envPositiveInt("ANTS_PERF_ROWS", 50);
    const int cols = AntsPerf::envPositiveInt("ANTS_PERF_COLS", 200);

    TerminalWidget w;
    w.resize(cols * 10, rows * 20);
    w.grid()->resize(rows, cols);
    w.setMaxScrollback(lines);

    const std::string corpus = buildCorpus(lines + w.grid()->rows());
    VtParser parser([&w](const VtAction &action) { w.grid()->processAction(action); });
    parser.feed(corpus.data(), static_cast<int>(corpus.size()));

    QWidget *bar = w.findChild<QWidget *>(QStringLiteral("searchBar"));
    QLineEdit *input = bar ? bar->findChild<QLineEdit *>() : nullptr;
    QLabel *label = nullptr;
    QPushButton *regexBtn = nullptr;
    if (bar) {
        for (QLabel *l : bar->findChildren<QLabel *>())
            if (l->text().contains(QLatin1Char('/'))) label = l;
        for (QPushButton *b : bar->findChildren<QPushButton *>())
            if (b->text() == QStringLiteral(".*")) regexBtn = b;
    }
    if (!input || !label || !regexBtn) {
        std::fprintf(stderr, "SETUP: search bar widgets not found (input=%p label=%p regex=%p)\n",
                     static_cast<void *>(input), static_cast<void *>(label),
                     static_cast<void *>(regexBtn));
        return 2;
    }

    // literalMatches: whether the same text, read as a plain string with regex
    // mode off, finds anything. Where it does not, that half is not timed.
    struct Case { const char *name; const char *text; bool literalMatches; };
    const Case cases[] = {
        {"literal_term", "ERROR", true},
        {"regex_term",   "host\\.[a-z]+\\.com", false},
        {"single_space", " ", true},
    };

    std::printf("case,lines,cols,matches,scans,ms_per_scan,scan_lines_per_sec,paint_ms\n");
    int vacuous = 0;
    const int scrollback = w.grid()->scrollbackSize();
    const int totalLines = scrollback + w.grid()->rows();

    // ANTS_PERF_CASE=<name> runs one case — a profile of all three is
    // dominated by single_space's match-list allocations.
    const char *only = std::getenv("ANTS_PERF_CASE");

    for (const Case &c : cases) {
        if (only && *only && std::string(only) != c.name) continue;
        // Regex mode on for every case: a literal needle is also a valid
        // pattern, and the toggle is the one path that scans synchronously.
        if (!regexBtn->isChecked()) regexBtn->toggle();
        input->setText(QString::fromUtf8(c.text));

        double totalMs = 0.0;
        int scanCount = 0;
        bool emptyScan = false;
        const auto timedToggle = [&](bool timed) {
            const auto t0 = std::chrono::steady_clock::now();
            regexBtn->toggle();
            drainScan(label);
            const auto t1 = std::chrono::steady_clock::now();
            if (!timed) return;
            totalMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
            ++scanCount;
            if (matchCount(label) <= 0) emptyScan = true;
        };
        for (int i = 0; i < scans; ++i) {
            timedToggle(c.literalMatches);   // off: scans the escaped literal
            timedToggle(true);               // on:  scans the pattern
        }

        const long matches = matchCount(label);
        const double msPerScan = totalMs / scanCount;
        const double lps = msPerScan > 0.0 ? totalLines / (msPerScan / 1000.0) : 0.0;

        // One frame with the matches highlighted: the per-row span lookup is
        // part of every paint while a search is open.
        QPixmap frame(w.size());
        w.render(&frame);   // warm the shaped-run cache
        const auto p0 = std::chrono::steady_clock::now();
        for (int i = 0; i < scans; ++i) w.render(&frame);
        const double paintMs = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - p0).count() / scans;

        std::printf("%s,%d,%d,%ld,%d,%.2f,%.0f,%.2f\n", c.name, totalLines,
                    w.grid()->cols(), matches, scanCount, msPerScan, lps, paintMs);
        AntsPerf::reportLowerBetter(
            (std::string("search.widget.") + c.name + ".paint_ms").c_str(),
            paintMs, "ms");

        if (emptyScan) {
            std::fprintf(stderr, "VACUOUS: case '%s' timed a scan that matched nothing (label '%s') — "
                                 "the scan measured nothing.\n",
                         c.name, qPrintable(label->text()));
            ++vacuous;
        }
        AntsPerf::reportHigherBetter(
            (std::string("search.widget.") + c.name + ".scan_lines_per_sec").c_str(),
            lps, "lines/s");
    }
    return vacuous > 0 ? 2 : 0;
}

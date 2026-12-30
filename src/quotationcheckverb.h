#pragma once

// quotation_check (ANTS-5502) — the seam below the resolved project root.
// Contract: docs/specs/ANTS-5502-quotation-check.md. Its own translation unit
// so a test links it without RemoteControl (docs/standards/mcp-tools.md
// § Tests).

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <vector>

namespace QuotationCheck {

// quotation-check.sh at ~/.claude 2b5d1e4, echoed in the envelope.
inline constexpr const char *kNormaliser = "quotation-check.sh 2b5d1e4";

inline constexpr int kMaxItems = 500;
inline constexpr qsizetype kMaxTextBytes = 8 * 1024;
inline constexpr qsizetype kMaxSubjectBytes = 16 * 1024 * 1024;
// ANTS-6500 — the most subject bytes one call holds at once. A subject costs
// about ten times its size once normalised, twice that where a miss made it
// normalise again (CommentMarks); past this the least recently
// used is dropped, and read again if a later item names it.
inline constexpr qsizetype kMaxHeldSubjectBytes = kMaxSubjectBytes;
inline constexpr int kNearestBytes = 200;

// A normalised text, with the offset in the original bytes each output
// byte came from, so a miss can name the line its nearest text is on.
struct Normalised {
    QByteArray text;
    std::vector<qsizetype> source;
};

// The `#` or `//` that starts a comment line, and with it each line of a wrapped
// one (§ 2.2, the retry). DropRepeated keeps the first of a run, so a heading
// under a paragraph is not joined to it.
enum class CommentMarks { Keep, DropAll, DropRepeated };

// § 2.2 steps 1-5, in the script's order.
Normalised normalise(const QByteArray &raw, CommentMarks marks = CommentMarks::Keep);

// The quotation side: normalise, then trim leading and trailing spaces.
QByteArray normaliseQuotation(const QByteArray &raw, CommentMarks marks = CommentMarks::Keep);

// The `allowed` glob grammar of § 2.3: `**`, `*`, `?`, all else literal.
bool globMatch(const QString &glob, const QString &path);

// Runs the whole call below the root. Returns either the § 2.4 envelope,
// with `results` trimmed to max_bytes, or a refusal
// {ok:false, code:"bad_args", error}. A test lowers heldBudget so that small
// subjects exercise the cache's limit.
QJsonObject run(const QString &root, const QJsonObject &args,
                qsizetype heldBudget = kMaxHeldSubjectBytes);

} // namespace QuotationCheck

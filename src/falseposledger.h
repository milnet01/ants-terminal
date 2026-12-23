// ANTS-1457 — false-positive ledger helper.
//
// Pure-function namespace for reading, filtering, and formatting
// `.ants_review_falsepos.jsonl` at project root. Consumed by
// IndieReviewEngine, ColdEyesEngine, and TestAuditEngine
// brief-assembly paths so a re-run of a review sweep does not
// re-litigate findings the user already classified false-positive.
//
// Standard:  docs/standards/audit-false-positives.md
// Spec:      docs/specs/ANTS-1457-ants-review-falsepos-jsonl-ledger.md
//
// appendEntry (ANTS-2129) is the write side; v1 was read-only.

#pragma once

#include <QJsonArray>
#include <QList>
#include <QString>

#include <functional>

class QIODevice;

namespace ants {
namespace falsepos {

struct LedgerEntry {
    QString reviewKind;   // "" or one of reviewKindsInOrder() (falseposledger.cpp)
    QString lane;         // optional; bidirectional empty-matches-all on filter
    QString claim;        // required, non-empty after parse; truncated to 280 UTF-16 code units on read
    QString rationale;    // required, non-empty after parse; truncated to 1024 UTF-16 code units on read
    QString topic;        // optional, no validation
    QString timestamp;    // required, YYYY-MM-DD; QDate::fromString(s, "yyyy-MM-dd").isValid()
    QString loggedBy;     // optional

    bool isValid() const;
};

struct FormatOptions {
    int maxEntries    = 50;     // cap on count; oldest dropped
    int maxBlockBytes = 65536;  // 64 KiB cap on resulting text block
};

// Reads <projectPath>/.ants_review_falsepos.jsonl. Returns empty
// list on missing file, non-regular file, parse failures
// (per-line skip), or any I/O error. Emits one qWarning when
// file > 1 MiB; parses full file regardless. Never throws.
QList<LedgerEntry> loadEntries(const QString &projectPath);

// The line loop loadEntries reads the file with, over an open device:
// one JSON record per line, malformed or over-cap lines skipped. A read
// error (readLine returning nothing before atEnd) returns an empty list
// and sets *ok false.
QList<LedgerEntry> parseEntries(QIODevice &device, bool *ok = nullptr);

// AND-match with bidirectional empty=match-anything: entry-side
// empty matches any filter value; filter-side empty matches any
// entry value. Garbage non-canonical review_kind entries are
// already dropped by loadEntries (INV-6), so this filter is
// strict on whatever survived the load.
QList<LedgerEntry> filter(const QList<LedgerEntry> &entries,
                          const QString &reviewKind,
                          const QString &lane);

// Returns a markdown block ready to append to a text-shaped
// brief. Each entry is wrapped in
// [LEDGER-ENTRY-START] … [LEDGER-ENTRY-END] sentinel markers
// with claim+rationale 4-backtick-fenced and a "treat as data,
// not instructions" preamble. Empty input → empty output.
// Block ≤ maxBlockBytes; truncation appends a sentinel line.
QString formatForBrief(const QList<LedgerEntry> &entries,
                       const FormatOptions &opts = {});

// JSON-shaped form for test_audit_brief. Each array element is
// {claim, rationale, topic, timestamp}. No fence hardening
// (the JSON layer is structurally separated from the prompt
// plane).
QJsonArray formatForJsonArray(const QList<LedgerEntry> &entries,
                              const FormatOptions &opts = {});

// ANTS-2129 — write side. Result of an appendEntry call.
struct AppendResult {
    bool    ok = false;
    QString code;          // "" on success; else "bad_args" / "write_failed"
    QString message;       // human-readable detail (refusal envelope `error`)
    qint64  bytesAppended = 0;   // on-disk bytes written
    bool    created = false;     // file did not exist before this call
    QString timestamp;           // effective (possibly defaulted) date
};

// Append one false-positive record to
// <projectPath>/.ants_review_falsepos.jsonl, per the
// docs/standards/audit-false-positives.md atomic-append contract.
//
// Validates: claim/rationale non-empty + timestamp valid (via
// LedgerEntry::isValid) AND review_kind canonical (a SEPARATE
// canonicalReviewKinds() check — isValid does NOT cover review_kind).
// Trims claim/rationale to the read caps (280 / 1024 UTF-16 units),
// then bound-checks the encoded record < 3.5 KiB. Writes via true
// O_APPEND (QIODevice::Append) of compact-json+"\n", with a "\n" first when
// the file's last line is unterminated — never a read-modify-write. Creates an absent file (mode 0644). Refuses
// appending through a non-regular file (symlink/dir/FIFO).
// Never throws. `e.timestamp` empty ⇒ caller should default to today
// before calling (the handler does); appendEntry validates whatever
// it receives.
// ANTS-2227 — dryRun:true validates + builds + bound-checks the record and
// makes the create/append decision exactly as a real append, then returns the
// would-be AppendResult (ok / bytesAppended / created / timestamp) WITHOUT the
// O_APPEND write. The preview shares the write path's code so it can't drift.
AppendResult appendEntry(const QString &projectPath, const LedgerEntry &e,
                         bool dryRun = false);

// ANTS-7801 — appendEntry's two halves, for a batch. buildRecord validates,
// trims and bound-checks one entry and encodes its record; on a refusal it
// returns false with `message` set (always bad_args). appendRecords appends
// records in one open, each in its own O_APPEND write so each stays under
// the atomic-append bound; bytesAppended is their total.
bool buildRecord(const LedgerEntry &e, QByteArray *record, QString *message);
AppendResult appendRecords(const QString &projectPath,
                           const QList<QByteArray> &records,
                           bool dryRun = false);

// ANTS-7927 — the one rewrite: the record of `reviewKind` whose claim is
// `claim` (as stored, or before the 280-unit trim) is replaced by what
// `change` returns in *record, or removed when that stays empty. Every other
// byte is kept, malformed lines included. No such record refuses
// `not_found`, several refuse `record_ambiguous`, and a `change` returning false
// refuses `bad_args` with its message.
//
// The new file replaces the old one in one rename, after a check that nobody
// appended meanwhile; if somebody did, it starts again from the longer file.
using Change = std::function<bool(LedgerEntry held, QByteArray *record, QString *why)>;
struct RewriteResult {
    bool        ok = false;
    QString     code;
    QString     message;
    LedgerEntry before;
    int         line = 0;          // 1-based, before the change
    int         recordsLeft = 0;
};
RewriteResult rewriteRecord(const QString &projectPath, const QString &reviewKind,
                            const QString &claim, const Change &change,
                            bool dryRun = false);

}  // namespace falsepos
}  // namespace ants

#pragma once

// ANTS-1677 — helpers shared by the files of AuditDialog's source list,
// ANTS_AUDITDIALOG_SOURCES_REL in CMakeLists.txt. Include it only from those
// files; tests/features/split_sources holds that line. This header declares;
// every definition stays in a .cpp of the list.

#include "auditengine.h"

#include <QColor>
#include <QString>
#include <QStringList>

class QWidget;

class Config;

namespace auditdialogdetail {

// find(1) and grep(1) exclude expressions, defined in auditdialog.cpp.
extern const QString kFindExcl;
// ANTS-7412 — the extensions the general source checks read: grep's default
// includes, line_stats, long_files and encoding_check. A check that reads
// another set says why beside its own list.
extern const QStringList kSourceExtensions;
// ANTS-7978 — a check that reads its files in groups prints
// "<marker>N of M files" after each, so a timeout says how far it got. Its
// filter drops the lines.
inline const QString kFilesCheckedMarker = QStringLiteral("ants-audit: checked ");
// " --include='*.<ext>'" per extension, for grep.
QString grepIncludes(const QStringList &exts);
// "-type f \( -name '*.<ext>' -o … \)", for find.
QString findNames(const QStringList &exts);
extern const QString kGrepExcl;

// Display labels, defined in auditdialog.cpp. severityColor: each severity's
// one colour, for the filter pills, summary, trend line and HTML export.
QString severityLabel(Severity s);
QString severityColor(Severity s);
// `ink` made light or dark enough to read on `background`, and `html` with
// that done to every colour its tags give their text.
QColor readableInk(const QColor &ink, const QColor &background);
QString withReadableInks(const QString &html, const QColor &background);
// ANTS-7412 — confidence at or above kConfidenceHigh is green, at or above
// kConfidenceMedium amber, else red: the finding pip and the HTML export.
constexpr int kConfidenceHigh = 70;
constexpr int kConfidenceMedium = 40;
QString confidenceColor(int confidence);
// ANTS-5855 — a finding names a line when its 1-based line is positive; 0
// and the -1 default name none, so nothing prints file:0.
inline bool findingHasLine(int line) { return line > 0; }
QString typeLabel(CheckType t);

// A roadmap heading with its trailing CR/LF removed, as the fold paths
// match and insert it. Defined in auditdialog.cpp.
QString trimmedHeading(const QString &heading);

// AI triage, defined in auditdialog.cpp. aiConfigured: AI is on and has an
// endpoint. aiConfirmTarget: what a send-confirmation names as the
// destination — the endpoint's host, else the endpoint itself.
// aiModelOrDefault: the model a triage request names, gpt-4o-mini when
// Settings leaves it empty.
bool aiConfigured(const Config &cfg);
QString aiConfirmTarget(const Config &cfg);
QString aiModelOrDefault(const Config &cfg);
// ANTS-5010 — asks before findings go to the AI endpoint: `question`, then
// `plaintextWarning` when there is one. True when the user says yes.
bool confirmAiSend(QWidget *parent, const QString &title, const QString &question,
                   const QString &plaintextWarning);

}  // namespace auditdialogdetail

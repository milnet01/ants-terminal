// ANTS-5734 ship 2 (§ 2.9) — the depth walk: callers of the callers, and what a
// definition calls with where each called name is defined. Name matching is
// syntactic, as depth 1's is.

#pragma once

#include "trace/extract.h"

#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

namespace trace {

// A level is walked only while fewer rows than this were found before it.
constexpr int kDepthRows = 200;
// The most definitions a callee row lists.
constexpr int kMaxCalleeDefinitions = 5;

// Where one definition is.
struct DefSite {
    QString name;
    QString kind;
    QString file;
    QString lang;
    int line = 0;
    uint32_t start = 0;   // its first byte, which tells two on one line apart
    bool isDeclaration = false;
};

// One call site of a caller, found at depth 2 or more.
struct CallerHit {
    std::optional<DefSite> caller;   // nullopt at file scope
    QString calls;                   // the shallower caller it calls
    QString file;
    QString lang;
    QString text;
    int line = 0;
    int column = 0;
    int depth = 0;
};

// One name a definition calls, however often it does.
struct CalleeHit {
    DefSite caller;
    QString name;
    int line = 0;     // of the first call
    int column = 0;
    int calls = 0;
    int depth = 0;
    QVector<DefSite> definitions;   // where the name is defined, the first kMaxCalleeDefinitions
    qsizetype definitionsTotal = 0;
};

// One parsed code file the walk visits.
struct WalkedFile {
    QString rel;
    QString lang;
    const FileRows &rows;
    std::function<QString(int line)> lineText;
};

// Calls its second argument for each code file whose text holds one of the
// names as a whole word, in the walk's order.
using FilePass = std::function<void(const QSet<QByteArray> &names,
                                    const std::function<void(const WalkedFile &)> &visit)>;

// Names by the language family (langFamily) of the code they are in.
using NamesByFamily = QMap<QString, QSet<QString>>;

struct DepthStart {
    QString symbol;               // the traced name
    int depth = 1;
    NamesByFamily callerNames;    // the depth-1 callers' names; empty when callers are not wanted
    qint64 callerRows = 0;        // rows depth 1 found
    QVector<CalleeHit> callees;   // depth 1's, with no definitions yet
    // Rows go out as they are found, so the walk holds one level of callees and
    // no caller.
    std::function<void(const CallerHit &)> onCaller;   // depth 2 and deeper
    std::function<void(const CalleeHit &)> onCallee;   // every depth
};

// The last depth walked where kDepthRows kept the walk from a deeper one, else 0.
struct DepthStops {
    int callers = 0;
    int callees = 0;
};

// The names `def` calls inside its own range, one hit each, in source order.
QVector<CalleeHit> calleesOf(const DefRow &def, const FileRows &rows, const QString &rel,
                             const QString &lang);

// `text` holds one of `names` as a whole word. A name with a byte no word has
// (Ruby's `valid?`) matches anywhere.
bool holdsAnyWord(const QByteArray &text, const QSet<QByteArray> &names);

DepthStops walkDepth(DepthStart start, const FilePass &pass);

}  // namespace trace

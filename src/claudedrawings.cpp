#include "claudedrawings.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <utility>

#include "claudetranscriptwalker.h"
#include "futurecallback.h"

namespace {

// Measured over 324 replies: 97% of pictures came within 3.3 s of their text,
// the slowest that was no redraw 23 s.
constexpr qint64 kLatestMs = 30'000;
// A reply drawn as several pictures sends them together. One that comes later
// is a redraw, for a new window size or theme, or with a selection on it.
constexpr qint64 kTogetherMs = 2'000;
// Decoded pictures waiting to be judged, for each terminal. A program that
// plays video as pictures would fill the memory.
constexpr qsizetype kMostWaitingBytes = 128 * 1024 * 1024;

bool holdsDrawing(const QString &text) {
    static const QRegularExpression fence(
        QStringLiteral("^\\s*(?:```|~~~)\\s*(?:typst|mermaid)\\b"),
        QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    return fence.match(text).hasMatch();
}

QByteArray pngOf(const QImage &picture) {
    QByteArray png;
    QBuffer buffer(&png);
    if (buffer.open(QIODevice::WriteOnly)) picture.save(&buffer, "PNG");
    return png;
}

}  // namespace

// The chat's reply texts: when each was written and first drawn, and whether it
// holds a drawing.
class ClaudeDrawings::Chat {
public:
    // The `pictures`, oldest first, that are drawings in a text written after `sinceMs`.
    QList<ClaudeDrawing> drawingsAmong(const QString &path, const QList<Offered> &pictures,
                                       qint64 sinceMs) {
        if (path != m_path) {
            m_path = path;
            m_cursor = {};
        }
        ClaudeTranscript::resetIfStale(path, m_cursor, m_texts);
        ClaudeTranscript::walkFrom(path, m_cursor, [this](const QJsonObject &ev, qint64 ms) {
            if (ev.value(QStringLiteral("type")).toString() != QLatin1String("assistant")) return;
            const QJsonArray parts = ev.value(QStringLiteral("message")).toObject()
                                         .value(QStringLiteral("content")).toArray();
            for (const QJsonValue &part : parts)
                if (part[QStringLiteral("type")].toString() == QLatin1String("text"))
                    m_texts.append({ms, holdsDrawing(part[QStringLiteral("text")].toString())});
        });
        constexpr qsizetype kTexts = 100;   // more than Claude writes in kLatestMs
        if (m_texts.size() > kTexts) m_texts.remove(0, m_texts.size() - kTexts);

        QList<ClaudeDrawing> drawings;
        for (const Offered &p : pictures) {
            const qint64 at = p.at.toMSecsSinceEpoch();
            const auto text = std::find_if(m_texts.rbegin(), m_texts.rend(),
                                           [at](const Text &t) { return t.ms <= at; });
            if (text == m_texts.rend() || text->ms < sinceMs || at - text->ms > kLatestMs) continue;
            if (text->drawnMs == 0) text->drawnMs = at;
            if (text->drawing && at - text->drawnMs <= kTogetherMs)
                drawings.append({pngOf(p.picture), p.at});
        }
        return drawings;
    }

private:
    struct Text {
        qint64 ms;
        bool   drawing;
        qint64 drawnMs = 0;   // its first picture's time, 0 for none yet
    };
    QString m_path;
    ClaudeTranscript::Cursor m_cursor;
    QList<Text> m_texts;
};

ClaudeDrawings::ClaudeDrawings(std::function<QString(QObject *)> transcriptOf, QObject *parent,
                               int settleMs)
    : QObject(parent), m_transcriptOf(std::move(transcriptOf)), m_settleMs(settleMs) {
    m_clock.start();
}

ClaudeDrawings::~ClaudeDrawings() = default;

void ClaudeDrawings::setCollecting(bool on, const QDateTime &at) {
    if (!on) m_since.reset();
    else if (!m_since) m_since = at;
}

void ClaudeDrawings::offer(QObject *terminal, quint32 id, const QImage &picture, const QDateTime &at) {
    if (!m_since || !terminal || picture.isNull()) return;
    if (!m_terminals.contains(terminal))
        connect(terminal, &QObject::destroyed, this, [this, terminal] { m_terminals.remove(terminal); });
    Terminal &t = m_terminals[terminal];
    // A picture sent again under its id is the same one with a selection drawn
    // on it, up to 60 times a second.
    t.seen.removeIf([&at](const auto &seen) { return seen.value().msecsTo(at) > kLatestMs; });
    if (id != 0) {
        if (t.seen.contains(id)) return;
        t.seen.insert(id, at);
    }
    qsizetype bytes = picture.sizeInBytes();
    for (const Offered &w : std::as_const(t.waiting)) bytes += w.picture.sizeInBytes();
    if (bytes > kMostWaitingBytes) return;
    t.waiting.append({picture, at, m_clock.elapsed()});
    if (t.waiting.size() == 1 && !t.reading) judgeSoon(terminal);
}

void ClaudeDrawings::judgeSoon(QObject *terminal) {
    QTimer::singleShot(m_settleMs, this, [this, terminal] {
        if (m_terminals.contains(terminal)) judge(terminal);
    });
}

void ClaudeDrawings::judge(QObject *terminal) {
    Terminal &t = m_terminals[terminal];
    if (t.reading || t.waiting.isEmpty()) return;
    const auto settled = std::find_if(t.waiting.cbegin(), t.waiting.cend(), [this](const Offered &w) {
        return m_clock.elapsed() - w.offeredMs < m_settleMs;
    }) - t.waiting.cbegin();
    const QList<Offered> pictures = t.waiting.first(settled);
    t.waiting.remove(0, settled);
    const QString path = pictures.isEmpty() || !m_since ? QString() : m_transcriptOf(terminal);
    if (path.isEmpty()) {
        if (!t.waiting.isEmpty()) judgeSoon(terminal);
        return;
    }
    if (!t.chat) t.chat = std::make_shared<Chat>();
    t.reading = true;
    const auto drawings = runOnGlobalPool([chat = t.chat, path, pictures,
                                           since = m_since->toMSecsSinceEpoch()] {
        return chat->drawingsAmong(path, pictures, since);
    });
    onFutureFinished(drawings, this, [this, terminal](const QFuture<QList<ClaudeDrawing>> &read) {
        const auto it = m_terminals.find(terminal);
        if (it == m_terminals.end()) return;
        it->reading = false;
        keep(*it, read.result());
        if (!it->waiting.isEmpty()) judgeSoon(terminal);
    });
}

void ClaudeDrawings::keep(Terminal &t, const QList<ClaudeDrawing> &drawings) {
    for (ClaudeDrawing d : drawings) {
        // The same diagram again, under another id.
        if (std::any_of(t.kept.cbegin(), t.kept.cend(),
                        [&d](const ClaudeDrawing &k) { return k.png == d.png; }))
            continue;
        d.serial = ++m_lastSerial;
        t.kept.append(d);
    }
    qsizetype bytes = 0;
    for (const ClaudeDrawing &k : std::as_const(t.kept)) bytes += k.png.size();
    while (bytes > kMostBytes) bytes -= t.kept.takeFirst().png.size();
}

QList<ClaudeDrawing> ClaudeDrawings::of(const QObject *terminal) const {
    return m_terminals.value(terminal).kept;
}

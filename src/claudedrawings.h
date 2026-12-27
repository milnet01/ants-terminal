// ANTS-7219 — the diagrams each terminal's Claude drew, kept to look back at.
//
// A terminal is sent every picture Claude Code draws, and with some plugins
// that is every reply. The chat says which are diagrams: a picture belongs to
// the newest reply text written before it, and is kept when that text holds a
// ```typst or ```mermaid block and it is the first time the text was drawn.

#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

struct ClaudeDrawing {
    QByteArray png;
    QDateTime  at;
    quint64    serial = 0;   // its own; a newer drawing has a higher one
};

class ClaudeDrawings : public QObject {
    Q_OBJECT
public:
    // `transcriptOf`: the transcript of the Claude chat in a terminal, empty
    // for none. The chat is read at least `settleMs` after a picture, once
    // Claude Code has written the text it belongs to.
    explicit ClaudeDrawings(std::function<QString(QObject *terminal)> transcriptOf,
                            QObject *parent = nullptr, int settleMs = 3000);
    ~ClaudeDrawings() override;

    // While off, the state it starts in, nothing offered is kept. Nor is the
    // drawing of a text written before it was last switched on: that is a redraw.
    void setCollecting(bool on, const QDateTime &at = QDateTime::currentDateTime());

    // `terminal` was sent `picture`, with the sender's `id` for it, or 0.
    void offer(QObject *terminal, quint32 id, const QImage &picture,
               const QDateTime &at = QDateTime::currentDateTime());
    // Oldest first. The oldest go once a terminal's take more than kMostBytes.
    QList<ClaudeDrawing> of(const QObject *terminal) const;
    static constexpr qsizetype kMostBytes = 32 * 1024 * 1024;

private:
    struct Offered {
        QImage    picture;
        QDateTime at;
        qint64    offeredMs;   // by m_clock
    };
    class Chat;
    struct Terminal {
        QList<Offered> waiting;
        QHash<quint32, QDateTime> seen;   // the ids offered lately
        QList<ClaudeDrawing> kept;
        std::shared_ptr<Chat> chat;       // used by one worker at a time
        bool reading = false;
    };
    void judgeSoon(QObject *terminal);
    void judge(QObject *terminal);
    void keep(Terminal &t, const QList<ClaudeDrawing> &drawings);

    std::function<QString(QObject *)> m_transcriptOf;
    int m_settleMs;
    QElapsedTimer m_clock;
    std::optional<QDateTime> m_since;   // when collecting began; none while off
    quint64 m_lastSerial = 0;
    QHash<const QObject *, Terminal> m_terminals;
};

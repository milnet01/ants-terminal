#include "programstatus.h"

#include "utf8cut.h"

#include <QByteArray>
#include <QObject>

#include <algorithm>
#include <utility>

namespace {

using State = ProgramStatus::State;
using Need = ProgramStatus::Need;

// The protocol's hard limits, in bytes.
constexpr std::size_t kMostBytes = 4096;    // "ESC ] 7501 ;" and the end included
constexpr std::size_t kAroundPairs = 9;
constexpr std::size_t kMostKey = 16;
constexpr std::size_t kMostApp = 32;
constexpr std::size_t kMostId = 128;
constexpr std::size_t kMostSegment = 32;
constexpr int         kMostLevels = 8;
constexpr std::size_t kMostTitle = 256, kMostTitleDecoded = 192;
constexpr std::size_t kMostMessage = 2732, kMostMessageDecoded = 2048;

bool isWordByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.'
           || c == '+' || c == '-';
}
bool isValueByte(char c) { return isWordByte(c) || c == ',' || c == '/' || c == '='; }

std::string_view trimmed(std::string_view text) {
    const std::size_t from = text.find_first_not_of(" \t");
    if (from == std::string_view::npos) return {};
    return text.substr(from, text.find_last_not_of(" \t") - from + 1);
}

struct Pairs {
    std::optional<std::string_view> state, id, kind, progress, app, title, msg;
};

// None where the report breaks a limit. A malformed pair is left out.
std::optional<Pairs> split(std::string_view text) {
    if (text.size() + kAroundPairs > kMostBytes) return std::nullopt;
    Pairs pairs;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find(':'), text.size());
        const std::string_view pair = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        const std::size_t equals = pair.find('=');
        if (equals == std::string_view::npos) continue;
        const std::string_view key = trimmed(pair.substr(0, equals));
        const std::string_view value = trimmed(pair.substr(equals + 1));
        if (key.size() > kMostKey) return std::nullopt;
        if (!std::all_of(value.begin(), value.end(), isValueByte)) continue;
        const auto take = [value](std::optional<std::string_view> &into, std::size_t most = kMostBytes) {
            into = value;
            return value.size() <= most;
        };
        const bool fits = key == "state"    ? take(pairs.state)
                        : key == "id"       ? take(pairs.id, kMostId)
                        : key == "kind"     ? take(pairs.kind)
                        : key == "progress" ? take(pairs.progress)
                        : key == "app"      ? take(pairs.app, kMostApp)
                        : key == "title"    ? take(pairs.title, kMostTitle)
                        : key == "msg"      ? take(pairs.msg, kMostMessage)
                                            : true;   // a later revision's key
        if (!fits) return std::nullopt;
    }
    return pairs;
}

bool isId(std::string_view id) {
    int levels = 0;
    while (true) {
        const std::size_t end = std::min(id.find('/'), id.size());
        const std::string_view segment = id.substr(0, end);
        if (++levels > kMostLevels || segment.empty() || segment.size() > kMostSegment
            || !std::all_of(segment.begin(), segment.end(), isWordByte))
            return false;
        if (end == id.size()) return true;
        id.remove_prefix(end + 1);
    }
}

// None where it is not one line of base64 text. Characters that reorder or hide
// text are left out: this is shown outside the terminal's own grid.
std::optional<QString> decode(std::string_view base64, std::size_t most) {
    const std::size_t letters = std::min(base64.find('='), base64.size());
    if (letters % 4 == 1) return std::nullopt;   // no text encodes to that
    const auto bytes = QByteArray::fromBase64Encoding(
        QByteArray(base64.data(), qsizetype(base64.size())),
        QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
    if (!bytes || std::size_t((*bytes).size()) > most) return std::nullopt;
    const QString text = QString::fromUtf8(*bytes);
    if (text.toUtf8() != *bytes) return std::nullopt;   // not whole UTF-8
    QString shown;
    const QList<uint> characters = text.toUcs4();
    for (const char32_t c : characters) {
        const QChar::Category category = QChar::category(c);
        if (category == QChar::Other_Control) return std::nullopt;
        if (category == QChar::Separator_Line || category == QChar::Separator_Paragraph) shown += QLatin1Char(' ');
        else if (category != QChar::Other_Format) shown += QString::fromUcs4(&c, 1);
    }
    return shown.trimmed();
}

int percentOf(std::string_view digits) {
    if (digits.empty() || digits.size() > 3
        || !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return -1;
    const int percent = std::stoi(std::string(digits));
    return percent <= 100 ? percent : -1;
}

std::optional<State> stateOf(std::string_view word) {
    if (word == "idle") return State::Idle;
    if (word == "working") return State::Working;
    if (word == "done") return State::Done;
    if (word == "blocked") return State::Blocked;
    if (word == "error") return State::Error;
    return std::nullopt;
}

Need needOf(std::string_view word) {
    if (word == "permission") return Need::Permission;
    if (word == "question") return Need::Question;
    if (word == "auth") return Need::SignIn;
    return Need::Unknown;
}

QString inWords(const ProgramStatus &status) {
    switch (status.state) {
    case State::Idle:    return QObject::tr("at rest");
    case State::Working: return status.percent < 0 ? QObject::tr("working")
                                                   : QObject::tr("working, %1%").arg(status.percent);
    case State::Done:    return QObject::tr("finished");
    case State::Error:   return QObject::tr("failed");
    case State::Blocked: break;
    }
    switch (status.need) {
    case Need::Permission: return QObject::tr("needs your permission");
    case Need::Question:   return QObject::tr("asks you a question");
    case Need::SignIn:     return QObject::tr("needs you to sign in");
    case Need::Unknown:    break;
    }
    return QObject::tr("is waiting for you");
}

}  // namespace

QString ProgramStatus::who() const {
    return !app.isEmpty() ? app : !title.isEmpty() ? title : QObject::tr("A program");
}

QString ProgramStatus::text() const {
    constexpr qsizetype kMostShown = 200;
    QString line = who();
    if (!title.isEmpty() && title != line) line += QStringLiteral(" · ") + title;
    line += QStringLiteral(": ") + inWords(*this);
    if (message.isEmpty()) return line;
    return line + QStringLiteral(" — ")
           + (message.size() > kMostShown ? Utf16Cut::prefix(message, kMostShown) + QStringLiteral("…") : message);
}

template <typename Pred>
bool ProgramStatusBook::dropWhere(Pred pred) {
    return std::erase_if(m_records, pred) > 0;
}

bool ProgramStatusBook::report(std::string_view text, qint64 nowMs) {
    const std::optional<Pairs> pairs = split(text);
    if (!pairs || !pairs->state || (pairs->id && !isId(*pairs->id))) return false;
    const std::string id(pairs->id.value_or(std::string_view()));

    ProgramStatus next;
    const auto title = decode(pairs->title.value_or(std::string_view()), kMostTitleDecoded);
    const auto message = decode(pairs->msg.value_or(std::string_view()), kMostMessageDecoded);
    if (!title || !message) return false;

    if (*pairs->state == "clear") {
        const std::string below = id + '/';
        return dropWhere([&](const auto &entry) {
            return id.empty() || entry.first == id || entry.first.compare(0, below.size(), below) == 0;
        });
    }
    const std::optional<State> state = stateOf(*pairs->state);
    if (!state) return false;
    next.state = *state;
    next.title = *title;
    next.message = *message;
    if (*state == State::Blocked) next.need = needOf(pairs->kind.value_or(std::string_view()));
    if (*state == State::Blocked || *state == State::Working)
        next.percent = percentOf(pairs->progress.value_or(std::string_view()));
    if (const std::string_view app = pairs->app.value_or(std::string_view());
        std::all_of(app.begin(), app.end(), isWordByte))
        next.app = QString::fromLatin1(app.data(), qsizetype(app.size()));

    const auto held = m_records.find(id);
    next.sinceMs = held != m_records.end() && held->second.status.state == next.state ? held->second.status.sinceMs
                                                                                     : nowMs;
    if (held == m_records.end() && m_records.size() >= kMostRecords)
        m_records.erase(std::min_element(m_records.begin(), m_records.end(), [](const auto &a, const auto &b) {
            return a.second.updated < b.second.updated;
        }));
    m_records.insert_or_assign(id, Record{std::move(next), ++m_updates});
    return true;
}

bool ProgramStatusBook::endProgram() {
    return dropWhere([](const auto &entry) {
        return entry.second.status.state != State::Done && entry.second.status.state != State::Error;
    });
}

bool ProgramStatusBook::markSeen() {
    return dropWhere([](const auto &entry) {
        return entry.second.status.state == State::Done || entry.second.status.state == State::Error;
    });
}

std::optional<ProgramStatus> ProgramStatusBook::foremost() const {
    // The first of equals, so that two workers taking turns do not flicker.
    const auto first = std::max_element(m_records.begin(), m_records.end(), [](const auto &a, const auto &b) {
        return a.second.status.state < b.second.status.state;
    });
    if (first == m_records.end()) return std::nullopt;
    ProgramStatus status = first->second.status;
    // A record without a program's name takes it from the nearest one above.
    for (std::string id = first->first; status.app.isEmpty() && !id.empty();) {
        const std::size_t slash = id.rfind('/');
        id.resize(slash == std::string::npos ? 0 : slash);
        if (const auto above = m_records.find(id); above != m_records.end()) status.app = above->second.status.app;
    }
    return status;
}

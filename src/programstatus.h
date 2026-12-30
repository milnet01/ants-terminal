// What the programs in one terminal say they are doing: OSC 7501, the Program
// Status Protocol (ANTS-8107). Contract: tests/features/program_status/spec.md.
#pragma once

#include <QString>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

struct ProgramStatus {
    // The later one is shown where a terminal holds several.
    enum class State : std::uint8_t { Idle, Done, Working, Error, Blocked };
    enum class Need : std::uint8_t { Unknown, Permission, Question, SignIn };   // where Blocked

    State   state = State::Idle;
    Need    need = Need::Unknown;
    int     percent = -1;    // -1 where not told
    QString app;             // these three come from the program: never markup
    QString title;
    QString message;
    qint64  sinceMs = 0;     // when it came to this state

    QString who() const;     // "terraform"; "A program" where it gives no name
    QString text() const;    // "terraform: needs your permission — Apply 3 changes?"
};

// The newest report under each id. Everything reported is untrusted.
class ProgramStatusBook {
public:
    // Asked with "?", this is the whole answer. Nothing reported is sent back.
    static constexpr std::string_view kAnswer =
        "\x1b]7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth\x1b\\";
    static constexpr std::size_t kMostRecords = 256;

    // Takes what follows "7501;". False where it changed nothing.
    bool report(std::string_view pairs, qint64 nowMs);
    // The program has ended. What it finished or failed stays for the user to see.
    bool endProgram();
    // The user has seen what finished or failed.
    bool markSeen();

    bool empty() const { return m_records.empty(); }
    std::size_t size() const { return m_records.size(); }
    std::optional<ProgramStatus> foremost() const;

private:
    struct Record {
        ProgramStatus status;
        std::uint64_t updated = 0;   // a count of reports, not a time
    };
    template <typename Pred> bool dropWhere(Pred pred);

    std::map<std::string, Record, std::less<>> m_records;   // by id; "" is the terminal's own
    std::uint64_t m_updates = 0;
};

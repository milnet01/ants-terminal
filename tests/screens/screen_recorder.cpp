// ANTS-1003, ANTS-1004, ANTS-1006 — runs a program in a pseudo-terminal whose
// screen is Ants' own (VtParser and TerminalGrid), presses keys, and keeps what
// a comparison needs:
//
//   screen_recorder OUTDIR ROWS COLS KEYS PROGRAM [ARGS...]
//
//   OUTDIR/stream  every byte the program printed
//   OUTDIR/cuts    one offset into it per screen taken
//   OUTDIR/N.txt   Ants' screen N: its rows, then "cursor ROW COL"
//
// KEYS is a file with one line per screen after the first: the keys to press
// before it, with \e, \r, \n, \t, \\ and \xHH escapes. A screen is taken once the
// program has printed nothing for a moment. The other terminals are then given
// the same bytes up to the same offset (compare.py), so a screen caught early
// is still a fair comparison.

#include "terminalgrid.h"
#include "vtparser.h"

#include <QByteArray>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <poll.h>
#include <pty.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr int kQuietMs = 400;     // no output for this long: the screen is ready
constexpr int kLongestMs = 8000;  // a program that never stops printing

std::string unescape(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) { out += s[i]; continue; }
        switch (const char c = s[++i]) {
        case 'e': out += '\x1b'; break;
        case 'r': out += '\r'; break;
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'x': out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)); i += 2; break;
        default: out += c;
        }
    }
    return out;
}

void appendUtf8(std::string &out, uint32_t cp) {
    out += QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1).toStdString();
}

std::string screenText(const TerminalGrid &g) {
    std::string out;
    for (int r = 0; r < g.rows(); ++r) {
        const auto &cells = g.screenRowCells(r);
        const auto &marks = g.screenCombining(r);
        std::string row;
        for (int c = 0; c < static_cast<int>(cells.size()); ++c) {
            if (cells[c].isWideCont) continue;
            appendUtf8(row, cells[c].codepoint ? cells[c].codepoint : ' ');
            if (const auto it = marks.find(c); it != marks.end())
                for (const uint32_t m : it->second) appendUtf8(row, m);
        }
        out += row.erase(row.find_last_not_of(' ') + 1) + '\n';
    }
    return out + "cursor " + std::to_string(g.cursorRow()) + ' ' + std::to_string(g.cursorCol())
        + '\n';
}

struct Recorder {
    std::string dir;
    int fd;
    TerminalGrid grid;
    VtParser parser;
    std::string stream, cuts;
    int screens = 0;
    bool ended = false;

    Recorder(std::string outDir, int master, int rows, int cols)
        : dir(std::move(outDir)), fd(master), grid(rows, cols),
          parser([this](const VtAction &a) { grid.processAction(a); }) {
        grid.setOsc133KeyForTest(QByteArray());
        grid.setResponseCallback([this](const std::string &reply) { send(reply); });
    }
    void send(const std::string &keys) const {
        for (size_t at = 0; at < keys.size();) {
            const ssize_t n = write(fd, keys.data() + at, keys.size() - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;   // the program has gone
            at += static_cast<size_t>(n);
        }
    }
    // A key as the terminal window would send it: Return obeys newline mode.
    void press(const std::string &keys) const {
        send(grid.newLineMode() && keys == "\r" ? keys + '\n' : keys);
    }
    void readUntilQuiet() {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        while (!ended && Clock::now() - start < std::chrono::milliseconds(kLongestMs)) {
            pollfd p{fd, POLLIN, 0};
            const int ready = poll(&p, 1, kQuietMs);
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0) return;
            char buf[65536];
            const ssize_t n = read(fd, buf, sizeof buf);
            if (n <= 0) { ended = true; return; }
            stream.append(buf, static_cast<size_t>(n));
            parser.feed(buf, static_cast<int>(n));
        }
    }
    void takeScreen() {
        std::ofstream(dir + '/' + std::to_string(screens++) + ".txt") << screenText(grid);
        cuts += std::to_string(stream.size()) + '\n';
    }
};

}  // namespace

int main(int argc, char **argv) {
    TerminalGrid::ensureUtf8CType();
    if (argc < 6) {
        fprintf(stderr, "usage: screen_recorder OUTDIR ROWS COLS KEYS PROGRAM [ARGS...]\n");
        return 2;
    }
    const int rows = atoi(argv[2]), cols = atoi(argv[3]);
    std::vector<std::string> steps;
    std::ifstream keys(argv[4]);
    for (std::string line; std::getline(keys, line);) steps.push_back(unescape(line));

    winsize size{};
    size.ws_row = static_cast<unsigned short>(rows);
    size.ws_col = static_cast<unsigned short>(cols);
    int master = -1;
    const pid_t child = forkpty(&master, nullptr, nullptr, &size);
    if (child < 0) { perror("forkpty"); return 2; }
    if (child == 0) {
        setenv("TERM", "xterm-256color", 1);
        execvp(argv[5], argv + 5);
        perror(argv[5]);
        _exit(127);
    }
    signal(SIGPIPE, SIG_IGN);

    Recorder rec(argv[1], master, rows, cols);
    rec.readUntilQuiet();
    rec.takeScreen();
    for (const std::string &step : steps) {
        if (rec.ended) break;
        rec.press(step);
        rec.readUntilQuiet();
        rec.takeScreen();
    }
    std::ofstream(rec.dir + "/stream", std::ios::binary) << rec.stream;
    std::ofstream(rec.dir + "/cuts") << rec.cuts;

    close(master);
    kill(child, SIGKILL);
    int status = 0;
    waitpid(child, &status, 0);
    // 127 is the exec above failing: a missing program is not a clean run.
    return rec.ended && WIFEXITED(status) && WEXITSTATUS(status) == 127 ? 2 : 0;
}

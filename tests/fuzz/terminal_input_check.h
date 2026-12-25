#pragma once

// ANTS-1005 — one terminal input, run through VtParser and TerminalGrid, and
// what must hold afterwards whatever the bytes are. Shared by the libFuzzer
// target (fuzz_terminal.cpp) and the test that replays saved inputs
// (tests/features/terminal_fuzz_corpus), so an input the fuzzer finds becomes a
// test by saving its file.
//
// Input: byte 0 picks the rows, byte 1 the columns, the rest is what the child
// program printed. A NUL, which a terminal ignores, is read here as "resize to
// the next two bytes", so resizes land between any two bytes of the stream.

#include "terminalgrid.h"
#include "vtparser.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace ants_fuzz {

inline int rowsFrom(uint8_t b) { return 1 + b % 40; }
inline int colsFrom(uint8_t b) { return 2 + b % 90; }   // a wide character needs two
inline constexpr int kScrollback = 60;

struct Terminal {
    TerminalGrid grid;
    VtParser parser;
    Terminal(int rows, int cols)
        : grid(rows, cols), parser([this](const VtAction &a) { grid.processAction(a); }) {
        grid.setOsc133KeyForTest(QByteArray());
        grid.setMaxScrollback(kScrollback);
    }
    // `step` bytes at a time; 0 hands over each stretch between resizes whole.
    void run(const uint8_t *data, size_t size, size_t step) {
        size_t at = 0;
        while (at < size) {
            if (data[at] == 0) {
                if (at + 2 >= size) return;
                grid.resize(rowsFrom(data[at + 1]), colsFrom(data[at + 2]));
                at += 3;
                continue;
            }
            size_t end = at;
            while (end < size && data[end] != 0) ++end;
            const size_t n = step == 0 ? end - at : std::min(step, end - at);
            parser.feed(reinterpret_cast<const char *>(data + at), static_cast<int>(n));
            at += n;
        }
    }
};

inline std::string at(const char *what, int index, long long value) {
    return std::string(what) + " (row " + std::to_string(index) + ", value "
        + std::to_string(value) + ")";
}

// The bounds every reader of the grid relies on. Empty when all hold.
inline std::string checkBounds(const TerminalGrid &g) {
    const int rows = g.rows(), cols = g.cols();
    if (g.cursorRow() < 0 || g.cursorRow() >= rows)
        return at("cursor row outside the screen", rows, g.cursorRow());
    if (g.cursorCol() < 0 || g.cursorCol() >= cols)
        return at("cursor column outside the screen", cols, g.cursorCol());
    if (g.scrollTop() < 0 || g.scrollTop() > g.scrollBottom() || g.scrollBottom() >= rows)
        return at("scroll region outside the screen", g.scrollTop(), g.scrollBottom());
    if (g.scrollbackSize() > g.maxScrollback())
        return at("scrollback over its cap", g.maxScrollback(), g.scrollbackSize());
    for (int r = 0; r < rows; ++r) {
        const auto &cells = g.screenRowCells(r);
        if (static_cast<int>(cells.size()) != cols)
            return at("screen row of the wrong width", r, static_cast<long long>(cells.size()));
        for (int c = 0; c < cols; ++c) {
            if (cells[c].isWideCont && (c == 0 || !cells[c - 1].isWideChar))
                return at("half a wide character, its lead gone", r, c);
            if (cells[c].isWideChar && c + 1 < cols && !cells[c + 1].isWideCont)
                return at("half a wide character, its second cell gone", r, c);
        }
        for (const auto &kv : g.screenCombining(r))
            if (kv.first < 0 || kv.first >= cols)
                return at("combining mark outside its row", r, kv.first);
        for (const auto &h : g.screenHyperlinks(r))
            if (h.startCol < 0 || h.endCol >= cols || h.startCol > h.endCol)
                return at("hyperlink outside its row", r, h.endCol);
    }
    const int total = g.scrollbackSize() + rows;
    for (int i = 0; i < g.scrollbackSize(); ++i)
        for (const auto &kv : g.scrollbackCombining(i))
            if (kv.first < 0) return at("combining mark outside its scrollback line", i, kv.first);
    for (const PromptRegion &p : g.promptRegions())
        if (p.startLine < 0 || p.startLine >= total || p.endLine >= total)
            return at("prompt region past the last line", p.startLine, p.endLine);
    return {};
}

// How the bytes were split across reads must not show: a program's output
// arrives in whatever pieces the kernel hands over.
inline std::string compare(const TerminalGrid &a, const TerminalGrid &b) {
    if (a.rows() != b.rows() || a.cols() != b.cols()) return "size differs";
    if (a.cursorRow() != b.cursorRow() || a.cursorCol() != b.cursorCol())
        return at("cursor differs", a.cursorRow() - b.cursorRow(), a.cursorCol() - b.cursorCol());
    if (a.scrollbackSize() != b.scrollbackSize())
        return at("scrollback differs", a.scrollbackSize(), b.scrollbackSize());
    if (a.altScreenActive() != b.altScreenActive()) return "active screen differs";
    const auto cellsDiffer = [](const std::vector<Cell> &x, const std::vector<Cell> &y) {
        if (x.size() != y.size()) return 0;
        for (size_t c = 0; c < x.size(); ++c)
            if (x[c].codepoint != y[c].codepoint || x[c].isWideChar != y[c].isWideChar
                || x[c].isWideCont != y[c].isWideCont)
                return static_cast<int>(c);
        return -1;
    };
    for (int r = 0; r < a.rows(); ++r) {
        if (const int c = cellsDiffer(a.screenRowCells(r), b.screenRowCells(r)); c >= 0)
            return at("screen cell differs", r, c);
        if (a.screenCombining(r) != b.screenCombining(r)) return at("combining marks differ", r, 0);
        if (a.screenLineWrapped(r) != b.screenLineWrapped(r)) return at("line wrap differs", r, 0);
    }
    for (int i = 0; i < a.scrollbackSize(); ++i)
        if (const int c = cellsDiffer(a.scrollbackLine(i), b.scrollbackLine(i)); c >= 0)
            return at("scrollback cell differs", i, c);
    return {};
}

// Empty when the input is handled properly, else what went wrong.
inline std::string checkInput(const uint8_t *data, size_t size) {
    if (size < 2) return {};
    const int rows = rowsFrom(data[0]), cols = colsFrom(data[1]);
    Terminal whole(rows, cols), bytes(rows, cols);
    whole.run(data + 2, size - 2, 0);
    if (std::string e = checkBounds(whole.grid); !e.empty()) return e;
    bytes.run(data + 2, size - 2, 1);
    if (std::string e = checkBounds(bytes.grid); !e.empty()) return "one byte at a time: " + e;
    if (std::string e = compare(whole.grid, bytes.grid); !e.empty())
        return "whole against one byte at a time: " + e;
    return {};
}

}  // namespace ants_fuzz

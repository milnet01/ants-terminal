#include "vtparser.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace std::string_view_literals;

constexpr std::size_t stringLimit = 10 * 1024 * 1024;

std::string inputFor(std::uint32_t seed, std::size_t bytes) {
    std::mt19937 random(seed);
    std::string input = "text\a\x1b(B\x1b[?1:2h\x1b_diff-probe\x1b\\"
                        "\x1b[9999999999999999999m";
    input.front() = static_cast<char>('a' + random() % 26);
    input.reserve(bytes);
    input += "\x1b[";
    for (int i = 0; i < 40; ++i) input += "1:";
    input += "2m";

    if (bytes >= input.size() + stringLimit + 16) {
        input += std::string_view{"\x1b]\x1bP\x1b_"}.substr(2 * (seed % 3), 2);
        input.append(stringLimit + 1, 'a' + random() % 26);
        input += "\x1b\\ tail";
    }

    constexpr std::string_view sequences[] = {
        "\x1b[38:2::255:20:5m", "\x1b[>1;2q", "\x1b[1;2 $p", "\x1b[2?3;4m",
        "\x1b]0;title\a", "\x1bP1;2q#3!20~\x1b\\", "\x1b_Ga=T;data\x1b\\",
        "\x1bXignored\x1b\\", "\x1b^ignored\x18", "\x1b]old\x1b]new\a",
        "\x9b?25h", "\x9d" "0;c1\x9c", "\x90q~\x9c", "\x9f" "apc\x9c",
        "\xc2\x9b" "2J", "\xc2\x9d" "0;utf8\xc2\x9c",
        "plain text \xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80",
        "\xc0\xaf\xed\xa0\x80\xf4\x90\x80\x80\xff", "\xe2\x82" "broken",
    };
    constexpr auto interesting =
        "\x00\x07\x08\x0a\x0d\x18\x1a\x1b[]P_\\\x7f"
        "\x80\x84\x85\x8e\x8f\x90\x98\x9b\x9c\x9d\x9e\x9f"
        "0123456789;:?>=< $@ABCDHJmnpqrs~"sv;
    while (input.size() < bytes) {
        const auto sequence = sequences[random() % std::size(sequences)];
        switch (random() % 6) {
        case 0: input += sequence.substr(0, 1 + random() % sequence.size()); input += " next text "; break;
        case 1: input += interesting[random() % interesting.size()]; break;
        case 2: input += static_cast<char>(random() & 255); break;
        default: input += sequence; break;
        }
    }
    input.resize(bytes);
    return input;
}

std::string escaped(std::string_view bytes) {
    constexpr auto hex = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() + 2);
    result += '"';
    for (unsigned char byte : bytes) {
        if (byte == '\\' || byte == '"') {
            result += '\\';
            result += static_cast<char>(byte);
        } else if (byte >= 0x20 && byte <= 0x7e) {
            result += static_cast<char>(byte);
        } else {
            result += "\\x";
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
    }
    result += '"';
    return result;
}

std::optional<std::size_t> printOffset(const VtAction &action, std::string_view input,
                                       std::size_t start, std::size_t end) {
    if (!action.printRun || action.printRunLen < 0) return std::nullopt;
    const auto offset = reinterpret_cast<std::uintptr_t>(action.printRun)
                      - reinterpret_cast<std::uintptr_t>(input.data());
    if (offset < start || offset > end
        || static_cast<std::size_t>(action.printRunLen) > end - offset) return std::nullopt;
    return offset;
}

std::string actionRecord(const VtAction &action, std::string_view input,
                         std::optional<std::size_t> offset) {
    // A field added to VtAction must also be added to the dump.
    const auto &[type, codepoint, printRun, printRunLen, controlChar, finalChar,
                 params, colonSep, intermediate, payload, truncated, paramsTruncated] = action;
    std::ostringstream out;
    out << "type=" << static_cast<int>(type) << " codepoint=" << codepoint
        << " printRunLen=" << printRunLen << " printRun=";
    if (offset) {
        out << '@' << *offset << ':' << escaped(input.substr(*offset, printRunLen));
    } else {
        out << (printRun ? "invalid" : "null");
    }
    out << " controlChar=" << escaped(std::string_view(&controlChar, 1))
        << " finalChar=" << escaped(std::string_view(&finalChar, 1))
        << " params=[";
    for (int param : params) out << ' ' << param;
    out << " ] colonSep=[";
    for (bool colon : colonSep) out << ' ' << colon;
    out << " ] intermediate=" << escaped(intermediate) << " payload=" << escaped(payload)
        << " truncated=" << truncated << " paramsTruncated=" << paramsTruncated;
    return std::move(out).str();
}

void showAction(const char *label, std::string_view action, std::size_t difference) {
    constexpr std::size_t context = 160;
    std::cerr << label << ": ";
    if (action.size() <= 2 * context) {
        std::cerr << action << '\n';
        return;
    }
    const auto start = difference > context ? difference - context : 0;
    const auto excerpt = action.substr(start, 2 * context);
    std::cerr << (start ? "..." : "") << excerpt
              << (start + excerpt.size() < action.size() ? "..." : "") << '\n';
}

struct Difference {};
struct DumpError {};
struct InvalidPrintRun {};

std::size_t run(std::string_view input, std::uint32_t seed, bool chunked, std::istream *base) {
    std::mt19937 chunks(seed);
    std::size_t start = 0, end = 0, count = 0, lastPrintEnd = 0;
    std::string expected;
    auto record = [&](const std::string &actual, std::size_t position) {
        if (!base) {
            std::cout << actual << '\n';
            if (!std::cout) throw DumpError{};
            return;
        }
        if (!std::getline(*base, expected)) throw DumpError{};
        if (expected == actual) return;
        const auto difference = std::mismatch(expected.begin(), expected.end(),
                                              actual.begin(), actual.end()).first - expected.begin();
        constexpr std::size_t context = 24;
        const auto first = chunked ? start : position;
        const auto last = chunked ? end : position;
        const auto nearby = first > context ? first - context : 0;
        std::cerr << "Difference at seed " << seed << " (" << input.size() << " bytes), "
                  << (chunked ? "chunked" : "whole")
                  << ", action " << count << ", near byte " << position
                  << " (feed [" << start << ", " << end << "))\n"
                  << "Input at byte " << nearby << ": "
                  << escaped(input.substr(nearby, last - nearby + context)) << '\n';
        showAction("Base", expected, difference);
        showAction("Working", actual, difference);
        throw Difference{};
    };

    VtParser parser([&](const VtAction &action) {
        const auto offset = printOffset(action, input, start, end);
        auto fields = actionRecord(action, input, offset);
        record("feed=" + std::to_string(start) + "-" + std::to_string(end) + " " + fields,
               offset.value_or(std::max(start, lastPrintEnd)));
        if (base && action.printRun && !offset) throw InvalidPrintRun{};
        if (offset) lastPrintEnd = *offset + action.printRunLen;
        ++count;
    });
    while (start < input.size()) {
        const auto length = chunked ? std::min<std::size_t>(1 + chunks() % 256, input.size() - start)
                                    : input.size();
        end = start + length;
        parser.feed(input.data() + start, static_cast<int>(length));
        start = end;
    }
    record("<end of actions>", input.size());
    return count;
}

template <typename Number>
bool readNumber(std::string_view text, Number &number) {
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end;
}

} // namespace

int main(int argc, char **argv) {
    std::uint32_t seed;
    int bytes;
    if ((argc != 3 && argc != 4) || !readNumber(argv[1], seed)
        || !readNumber(argv[2], bytes) || bytes <= 0) {
        std::cerr << "vtparser-diff: invalid driver arguments\n";
        return 2;
    }

    std::ifstream dump;
    std::istream *base = nullptr;
    if (argc == 4) {
        dump.open(argv[3], std::ios::binary);
        base = &dump;
    }
    try {
        const auto input = inputFor(seed, bytes);
        const auto chunked = run(input, seed, true, base);
        const auto whole = run(input, seed, false, base);
        if (base && chunked + whole == 0) {
            std::cerr << "vtparser-diff: zero actions for seed " << seed << '\n';
            return 2;
        }
        if (base ? dump.peek() != std::char_traits<char>::eof() || dump.bad()
                 : !std::cout.flush())
            throw DumpError{};
    } catch (const Difference &) {
        return 1;
    } catch (const DumpError &) {
        std::cerr << "vtparser-diff: cannot read or write action dump for seed " << seed << '\n';
        return 2;
    } catch (const InvalidPrintRun &) {
        std::cerr << "vtparser-diff: print run is outside the feed buffer for seed " << seed << '\n';
        return 2;
    }
    return 0;
}

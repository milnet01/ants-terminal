// Splits a program's output into text and terminal escape sequences.

#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <functional>

// A single action the parser emits for the grid to execute
struct VtAction {
    enum Type {
        Print,          // Regular character to display. Either single `codepoint`
                        // (UTF-8 decoded, may be wide / combining) or a run of
                        // printable text pointed to by `printRun`.
        Execute,        // C0 control char (BEL, BS, HT, LF, CR, etc.)
        CsiDispatch,    // CSI sequence complete (cursor move, erase, SGR, etc.)
        EscDispatch,    // ESC sequence complete
        OscEnd,         // OSC sequence complete (window title, etc.)
        DcsEnd,         // DCS sequence complete (Sixel, etc.)
        ApcEnd,         // APC sequence complete (Kitty graphics, etc.)
    };

    Type type = Print;
    uint32_t codepoint = 0;       // For Print (scalar path: single decoded codepoint)
    // For Print coalesced runs: pointer into the caller's feed() buffer +
    // length. Only valid for the duration of the ActionCallback invocation;
    // consumers must copy bytes out before returning if they need them later.
    // When `printRun != nullptr`, `codepoint` is zero and the run is UTF-8:
    // printable-ASCII bytes (each in [0x20..0x7E]) and complete, valid
    // multi-byte characters at or above U+00A0 (ANTS-7935). It holds no
    // control, C1 codepoint, invalid byte or cut-off character, so each
    // character it holds is one the scalar path would print as its own
    // Print action. forEachPrintCodepoint() decodes it.
    //
    // LIFETIME WARNING: consumers that store VtActions past the callback
    // must copy the run's bytes somewhere they own and repoint `printRun`
    // (VtBatchBuilder in vtstream.h keeps an offset into the batch's raw
    // bytes), or expand the run into per-byte Print actions — the
    // feed-buffer memory is gone by the time the stored action is
    // dispatched. The direct-callback path
    // (bench, tests, synchronous TerminalGrid::processAction) is safe
    // because the action is consumed on the stack before the callback
    // returns.
    const char *printRun = nullptr;
    int printRunLen = 0;
    char controlChar = 0;         // For Execute
    char finalChar = 0;           // For CSI/ESC dispatch
    std::vector<int> params;      // CSI parameters
    std::vector<bool> colonSep;   // true if param[i] was preceded by ':' (sub-parameter)
    std::string intermediate;     // Intermediate bytes; for CSI, also the private prefix (? > = <)
    std::string payload;          // The string body, for OscEnd, DcsEnd and ApcEnd
    // True when the OSC/DCS/APC payload hit the kMaxStringBytes cap
    // (vtparser.cpp) and was silently truncated. Consumers that act on the payload byte-for-byte
    // (OSC 52 base64 clipboard, OSC 8 hyperlink URI) MUST refuse a truncated
    // payload rather than decode a corrupt prefix. ANTS-1663.
    bool truncated = false;
    // True when a CSI's parameter list hit the kMaxParams cap (vtparser.cpp)
    // and one or more params were dropped. Parallels `truncated` for OSC/DCS/APC strings:
    // a consumer that would otherwise apply a partial/garbage param chain (a
    // state the stream never specified) can detect + refuse it. ANTS-1827.
    bool paramsTruncated = false;
};

// ANTS-7935 — the codepoint of the run character at `p`, advancing `p`
// past it. Valid only on a print run's bytes, which are known-good UTF-8.
inline uint32_t takeRunCodepoint(const unsigned char *&p) {
    uint32_t cp = *p++;
    if (cp < 0x80) return cp;
    const int extra = cp < 0xE0 ? 1 : cp < 0xF0 ? 2 : 3;
    cp &= 0x3Fu >> extra;
    for (int k = 0; k < extra; ++k)
        cp = (cp << 6) | (*p++ & 0x3Fu);
    return cp;
}

// ANTS-7935 — calls f(codepoint) for each character a Print action prints,
// single or run, in order: the action stream as the scalar path emits it.
template <typename F>
void forEachPrintCodepoint(const VtAction &a, F &&f) {
    if (a.printRun == nullptr) {
        f(a.codepoint);
        return;
    }
    const auto *p = reinterpret_cast<const unsigned char *>(a.printRun);
    const auto *end = p + a.printRunLen;
    while (p < end) f(takeRunCodepoint(p));
}

// VT100/xterm escape sequence parser — state machine based on
// Paul Williams' DEC-compatible parser model.
class VtParser {
public:
    // The action is handed over as an rvalue: a consumer that keeps it (the
    // worker's VtBatchBuilder) moves its params and payload instead of
    // copying them (ANTS-7327). A callback taking `const VtAction &` binds too.
    using ActionCallback = std::function<void(VtAction &&)>;

    explicit VtParser(ActionCallback callback);

    void feed(const char *data, int length);

    // ANTS-6658 — true between sequences: in Ground with no UTF-8 character
    // half-read, so bytes fed now cannot land inside another sequence.
    bool atGround() const { return m_state == Ground && m_utf8Remaining == 0; }

private:
    enum State {
        Ground,
        Escape,
        EscapeIntermediate,
        CsiEntry,
        CsiParam,
        CsiIntermediate,
        CsiIgnore,      // malformed CSI: consumed up to its final byte, not dispatched
        OscString,
        OscStringEsc,   // peek-state: just saw ESC inside OSC body — see vtparser.cpp
        DcsString,      // DCS sequence (Sixel graphics)
        DcsStringEsc,   // peek-state: just saw ESC inside DCS body
        ApcString,      // APC sequence (Kitty graphics)
        ApcStringEsc,   // peek-state: just saw ESC inside APC body
        IgnoreString,   // SOS, PM — consumed and ignored
        IgnoreStringEsc,// peek-state: just saw ESC inside SOS/PM body
    };

    // The one list of the string states, peek states included: every site
    // that asks "is this a string state?" reads it. No default case, so
    // -Wswitch makes a new state choose a side here.
    static constexpr bool isStringState(State s) {
        switch (s) {
        case OscString: case OscStringEsc:
        case DcsString: case DcsStringEsc:
        case ApcString: case ApcStringEsc:
        case IgnoreString: case IgnoreStringEsc:
            return true;
        case Ground: case Escape: case EscapeIntermediate:
        case CsiEntry: case CsiParam: case CsiIntermediate: case CsiIgnore:
            return false;
        }
        return false;
    }
    // The accumulator a collecting string state appends to; null for every
    // other state (SOS and PM drop their body).
    std::string *stringBuffer(State s) {
        switch (s) {
        case OscString: return &m_oscString;
        case DcsString: return &m_dcsString;
        case ApcString: return &m_apcString;
        default: return nullptr;
        }
    }

    void processChar(uint32_t ch);
    void processCsi(uint32_t ch);     // CsiEntry, CsiParam, CsiIntermediate, CsiIgnore
    void processString(uint32_t ch);  // the OSC/DCS/APC/SOS/PM states and their peek states

    void emitExecute(uint32_t ch);
    void dispatchEsc(uint32_t ch);    // emits EscDispatch, returns to Ground
    void dispatchCsi(uint32_t ch);    // emits CsiDispatch, returns to Ground
    // Close a CSI parameter. Past the cap it is dropped and the CSI is marked
    // truncated (ANTS-1827).
    void pushParam(int value);
    // Emit the End action for the string in `buf`, then enter `next`.
    void endString(VtAction::Type type, std::string &buf, State next);

    // Enter a state and reset what that state collects, except a string
    // buffer: enterStringIfIntroducer clears that. A move that must keep
    // what was collected (CsiEntry to CsiParam, CsiParam to CsiIntermediate,
    // either to CsiIgnore) assigns m_state directly instead.
    void transition(State newState);

    // Enter a string-collecting state iff `ch` is a string introducer
    // (] OSC, P DCS, _ APC, X SOS, ^ PM) — performs the transition and
    // returns true. Returns false (no state change) for every other byte.
    // The one place string introducers are decoded: the Escape state, the
    // 8-bit C1 forms and the *StringEsc peek states all call it. From a peek
    // state the caller discards a false to Ground, so c=RIS, [=CSI, … stay
    // discarded (ANTS-1777, docs/specs/ANTS-1777-safe-re-arm-string-introducers.md).
    bool enterStringIfIntroducer(uint32_t ch);

    // UTF-8 decoding
    void feedByte(uint8_t byte);

    // Append a codepoint to an OSC/DCS/APC accumulator as UTF-8, bounded by
    // maxBytes. Returns false (without writing) when the append would exceed
    // the cap, so the caller can flag the payload as truncated. ANTS-1663.
    static bool appendUtf8(std::string &out, uint32_t ch, size_t maxBytes);

    ActionCallback m_callback;
    State m_state = Ground;

    // CSI accumulation
    std::vector<int> m_params;
    std::vector<bool> m_colonSep;  // parallel to m_params: true if preceded by ':'
    bool m_nextIsSubParam = false; // set by ':' separator for next param
    int m_currentParam = -1;  // -1 means "not started"
    std::string m_intermediate;
    std::string m_oscString;
    std::string m_dcsString;  // DCS payload (Sixel data)
    std::string m_apcString;  // APC payload (Kitty graphics)
    bool m_stringTruncated = false; // set when the active OSC/DCS/APC payload
                                    // overflowed its cap; surfaced on the End
                                    // action's `truncated` field. ANTS-1663.
    bool m_paramsTruncated = false; // set when the active CSI dropped a param
                                    // at the kMaxParams cap; surfaced on the
                                    // CsiDispatch `paramsTruncated`. ANTS-1827.

    // UTF-8 decoder state
    uint32_t m_utf8Accum = 0;
    int m_utf8Remaining = 0;
    int m_utf8ExpectedLen = 0;
};

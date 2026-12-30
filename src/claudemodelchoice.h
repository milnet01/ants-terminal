#pragma once

// A Claude Code model and thinking effort, chosen in Ants. Contract:
// tests/features/claude_model_choice/spec.md. ANTS-6838.

#include <QString>

struct ClaudeChoice {
    QString model;    // as `claude --model` takes it; empty where not chosen
    QString effort;   // as `claude --effort` takes it; empty where not chosen

    bool isEmpty() const { return model.isEmpty() && effort.isEmpty(); }
    QString text() const;   // "Opus, high thinking"
    friend bool operator==(const ClaudeChoice &, const ClaudeChoice &) = default;
};

// A choice for every session started in Ants, for a while.
struct ClaudeOverride {
    ClaudeChoice choice;
    qint64 untilSecs = 0;   // Unix time; 0 until switched off

    bool isOn(qint64 nowSecs) const {
        return !choice.isEmpty() && (untilSecs == 0 || nowSecs < untilSecs);
    }
    friend bool operator==(const ClaudeOverride &, const ClaudeOverride &) = default;
    QString endText() const;   // "until 18:30", or "until switched off"
};

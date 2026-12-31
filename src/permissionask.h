#pragma once

// ANTS-8109 — a permission question of a Claude chat, as its add-on sends it
// (packaging/claude-mod/hooks/permission.js), and what a notice says of it.
// Contract: tests/features/claude_permission_notice/spec.md.

#include <QString>

#include <optional>

class QJsonObject;

struct PermissionAsk {
    QString token;          // names this question in the answer
    QString sessionId;
    QString text;           // for the notice
    bool mayAllow = false;  // `text` shows all that would run

    // The token that `event` names; empty where it holds none.
    static QString tokenIn(const QJsonObject &event);
    // Nothing where `event` is no such question.
    static std::optional<PermissionAsk> read(const QJsonObject &event);
};

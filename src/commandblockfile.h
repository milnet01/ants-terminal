#pragma once

// ANTS-5180 — a finished command's output, in a file for a Claude chat to read.
// Contract: tests/features/give_output_to_claude/spec.md.

#include <QString>

#include <optional>

struct CommandBlock {
    QString command;              // empty where it is not known
    QString output;
    std::optional<int> exitCode;  // none where the shell did not tell it
};

namespace CommandBlockFile {

// Writes the block to a new file that only the user can read, and returns the
// file's path. Empty where it cannot be written.
QString save(const CommandBlock &block);

// What stands for the block in the chat: one line, with no part of the command
// but the program's name.
QString mention(const CommandBlock &block, const QString &path);

// Deletes the files of more than a week ago.
void tidy();

}  // namespace CommandBlockFile

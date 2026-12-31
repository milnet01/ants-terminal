// Remembers how each test ended on which code, to tell a flaky test from a
// broken one.

#pragma once

#include "testrescache.h"

namespace TestHistory {

// Empty when the working tree cannot be identified or changed after the run.
// For ctest, pass the absolute build folder to include its Ninja log.
// Both fingerprint calls can return the same snapshot's paths in changed.
// Use those paths only when the fingerprint is known.
QString fingerprint(const QString &root, qint64 finishedAtMs = 0, const QString &buildDir = {},
                    QStringList *changed = nullptr);

// Recorded output needs a finish time and, for ctest, an identifiable build.
QString recordFingerprint(const QString &root, const TestResCache::ParsedTests &tests,
                          const QString &output, QStringList *changed = nullptr);

// Best effort. An unknown fingerprint keeps the run out of comparisons.
void record(const QString &root, const TestResCache::ParsedTests &tests, const QString &code,
            const QStringList &changed = {}, bool fullSuite = false);

// Safe text for history and focused-test replies.
QString replyText(const QString &value);

// Live links by project-relative file, keyed by runner:name.
QJsonObject links(const QString &root);

// Add verdicts only to matching failures in a toJsonWire envelope.
void annotate(const QString &root, const TestResCache::ParsedTests &tests,
              const QString &code, QJsonObject &envelope);

// The read-only op=flaky reply, newest observations first.
QJsonObject summary(const QString &root);

}  // namespace TestHistory

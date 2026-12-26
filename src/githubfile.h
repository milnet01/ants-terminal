#pragma once

// github_file (ANTS-5347) — one file of a GitHub repository at a tag, branch or
// commit, read through `gh` with the user's own login. Contract:
// tests/features/mcp_github_file/spec.md. Its own translation unit so a test
// links it without RemoteControl (docs/standards/mcp-tools.md § Tests).

#include <QJsonObject>
#include <QString>

namespace GithubFile {

// The whole call: the envelope, or a refusal {ok:false, code, error}. `dir` is
// where gh runs. `redactSecrets` as ReadRegion::Options has it.
QJsonObject run(const QString &dir, const QJsonObject &args, bool redactSecrets);

} // namespace GithubFile

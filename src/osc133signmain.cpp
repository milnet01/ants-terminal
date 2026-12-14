// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// ANTS-5428 — sign an OSC 133 marker without putting the key on a command
// line. `openssl dgst -hmac KEY` takes the key as an argument, where `ps`
// shows it to every local user. This reads it from stdin instead:
//
//     printf '%s' "$ANTS_OSC133_KEY" | ants-osc133-sign "$msg"
//
// and prints the hex HMAC-SHA256 of MESSAGE under the key's raw bytes, as
// TerminalGrid's verifier computes it. Given several MESSAGEs it prints one
// HMAC per line, in order, so a prompt signs its markers in one run (ANTS-7325). Whitespace at either end of the key
// is dropped, as the grid's key reader drops it (osc133keyfile.h). Contract: tests/features/osc133_sign_helper/spec.md.

#include "osc133keyfile.h"   // kOsc133MaxKeyBytes, one cap with the grid

#include <QByteArray>
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace {

int refuse(const char *why)
{
    std::fprintf(stderr, "ants-osc133-sign: %s\n", why);
    return 1;
}

int refuseKeyTooLong()
{
    std::fprintf(stderr, "ants-osc133-sign: key over %lld bytes\n",
                 static_cast<long long>(kOsc133MaxKeyBytes));
    return 1;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
        return refuse("usage: printf '%s' KEY | ants-osc133-sign MESSAGE...");

    QByteArray key;
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return refuse("cannot read the key from stdin");
        }
        if (n == 0) break;
        key.append(buf, n);
        // One byte of slack for a trailing newline, trimmed below.
        if (key.size() > kOsc133MaxKeyBytes + 1) return refuseKeyTooLong();
    }
    key = std::move(key).trimmed();   // in place: no untrimmed copy is left
    if (key.isEmpty()) return refuse("empty key");
    if (key.size() > kOsc133MaxKeyBytes) return refuseKeyTooLong();

    QMessageAuthenticationCode mac(QCryptographicHash::Sha256, key);
    key.fill('\0');
    for (int i = 1; i < argc; ++i) {
        mac.reset();   // drops the message, keeps the key
        mac.addData(argv[i], static_cast<qsizetype>(std::strlen(argv[i])));
        std::puts(mac.result().toHex().constData());
    }
    return 0;
}

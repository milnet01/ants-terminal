// ANTS-4914 — one line saying what each file is for. Contract: spec.md beside
// this file.

#include "filepurpose.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>

#include <gtest/gtest.h>

#include <string>

namespace {

std::string purpose(const char *path, const QByteArray &head) {
    return FilePurpose::fromHead(QString::fromUtf8(path), head).toStdString();
}

QString ownPurpose(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return FilePurpose::fromHead(path, f.read(FilePurpose::kHeadBytes));
}

}  // namespace

TEST(FilePurpose, Inv1TheFirstSentenceInWords) {
    EXPECT_EQ(purpose("src/a.h", "// ANTS-12 — the tab bar.\n// It has tabs.\n\n#pragma once\n"),
              "The tab bar");
    EXPECT_EQ(purpose("src/a.h", "#pragma once\n\n// The tab bar, e.g. its\n// colours. More.\n"),
              "The tab bar, e.g. its colours");
    EXPECT_EQ(purpose("a.cpp", "/* ======\n   Song player for the home page.\n   More. */\n"),
              "Song player for the home page");
    EXPECT_EQ(purpose("run.sh", "#!/bin/sh\n# run.sh (X-1) — starts it\n#\n# Usage: run\n"),
              "Starts it");
    EXPECT_EQ(purpose("a.cpp", "// doc_lint engine.\n"), "doc_lint engine") << "a name keeps its case";
    EXPECT_EQ(purpose("run.sh", "#!/bin/sh\n# run.sh — starts version 2.5 of it\nx\n"),
              "Starts version 2.5 of it");
    EXPECT_EQ(purpose("hook", "#!/usr/bin/env bash\n# Checks the commit.\n"), "Checks the commit");
    EXPECT_EQ(purpose("t.py", "#!/usr/bin/env python3\n\"\"\"Does the map load? (G-1)\n\nmore\n\"\"\"\n"),
              "Does the map load?");
    EXPECT_EQ(purpose("lib.rs", "//! The pose test.\n//!\n//! More\n"), "The pose test");
    EXPECT_EQ(purpose("foo.c", "// foo.c\n// Reads the widget.\n"), "Reads the widget");
    EXPECT_EQ(purpose("a.h", "// One line per file. codebase_index shows it.\n"), "One line per file");
    EXPECT_EQ(purpose("a.h", "// UTF-8 decoder: splits bytes.\n"), "UTF-8 decoder: splits bytes");
    EXPECT_EQ(purpose("a.h", "// SHA-256 helpers for std::string.\n"), "SHA-256 helpers for std::string");
    EXPECT_EQ(purpose("a.h", "// Parser for C#\n"), "Parser for C#");
    EXPECT_EQ(purpose("a.h", "// Reads\n// ~/.config/ants.\n"), "Reads ~/.config/ants");
    EXPECT_EQ(purpose("a.lua", "--[[\n  The tab plugin.\n]]\n"), "The tab plugin");
    EXPECT_EQ(purpose("a.cmake", "#[=====[.rst:\nFinds Lua.\n#]=====]\n"), "Finds Lua");
    EXPECT_EQ(purpose("a.html", "<html><title>The page</title>"), "The page");
    EXPECT_EQ(purpose("README.md", "```\n# Clone it\n```\n# The title\n"), "The title");
    EXPECT_EQ(purpose("README.md", "<!-- x -->\n\n# The title\n\nText.\n"), "The title");
    const QString cut = FilePurpose::fromHead(QStringLiteral("a.c"), "// " + QByteArray("word ").repeated(200));
    EXPECT_LE(cut.size(), FilePurpose::kMaxChars);
    EXPECT_TRUE(cut.endsWith(QStringLiteral("word…"))) << cut.toStdString();
}

TEST(FilePurpose, Inv2ALicenceOrAnEditorLineIsSkipped) {
    EXPECT_EQ(purpose("app/cli.h",
                      "// Copyright (c) 2026 Someone\n// SPDX-License-Identifier: MIT\n\n"
                      "/// @file cli.h\n/// @brief Reads the command\n///        line. More.\n"),
              "Reads the command line");
    EXPECT_EQ(purpose("t.py", "# SPDX-License-Identifier: MIT\n\"\"\"Times two runs.\"\"\"\n"),
              "Times two runs");
    EXPECT_EQ(purpose("a.sh", "# shellcheck shell=bash\n# The shared settings.\n"),
              "The shared settings");
    EXPECT_EQ(purpose("a.c", "/* This program is free software; you can redistribute it. */\nint x;\n"), "");
    EXPECT_EQ(purpose("t.py", "# -*- coding: utf-8 -*-\n\"\"\"Times two runs.\"\"\"\n"), "Times two runs");
    EXPECT_EQ(purpose("a.h", "/* -*- Mode: C++; tab-width: 4 -*- */\n// The tab bar.\n"), "The tab bar");
    EXPECT_EQ(purpose("a.go", "//go:build linux\n\n// Reads the pty.\n"), "Reads the pty");
    EXPECT_EQ(purpose("a.h", "// SPDX-License-Identifier: MIT\n// Reads the widget.\n"), "Reads the widget");
    EXPECT_EQ(purpose("foo.c", "/* foo.c - Reads the widget\n * Copyright (C) 2020 Foo\n */\n"), "Reads the widget");
    EXPECT_EQ(purpose("a.c",
                      "/* Copyright 2020 Foo\n *\n * Licensed under the Apache License, Version 2.0;\n"
                      " * you may not use this file otherwise.\n *\n * You should have received a copy of\n"
                      " * the licence.\n */\n\n// The counter.\n"),
              "The counter");
}

TEST(FilePurpose, Inv3CodeEndsTheSearch) {
    EXPECT_EQ(purpose("a.h", "#pragma once\n#include <x>\n// The widget.\nclass W;\n"), "");
    EXPECT_EQ(purpose("a.c", "/* x */ int y;\n// The counter.\n"), "X");
    EXPECT_EQ(purpose("a.hh", "#ifndef FOO_HH\n#define FOO_HH\n// The bar.\n"), "The bar");
    EXPECT_EQ(purpose("a.yml", "---\n# Deploys the site.\n"), "Deploys the site");
    EXPECT_EQ(purpose("a.frag", "#version 450\n// Draws the bloom pass.\n"), "Draws the bloom pass");
    EXPECT_EQ(purpose("a.json", "{\"a\": 1}\n"), "");
    EXPECT_EQ(purpose("a.cpp", ""), "");
}

TEST(FilePurpose, Inv4ASourceTakesItsHeadersLine) {
    const auto headers = [](const QString &path) {
        return path == QLatin1String("src/a.h") ? QStringLiteral("the tab bar") : QString();
    };
    const auto line = [&](const char *path, const char *own) {
        return FilePurpose::resolved(QString::fromUtf8(path), QString::fromUtf8(own), headers)
            .toStdString();
    };
    EXPECT_EQ(line("src/a.cpp", ""), "the tab bar");
    EXPECT_EQ(line("src/a.cpp", "see a.h"), "the tab bar");
    EXPECT_EQ(line("src/a.cpp", "Implementation"), "the tab bar");
    EXPECT_EQ(line("src/a.cpp", "its colours"), "its colours");
    EXPECT_EQ(line("src/a.cpp", "Draws the frame, see b.h for input"), "Draws the frame, see b.h for input");
    EXPECT_EQ(line("src/b.cpp", "see b.h"), "see b.h") << "no such header";
    EXPECT_EQ(line("src/a.py", ""), "");
}

TEST(FilePurpose, Inv5EverySourceFileHasALine) {
    const QDir src(QStringLiteral(ANTS_SOURCE_DIR "/src"));
    QDirIterator it(src.path(), {QStringLiteral("*.h"), QStringLiteral("*.cpp")}, QDir::Files,
                    QDirIterator::Subdirectories);
    int files = 0;
    std::string missing;
    while (it.hasNext()) {
        const QString path = it.next();
        ++files;
        if (FilePurpose::resolved(path, ownPurpose(path), ownPurpose).isEmpty())
            missing += "\n  src/" + src.relativeFilePath(path).toStdString();
    }
    EXPECT_GT(files, 100);
    EXPECT_EQ(missing, "") << "start each file with a comment that says what it is for";
}

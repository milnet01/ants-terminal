// Feature-conformance test for spec.md — enforces that every
// QImage::loadFromData() call on untrusted inline image bytes in
// terminalgrid.cpp, terminalgrid_images.cpp and inlineimagedecode.cpp is
// gated by a QImageReader-based dimension peek.
//
// Static inspection rather than runtime fuzz: a live image-bomb test
// would either succeed (no regression signal) or hang the test
// process (no signal either), both unsuitable for CI. The regression
// class we guard against is "future edit drops the peek" — perfectly
// suited to grep.
//
// Exit 0 = all invariants hold. Non-zero = regression.

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_TERMINALGRID_CPP_PATH
#error "SRC_TERMINALGRID_CPP_PATH must be baked at compile time"
#endif
#ifndef SRC_TERMINALGRID_IMAGES_CPP_PATH
#error "SRC_TERMINALGRID_IMAGES_CPP_PATH must be baked at compile time"
#endif
#ifndef SRC_TERMINALGRID_HEADER
#error "SRC_TERMINALGRID_HEADER must be baked at compile time"
#endif
#ifndef SRC_INLINEIMAGEDECODE_PATH
#error "SRC_INLINEIMAGEDECODE_PATH must be baked at compile time"
#endif
#include <utility>

namespace {

std::vector<std::string> readLines(const char *path) {
    std::ifstream f(path);
    std::vector<std::string> out;
    std::string line;
    while (std::getline(f, line)) out.push_back(line);
    return out;
}

bool linePrecedingContainsQImageReader(const std::vector<std::string> &lines,
                                       size_t idx, size_t window) {
    size_t start = (idx > window) ? idx - window : 0;
    for (size_t i = start; i < idx; ++i) {
        // A mention in a comment is not a peek.
        const size_t first = lines[i].find_first_not_of(" \t");
        if (first != std::string::npos && lines[i][first] == '*') continue;
        if (ants_test::stripComments(lines[i]).find("QImageReader") != std::string::npos)
            return true;
    }
    return false;
}

int fail(const char *label, const std::string &detail) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << detail;
    return 1;
}

}  // namespace

static int runMain() {
    const auto lines = readLines(SRC_TERMINALGRID_CPP_PATH);
    if (lines.empty())
        fail("setup",
                    std::string("could not read ") + SRC_TERMINALGRID_CPP_PATH);
    // ANTS-1061 — the decode moved into a helper the grid and VtStream's
    // parse worker share, so its calls are checked too.
    const auto helperLines = readLines(SRC_INLINEIMAGEDECODE_PATH);
    if (helperLines.empty())
        fail("setup",
                    std::string("could not read ") + SRC_INLINEIMAGEDECODE_PATH);
    // ANTS-7407 — the grid's picture decoders have their own file.
    const auto imagesLines = readLines(SRC_TERMINALGRID_IMAGES_CPP_PATH);
    if (imagesLines.empty())
        fail("setup",
                    std::string("could not read ") + SRC_TERMINALGRID_IMAGES_CPP_PATH);

    int loadCalls = 0;
    const std::pair<const char *, const std::vector<std::string> *> files[] = {
        {SRC_TERMINALGRID_CPP_PATH, &lines},
        {SRC_INLINEIMAGEDECODE_PATH, &helperLines},
        {SRC_TERMINALGRID_IMAGES_CPP_PATH, &imagesLines},
    };
    for (const auto &[path, fileLines] : files) {
        for (size_t i = 0; i < fileLines->size(); ++i) {
            const std::string &l = (*fileLines)[i];
            if (l.find(".loadFromData(") == std::string::npos) continue;
            // Skip comment-only lines (e.g. doc comments that mention the API).
            size_t firstNonSpace = l.find_first_not_of(" \t");
            if (firstNonSpace != std::string::npos
                && l.compare(firstNonSpace, 2, "//") == 0) continue;

            ++loadCalls;
            bool hasMarker = l.find("// image-peek-ok") != std::string::npos;
            bool hasPeek = linePrecedingContainsQImageReader(*fileLines, i, 10);
            if (!hasMarker && !hasPeek) {
                // Non-aborting so a second unguarded call site is also reported
                // in one run (ANTS-1467/2065 — loop-internal abort removal).
                ADD_FAILURE_AT(__FILE__, __LINE__)
                    << "[I1] loadFromData call at " << path
                    << ":" << (i + 1) << " has no QImageReader peek in the "
                       "preceding 10 lines and no // image-peek-ok marker. line: "
                    << l;
            }
        }
    }

    if (loadCalls == 0)
        fail("I1 coverage",
                    "expected at least one loadFromData call in terminalgrid.cpp, "
                    "terminalgrid_images.cpp or inlineimagedecode.cpp (0 found — test invariant is "
                    "meaningless without a guarded call site; did the "
                    "image-decode paths move?)");

    // I2 — MAX_IMAGE_DIM must be defined (header) and used (implementation).
    // Definition lives in terminalgrid.h as a static constexpr class member;
    // usages live in terminalgrid.cpp and terminalgrid_images.cpp around
    // every decode allocation path.
    const auto headerLines = readLines(SRC_TERMINALGRID_HEADER);
    bool dimDefined = false;
    for (const auto &l : headerLines) {
        if (l.find("MAX_IMAGE_DIM") == std::string::npos) continue;
        if (l.find("constexpr") != std::string::npos
            || l.find("const ") != std::string::npos
            || l.find("#define") != std::string::npos) {
            dimDefined = true;
            break;
        }
    }
    bool dimUsed = false;
    for (const auto *fileLines : {&lines, &imagesLines})
        for (const auto &l : *fileLines)
            if (l.find("MAX_IMAGE_DIM") != std::string::npos) dimUsed = true;
    if (!dimDefined)
        fail("I2", "MAX_IMAGE_DIM constant not defined in terminalgrid.h");
    if (!dimUsed)
        fail("I2", "MAX_IMAGE_DIM defined but never referenced in terminalgrid.cpp "
                    "or terminalgrid_images.cpp");

    std::printf("image_bomb_png_header_peek: %d loadFromData call%s guarded; "
                "MAX_IMAGE_DIM defined and used\n",
                loadCalls, loadCalls == 1 ? "" : "s");
    return 0;
}

TEST(ImageBombPngHeaderPeek, Main) {
    ASSERT_EQ(0, runMain());
}

// Feature-conformance test for ANTS-6905 — Utf16Cut. See spec.md.

#include <gtest/gtest.h>
#include <QString>

#include "utf8cut.h"

namespace {
// "ab" + U+1F600 (a surrogate pair at units 2 and 3) + "cd".
const QString kText = QStringLiteral("ab") + QString::fromUcs4(U"\U0001F600")
                    + QStringLiteral("cd");
}  // namespace

// INV-1 — a cut inside the pair drops its high half; a cut beside it keeps
// the whole pair or none of it.
TEST(Utf16Cut, PrefixNeverEndsOnAHighSurrogate) {
    ASSERT_TRUE(kText.at(2).isHighSurrogate());
    EXPECT_EQ(Utf16Cut::prefixLength(kText, 3), 2);
    EXPECT_EQ(Utf16Cut::prefix(kText, 3), QStringLiteral("ab"));
    EXPECT_EQ(Utf16Cut::prefix(kText, 2), QStringLiteral("ab"));
    EXPECT_EQ(Utf16Cut::prefix(kText, 4), kText.left(4));
}

// INV-2 — a cut that would start on the low half starts after it.
TEST(Utf16Cut, SuffixNeverStartsOnALowSurrogate) {
    ASSERT_TRUE(kText.at(3).isLowSurrogate());
    EXPECT_EQ(Utf16Cut::suffix(kText, 3), QStringLiteral("cd"));
    EXPECT_EQ(Utf16Cut::suffix(kText, 4), kText.right(4));
    EXPECT_EQ(Utf16Cut::suffix(kText, 2), QStringLiteral("cd"));
}

// INV-3 — budgets at or past the length keep everything; 0 or less, nothing.
TEST(Utf16Cut, BudgetEdges) {
    EXPECT_EQ(Utf16Cut::prefix(kText, kText.size()), kText);
    EXPECT_EQ(Utf16Cut::prefix(kText, kText.size() + 5), kText);
    EXPECT_EQ(Utf16Cut::suffix(kText, kText.size() + 5), kText);
    EXPECT_TRUE(Utf16Cut::prefix(kText, 0).isEmpty());
    EXPECT_TRUE(Utf16Cut::prefix(kText, -1).isEmpty());
    EXPECT_TRUE(Utf16Cut::suffix(kText, -1).isEmpty());
    EXPECT_EQ(Utf16Cut::prefixLength(QString(), 4), 0);
}

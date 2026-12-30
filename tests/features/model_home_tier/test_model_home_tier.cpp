// Feature-conformance test for ANTS-1974 — user-selectable home/baseline tier.
// See tests/features/model_home_tier/spec.md and docs/specs/ANTS-1974-user-selectable-home-baseline-model.md.
//
// tierForScore() is a free function; score() is exercised only against a
// non-existent path (absent transcript ⇒ home tier). The setting runs against a
// real Config in a scratch folder.

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include "config.h"
#include "modelrecommender.h"
#include "../../_support/xdg_guard.h"

using ModelRecommender::Tier;
using ModelRecommender::tierForScore;

// INV-1 — home=Sonnet reproduces the pre-1974 mapping exactly.
TEST(ModelHomeTier, Inv1SonnetHomeReproducesLegacy) {
    // up
    EXPECT_EQ(tierForScore(2,  false, Tier::Sonnet), Tier::Opus);
    EXPECT_EQ(tierForScore(5,  true,  Tier::Sonnet), Tier::Opus);
    // neutral
    EXPECT_EQ(tierForScore(1,  false, Tier::Sonnet), Tier::Sonnet);
    EXPECT_EQ(tierForScore(0,  false, Tier::Sonnet), Tier::Sonnet);
    EXPECT_EQ(tierForScore(-1, false, Tier::Sonnet), Tier::Sonnet);
    // down — both mechanical values collapse to Haiku at a Sonnet home
    EXPECT_EQ(tierForScore(-2, false, Tier::Sonnet), Tier::Haiku);
    EXPECT_EQ(tierForScore(-2, true,  Tier::Sonnet), Tier::Haiku);
    EXPECT_EQ(tierForScore(-9, true,  Tier::Sonnet), Tier::Haiku);
}

// INV-2 — neutral band returns exactly home, every home.
TEST(ModelHomeTier, Inv2NeutralReturnsHome) {
    for (Tier home : {Tier::Haiku, Tier::Sonnet, Tier::Opus}) {
        EXPECT_EQ(tierForScore(0,  false, home), home);
        EXPECT_EQ(tierForScore(1,  true,  home), home);
        EXPECT_EQ(tierForScore(-1, false, home), home);
    }
}

// INV-3 — up arm never exceeds Opus.
TEST(ModelHomeTier, Inv3UpClampsAtOpus) {
    EXPECT_EQ(tierForScore(2, false, Tier::Opus), Tier::Opus);
    EXPECT_EQ(tierForScore(9, true,  Tier::Opus), Tier::Opus);
    EXPECT_EQ(tierForScore(2, false, Tier::Sonnet), Tier::Opus);  // sonnet+1
}

// INV-4 — down arms never go below Haiku.
TEST(ModelHomeTier, Inv4DownClampsAtHaiku) {
    EXPECT_EQ(tierForScore(-2, false, Tier::Haiku), Tier::Haiku);
    EXPECT_EQ(tierForScore(-2, true,  Tier::Haiku), Tier::Haiku);
    EXPECT_EQ(tierForScore(-9, true,  Tier::Haiku), Tier::Haiku);
}

// INV-5 — home=Opus: mild-down→Sonnet, strong-down(mechanical)→Haiku.
TEST(ModelHomeTier, Inv5OpusHomeDowngradePath) {
    EXPECT_EQ(tierForScore(-2, false, Tier::Opus), Tier::Sonnet);  // mild
    EXPECT_EQ(tierForScore(-3, false, Tier::Opus), Tier::Sonnet);
    EXPECT_EQ(tierForScore(-2, true,  Tier::Opus), Tier::Haiku);   // strong
    // up + neutral from Opus home
    EXPECT_EQ(tierForScore(2,  false, Tier::Opus), Tier::Opus);
    EXPECT_EQ(tierForScore(0,  false, Tier::Opus), Tier::Opus);
}

// INV-8 — score() on an absent transcript returns the home tier; default arg
// is Sonnet (back-compat). Distinct home tiers give distinct results for the
// same (non-existent) path — the home flows through, not a hardcoded default.
TEST(ModelHomeTier, Inv8AbsentTranscriptReturnsHome) {
    const QString missing = QStringLiteral("/nonexistent/ants-1974-no-such-transcript.jsonl");
    EXPECT_EQ(ModelRecommender::score(missing).tier, Tier::Sonnet);          // default arg
    EXPECT_EQ(ModelRecommender::score(missing, Tier::Opus).tier, Tier::Opus);
    EXPECT_EQ(ModelRecommender::score(missing, Tier::Haiku).tier, Tier::Haiku);
}

// INV-9 — the setting's default and its normalising setter.
TEST(ModelHomeTier, Inv9SettingDefaultsToSonnetAndNormalises) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());

    { Config c; EXPECT_EQ(c.claudeAutoModelHomeTier(), QStringLiteral("sonnet")); }
    { Config c; c.setClaudeAutoModelHomeTier(QStringLiteral("opus")); }
    { Config c; EXPECT_EQ(c.claudeAutoModelHomeTier(), QStringLiteral("opus")); }
    { Config c; c.setClaudeAutoModelHomeTier(QStringLiteral("fable")); }
    { Config c; EXPECT_EQ(c.claudeAutoModelHomeTier(), QStringLiteral("sonnet")); }
}

// INV-10 — a config.json from a version that switched models by itself.
TEST(ModelHomeTier, Inv10OldSwitcherKeysLoadAndSurviveASave) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    const QJsonObject old{
        {QStringLiteral("claude.auto_model_switch"), true},
        {QStringLiteral("claude.auto_model_home_tier"), QStringLiteral("opus")},
        {QStringLiteral("claude.auto_model_floor"), QStringLiteral("sonnet")},
        {QStringLiteral("claude.auto_model_min_dwell_sec"), 120},
        {QStringLiteral("claude.auto_model_idle_ceiling_sec"), 60},
        {QStringLiteral("claude.auto_model_composer_stale_ms"), 1000},
        {QStringLiteral("claude.auto_model_debug"), true},
        {QStringLiteral("claude.auto_model_nudge_shown"), true},
        {QStringLiteral("claude.auto_model_toast_enabled"), false},
        {QStringLiteral("claude.auto_model_chip_pulse_enabled"), false},
        {QStringLiteral("claude.auto_model_undo_enabled"), false},
        {QStringLiteral("claude.auto_model_confirm_user_switch"), false},
        {QStringLiteral("claude.auto_model_switch_continuation_prompt"), QStringLiteral("go on")},
    };
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("ants-terminal"))));
    QFile f(tmp.filePath(QStringLiteral("ants-terminal/config.json")));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(old).toJson());
    f.close();

    {
        Config c;
        EXPECT_FALSE(c.loadFailed());
        EXPECT_EQ(c.claudeAutoModelHomeTier(), QStringLiteral("opus"));
        c.setClaudeModelSuggestionChipEnabled(false);   // saves
    }
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_FALSE(saved.value(QStringLiteral("claude.model_suggestion_chip_enabled"))
                     .toBool(true)) << "the save did not reach the file";
    for (auto it = old.begin(); it != old.end(); ++it)
        EXPECT_EQ(saved.value(it.key()), it.value()) << qPrintable(it.key());
}

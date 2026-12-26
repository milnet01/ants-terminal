// ANTS-5532 — CI keeps one compile cache per job, and never deletes the only
// one. See spec.md: every push saved a new per-SHA entry, the repository
// passed GitHub's 10 GB limit, and eviction took the nightly ASan cache.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

#include <algorithm>
#include <regex>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include "../../_support/testfiles.h"

#ifndef SRC_CI_WORKFLOW_PATH
#error "SRC_CI_WORKFLOW_PATH compile definition required"
#endif
#ifndef SRC_CI_PRUNE_SCRIPT_PATH
#error "SRC_CI_PRUNE_SCRIPT_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// Each top-level job's text, heading to next heading. Slicing, as in
// ci_asan_budget: a rename defeats it loudly rather than passing silently.
std::vector<std::string> jobBlocks(const std::string &wf) {
    std::vector<std::string> out;
    const std::size_t jobs = wf.find("\njobs:\n");
    if (jobs == std::string::npos) return out;
    const std::regex head(R"(\n  [a-z0-9-]+:\n)");
    std::vector<std::size_t> starts;
    for (auto it = std::sregex_iterator(wf.begin() + static_cast<long>(jobs),
                                        wf.end(), head);
         it != std::sregex_iterator(); ++it)
        starts.push_back(jobs + static_cast<std::size_t>(it->position(0)));
    for (std::size_t i = 0; i < starts.size(); ++i) {
        const std::size_t end = i + 1 < starts.size() ? starts[i + 1] : wf.size();
        out.push_back(wf.substr(starts[i], end - starts[i]));
    }
    return out;
}

// The `- name:` step block starting at or after `from`.
std::string stepAt(const std::string &job, std::size_t at) {
    const std::size_t begin = job.rfind("\n      - name:", at);
    const std::size_t end = job.find("\n      - name:", at);
    if (begin == std::string::npos) return {};
    return job.substr(begin, end == std::string::npos ? std::string::npos
                                                      : end - begin);
}

struct PruneRun {
    int exitCode = -1;
    std::string out;
    std::string deletes;
};

// Runs the prune script with a fake `gh` first on PATH. The fake prints
// `listing` for the list call and appends each DELETE path to a log.
// `fail` is "list", "delete" or empty.
PruneRun runPrune(const std::string &listing, const std::string &keep,
             const std::string &fail = {}) {
    PruneRun r;
    QTemporaryDir dir;
    if (!dir.isValid()) return r;
    const QString log = dir.filePath(QStringLiteral("deletes.log"));
    QFile fake(dir.filePath(QStringLiteral("gh")));
    if (!fake.open(QIODevice::WriteOnly)) return r;
    fake.write(
        "#!/usr/bin/env bash\n"
        "if [[ \" $* \" == *\" DELETE \"* ]]; then\n"
        "  [[ $FAKE_FAIL == delete ]] && exit 1\n"
        "  echo \"${@: -1}\" >> \"$FAKE_LOG\"; exit 0\n"
        "fi\n"
        "[[ $FAKE_FAIL == list ]] && exit 1\n"
        "printf '%s' \"$FAKE_LIST\"\n");
    fake.close();
    fake.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"),
               dir.path() + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
    env.insert(QStringLiteral("GITHUB_REPOSITORY"), QStringLiteral("o/r"));
    env.insert(QStringLiteral("GITHUB_REF"), QStringLiteral("refs/heads/main"));
    env.insert(QStringLiteral("FAKE_LIST"), QString::fromStdString(listing));
    env.insert(QStringLiteral("FAKE_LOG"), log);
    env.insert(QStringLiteral("FAKE_FAIL"), QString::fromStdString(fail));

    QProcess p;
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(QStringLiteral("bash"),
            {QString::fromUtf8(SRC_CI_PRUNE_SCRIPT_PATH),
             QStringLiteral("P-"), QString::fromStdString(keep)});
    if (!p.waitForFinished(20000)) { p.kill(); return r; }
    r.exitCode = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -2;
    r.out = p.readAll().toStdString();
    r.deletes = ants_test::slurpFile(log.toStdString());
    return r;
}

// The local cache action's file, beside ci.yml's workflows/ folder.
std::string cacheActionText() {
    std::string path = SRC_CI_WORKFLOW_PATH;
    const std::size_t at = path.rfind("workflows/");
    if (at == std::string::npos) return {};
    return ants_test::slurpFile(path.substr(0, at) + "actions/ci-cache/action.yml");
}

// The `- name:` step block of the action (steps indented four spaces) holding
// `needle`.
std::string actionStepWith(const std::string &action, const std::string &needle) {
    const std::size_t at = action.find(needle);
    if (at == std::string::npos) return {};
    const std::size_t begin = action.rfind("\n    - name:", at);
    const std::size_t end = action.find("\n    - name:", at);
    if (begin == std::string::npos) return {};
    return action.substr(begin, end == std::string::npos ? std::string::npos
                                                         : end - begin);
}

}  // namespace

// INV-1 — every cache save is followed by a prune of the same prefix, in a
// job that grants actions: write. The save and the prune live in one local
// action (ANTS-7997), so the action must hold both and every save call must
// go through it.
TEST(CiCachePrune, Inv1EverySaveIsFollowedByAPrune) {
    const std::string wf = ants_test::slurpFile(SRC_CI_WORKFLOW_PATH);
    ASSERT_FALSE(wf.empty()) << SRC_CI_WORKFLOW_PATH;
    const std::string action = cacheActionText();
    ASSERT_FALSE(action.empty()) << ".github/actions/ci-cache/action.yml not found";

    const std::string key = "${{ inputs.prefix }}${{ github.sha }}";
    const std::string save = actionStepWith(action, "actions/cache/save@");
    ASSERT_FALSE(save.empty()) << "the action never saves";
    EXPECT_TRUE(ants_test::contains(save, "key: " + key)) << "save key not per-SHA:\n" << save;
    EXPECT_TRUE(ants_test::contains(save, "if: always()")) << save;

    const std::string prune = actionStepWith(action, "tools/ci-prune-caches.sh");
    ASSERT_FALSE(prune.empty())
        << "no prune in the action\n  Each push saves a new per-SHA entry and keys "
           "cannot be overwritten, so without a prune the job's entries pile up "
           "until GitHub evicts another job's cache (ANTS-5532).";
    EXPECT_TRUE(ants_test::contains(prune, "CACHE_KEY: " + key))
        << "the prune keeps a different key than the save:\n" << prune;
    EXPECT_TRUE(ants_test::contains(prune, "CACHE_PREFIX: ${{ inputs.prefix }}\n"))
        << "the prune names a different prefix than the save:\n" << prune;
    EXPECT_TRUE(ants_test::contains(prune, "if: always()"))
        << "the prune is skipped on a failed build, though the save runs:\n" << prune;
    EXPECT_TRUE(ants_test::contains(prune, "inputs.mode == 'save'")) << prune;
    EXPECT_TRUE(ants_test::contains(save, "inputs.mode == 'save'")) << save;

    int saves = 0;
    std::vector<std::string> prefixes;
    for (const std::string &job : jobBlocks(wf)) {
        EXPECT_FALSE(ants_test::contains(job, "actions/cache")) << "a job keeps a cache step of its own:\n" << job;
        for (std::size_t at = job.find("uses: ./.github/actions/ci-cache");
             at != std::string::npos;
             at = job.find("uses: ./.github/actions/ci-cache", at + 1)) {
            const std::string step = stepAt(job, at);
            if (!ants_test::contains(step, "mode: save")) continue;
            ++saves;
            std::smatch m;
            ASSERT_TRUE(std::regex_search(step, m, std::regex(R"(prefix:\s*(\S[^\n]*))")))
                << "a cache save with no prefix:\n" << step;
            prefixes.push_back(m[1].str());
            EXPECT_TRUE(ants_test::contains(step, "if: always()"))
                << "the save call is skipped on a failed build:\n" << step;
            EXPECT_TRUE(ants_test::contains(job, "actions: write"))
                << "the job saving " << m[1].str() << " cannot delete caches without "
                   "`actions: write`";
        }
    }
    EXPECT_GE(saves, 4) << "fewer cache saves than build-test, build-asan, "
                           "qt62-baseline and cppcheck carry";
    std::sort(prefixes.begin(), prefixes.end());
    EXPECT_EQ(std::adjacent_find(prefixes.begin(), prefixes.end()), prefixes.end())
        << "two jobs share a key prefix, so they overwrite each other's cache";
}

// INV-2 — a kept key missing from the listing (a failed save) deletes nothing.
TEST(CiCachePrune, Inv2NeverDeletesTheOnlyCache) {
    const PruneRun r = runPrune("1 2026-01-01T00:00:00Z P-a\n2 2026-01-02T00:00:00Z P-b\n", "P-c");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_TRUE(r.deletes.empty())
        << "deleted with the kept key unsaved:\n" << r.deletes;
    EXPECT_TRUE(ants_test::contains(r.out, "deleting nothing")) << r.out;
}

// INV-3 — with the kept key present, every other entry is deleted by id.
TEST(CiCachePrune, Inv3DeletesEveryOtherEntry) {
    const PruneRun r = runPrune("1 2026-01-01T00:00:00Z P-a\n2 2026-01-02T00:00:00Z P-b\n"
                                "3 2026-01-03T00:00:00Z P-c\n", "P-c");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_EQ(r.deletes,
              "repos/o/r/actions/caches/1\nrepos/o/r/actions/caches/2\n")
        << r.out;
}

// INV-3 (ANTS-8094) — an entry saved after the kept one is a later push's, whose
// run finished first; it stays.
TEST(CiCachePrune, Ants8094NewerEntryStays) {
    const PruneRun r = runPrune("1 2026-01-01T00:00:00Z P-a\n2 2026-01-02T00:00:00Z P-c\n"
                                "3 2026-01-02T00:00:01Z P-later\n", "P-c");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_EQ(r.deletes, "repos/o/r/actions/caches/1\n") << r.out;
}

// ANTS-6753 — the kept key is found in a listing longer than a pipe holds.
// With the key first, `grep -q` quits at once and the writer feeding it dies
// of SIGPIPE; under pipefail that read as "not saved". Deletes fail here so
// the run stops at the first one instead of making thousands.
TEST(CiCachePrune, Ants6753KeptKeyFoundInALongListing) {
    std::string listing = "1 2026-01-03T00:00:00Z P-c\n";
    for (int i = 2; listing.size() < std::size_t{100} * 1024; ++i)
        listing += std::to_string(i) + " 2026-01-01T00:00:00Z P-entry-" + std::to_string(i) + "\n";
    const PruneRun r = runPrune(listing, "P-c", "delete");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_FALSE(ants_test::contains(r.out, "deleting nothing")) << r.out;
    EXPECT_TRUE(ants_test::contains(r.out, "could not delete")) << r.out;
}

// INV-4 — a listing or delete failure warns and exits 0.
TEST(CiCachePrune, Inv4FailureWarnsAndDoesNotFail) {
    for (const char *fail : {"list", "delete"}) {
        const PruneRun r = runPrune("1 2026-01-01T00:00:00Z P-a\n2 2026-01-02T00:00:00Z P-c\n", "P-c", fail);
        EXPECT_EQ(r.exitCode, 0) << fail << ": " << r.out;
        EXPECT_TRUE(ants_test::contains(r.out, "::warning::")) << fail << ": " << r.out;
    }
}

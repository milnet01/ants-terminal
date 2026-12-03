// ANTS-7052 — wall time of quotation_check's nearest-occurrence walk
// (ANTS-5732, stopped early since ANTS-6989) on a subject at the verb's
// 16 MiB cap.
//
// The walk is file-local to quotationcheckverb.cpp, so this times the verb's
// seam, QuotationCheck::run, three ways over one subject that holds the
// quotation on every line. Each call carries kItems identical items; run()
// reads and normalises the subject once per call, so the walk runs kItems
// times per read:
//   no_line — the items cite no line: read, normalise and find, no walk.
//   near    — cited at line 1: each walk stops at the first occurrence.
//   far     — cited past the last line with tolerance 0: each walk visits
//             every occurrence, and the reply names the last line.
// (far - no_line) / kItems is one walk's cost. A single walk is about 1% of
// one read, so timing it beside one read would measure the read's noise.
//
// Every far finding must be hit_displaced at the subject's last line, or the
// benchmark exits 2: a walk that stopped early would time a no-op.
//
// ANTS_PERF_ITERATIONS sets the repeat count (default 3).

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdio>

#include "perf_env.h"
#include "perf_metric.h"
#include "quotationcheckverb.h"

namespace {

const QByteArray kLine("walk_ants7052 sits on every line of this subject, padded\n");
constexpr int kItems = 100;

QJsonObject argsCiting(int line) {
    QJsonObject item{{QStringLiteral("path"), QStringLiteral("subject.txt")},
                     {QStringLiteral("text"), QStringLiteral("walk_ants7052")}};
    if (line > 0) item[QStringLiteral("line")] = line;
    QJsonArray items;
    for (int i = 0; i < kItems; ++i) items.append(item);
    return QJsonObject{{QStringLiteral("items"), items},
                       {QStringLiteral("tolerance"), 0}};
}

template <typename F>
double timeMs(int iterations, F &&f) {
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < iterations; ++i) f();
    return double(t.nsecsElapsed()) / 1e6 / iterations;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const int iterations = AntsPerf::envPositiveInt("ANTS_PERF_ITERATIONS", 3);

    QTemporaryDir dir;
    if (!dir.isValid()) {
        std::fprintf(stderr, "bench_quotation_walk: no temp dir\n");
        return 1;
    }
    const int lines = int(QuotationCheck::kMaxSubjectBytes / kLine.size());
    QByteArray body;
    body.reserve(qsizetype(lines) * kLine.size());
    for (int i = 0; i < lines; ++i) body.append(kLine);
    QFile f(dir.filePath(QStringLiteral("subject.txt")));
    if (!f.open(QIODevice::WriteOnly) || f.write(body) != body.size()) {
        std::fprintf(stderr, "bench_quotation_walk: cannot write the subject\n");
        return 1;
    }
    f.close();
    std::printf("bench_quotation_walk: %lld-byte subject, %d lines, %d items a call, "
                "%d iterations\n", (long long)body.size(), lines, kItems, iterations);

    const QString root = dir.path();
    const QJsonObject farArgs = argsCiting(lines + 1000);
    const QJsonObject far = QuotationCheck::run(root, farArgs);
    const QJsonArray findings = far.value(QStringLiteral("findings")).toArray();
    bool walked = findings.size() == kItems;
    for (const QJsonValue &v : findings)
        walked = walked
            && v.toObject().value(QStringLiteral("kind")).toString() == QLatin1String("hit_displaced")
            && v.toObject().value(QStringLiteral("line")).toInt() == lines;
    if (!walked) {
        std::fprintf(stderr, "bench_quotation_walk: the far walk did not reach line %d: %s\n",
                     lines, QJsonDocument(far).toJson(QJsonDocument::Compact).constData());
        return 2;
    }

    const QJsonObject noLineArgs = argsCiting(0);
    const QJsonObject nearArgs = argsCiting(1);
    const double noLineMs = timeMs(iterations, [&] { (void)QuotationCheck::run(root, noLineArgs); });
    const double nearMs = timeMs(iterations, [&] { (void)QuotationCheck::run(root, nearArgs); });
    const double farMs = timeMs(iterations, [&] { (void)QuotationCheck::run(root, farArgs); });

    std::printf("case,ms\n");
    std::printf("no_line,%.4f\n", noLineMs);
    std::printf("near,%.4f\n", nearMs);
    std::printf("far,%.4f\n", farMs);
    const double walkMs = (farMs - noLineMs) / kItems;
    std::printf("one walk ((far - no_line) / items),%.4f\n", walkMs);

    AntsPerf::reportLowerBetter("quotation.check.no_line_ms", noLineMs, "ms");
    AntsPerf::reportLowerBetter("quotation.check.near_ms", nearMs, "ms");
    AntsPerf::reportLowerBetter("quotation.check.far_ms", farMs, "ms");
    AntsPerf::reportLowerBetter("quotation.walk.full_ms", walkMs, "ms");
    return 0;
}

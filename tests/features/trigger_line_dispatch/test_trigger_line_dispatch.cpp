// Feature-conformance test for spec.md (ANTS-2119 terminalwidget M1).
//
// A non-instant dispatch trigger must fire once per completed line, not once
// per raw batch. Feeding lines through grid()->processAction fires the widget's
// line-completion callback (onGridLineCompleted) — the path the fix routes
// non-instant dispatch triggers through.

#include <gtest/gtest.h>
#include "terminalwidget.h"
#include "vtparser.h"
#include "vtstream.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMetaObject>
#include <QSignalSpy>
#include <cstring>
#include <memory>

namespace {

QJsonArray oneRule(const char *pattern, const char *actionType,
                   const char *actionValue, bool instant) {
    QJsonObject o;
    o["pattern"]      = QString::fromUtf8(pattern);
    o["action_type"]  = QString::fromUtf8(actionType);
    o["action_value"] = QString::fromUtf8(actionValue);
    o["instant"]      = instant;
    QJsonArray a;
    a.append(o);
    return a;
}

// Output as the widget receives it: one parsed batch through onVtBatch,
// which is where instant rules run.
void feedBatch(TerminalWidget &w, const char *s) {
    auto batch = std::make_shared<VtBatch>();
    VtParser parser([&batch](const VtAction &a) { batch->actions.push_back(a); });
    parser.feed(s, static_cast<int>(std::strlen(s)));
    batch->rawBytes = QByteArray(s);
    VtBatchPtr shipped = batch;
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "onVtBatch", Qt::DirectConnection,
                                          Q_ARG(VtBatchPtr, shipped)));
}

void feed(TerminalWidget &w, const char *s) {
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    parser.feed(s, static_cast<int>(std::strlen(s)));
}

}  // namespace

// INV-1 — a non-instant dispatch rule fires once per completed line.
TEST(TriggerLineDispatch, Inv1FiresPerCompletedLine) {
    TerminalWidget w;
    w.setTriggerRules(oneRule("error", "notify", "beep", /*instant=*/false));

    QSignalSpy spy(&w, &TerminalWidget::triggerFired);
    // Two matching lines + a non-matching one, each newline-terminated so the
    // grid completes them. The newlines land wherever they fall — the per-line
    // callback doesn't depend on batch boundaries.
    feedBatch(w, "error one\nok two\nerror three\n");

    EXPECT_EQ(spy.count(), 2)
        << "a non-instant dispatch trigger must fire once per matching "
           "completed line (two matches → two fires), not once per batch";
}

// INV-2 — the emitted signal carries the rule's pattern/type/value.
TEST(TriggerLineDispatch, Inv2SignalPayload) {
    TerminalWidget w;
    w.setTriggerRules(oneRule("build (failed)", "command", "rebuild.sh",
                              /*instant=*/false));

    QSignalSpy spy(&w, &TerminalWidget::triggerFired);
    feed(w, "build failed\n");

    ASSERT_EQ(spy.count(), 1);
    const QList<QVariant> &args = spy.at(0);
    EXPECT_EQ(args.at(0).toString(), QStringLiteral("build (failed)"));
    EXPECT_EQ(args.at(1).toString(), QStringLiteral("command"));
    EXPECT_EQ(args.at(2).toString(), QStringLiteral("rebuild.sh"));

    // A run_script rule carries the matched text instead.
    w.setTriggerRules(oneRule("deploy \\w+", "run_script", "myaction",
                              /*instant=*/false));
    QSignalSpy script(&w, &TerminalWidget::triggerRunScript);
    feed(w, "now deploy prod\n");
    ASSERT_EQ(script.count(), 1);
    EXPECT_EQ(script.at(0).at(0).toString(), QStringLiteral("myaction"));
    EXPECT_EQ(script.at(0).at(1).toString(), QStringLiteral("deploy prod"));
    EXPECT_EQ(spy.count(), 1) << "run_script must not also emit triggerFired";
}

// INV-3 — a non-matching line emits nothing.
TEST(TriggerLineDispatch, Inv3NoMatchNoFire) {
    TerminalWidget w;
    w.setTriggerRules(oneRule("PANIC", "notify", "x", /*instant=*/false));

    QSignalSpy spy(&w, &TerminalWidget::triggerFired);
    feed(w, "all good here\nstill fine\n");

    EXPECT_EQ(spy.count(), 0);
}

// INV-4 (ANTS-7330) — an instant dispatch rule fires mid-line, and replacing
// the rules with non-instant ones stops it: the batch path checks only while
// an instant dispatch rule is installed.
TEST(TriggerLineDispatch, Inv4InstantRuleFollowsTheRuleSet) {
    TerminalWidget w;
    QSignalSpy spy(&w, &TerminalWidget::triggerFired);

    w.setTriggerRules(oneRule("Password:", "notify", "x", /*instant=*/true));
    feedBatch(w, "Password: ");
    EXPECT_EQ(spy.count(), 1) << "an instant rule must fire before the line ends";

    w.setTriggerRules(oneRule("Password:", "notify", "x", /*instant=*/false));
    feedBatch(w, "Password: ");   // the line still has no end
    EXPECT_EQ(spy.count(), 1) << "a non-instant rule fired on an unfinished line";
}

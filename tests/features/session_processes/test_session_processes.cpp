// ANTS-5172 — processes: what a session left running, its ports and jobs, and
// stopping a tree. Contract: tests/features/session_processes/spec.md.

#include "claudeintegration.h"
#include "sessionprocesses.h"

#include "../../_support/testfiles.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>

#include <filesystem>
#include <unistd.h>

namespace {

using sessionprocs::serve;

const QString kRoot = QStringLiteral("/work/project");

struct Fake {
    int pid, ppid;
    QByteArray command;            // arguments split by spaces
    QByteArray environment = {};   // variables split by spaces
    int start = 1000;
    QByteArray exe = "/usr/bin/x";
    char state = 'S';
    int tty = 0;
};

// A made-up /proc: init, an Ants terminal with two tabs, a Claude in the
// first, and what that Claude started.
class ProcessesFake : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(proc.isValid() && jobDir.isValid());
        ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("uptime")), "100.00 50.00\n"));
        add({1, 0, "init"});
        add({10, 1, "ants-terminal", {}, 100, "/opt/ants-terminal (deleted)"});
        add({20, 10, "bash", "ANTS_OSC133_TAB=t1", 200, "/usr/bin/bash", 'S', 34816});
        add({21, 20, "claude --resume x", "ANTS_OSC133_TAB=t1", 300});
        add({22, 21, "ants-mcpd", "ANTS_OSC133_TAB=t1", 310});
        add({30, 10, "bash", "ANTS_OSC133_TAB=t2", 200, "/usr/bin/bash", 'S', 34817});
        add({31, 30, "vim notes", "ANTS_OSC133_TAB=t2"});
        env.procRoot = proc.path();
        env.self = 22;
        env.jobDir = jobDir.path();
        env.sessionId = QStringLiteral("s1");
    }
    QString at(const QString &name) const { return proc.filePath(name); }
    void add(const Fake &p) {
        const QString dir = at(QString::number(p.pid));
        ASSERT_TRUE(ants_test::writeFile(dir + "/stat", QStringLiteral(
            "%1 (a ) b) %2 %3 0 %1 %4 0 0 0 0 0 0 3 7 0 0 0 0 0 0 %5\n")
            .arg(p.pid).arg(QLatin1Char(p.state)).arg(p.ppid).arg(p.tty).arg(p.start).toUtf8()));
        ASSERT_TRUE(ants_test::writeFile(dir + "/cmdline", QByteArray(p.command).replace(' ', '\0') + '\0'));
        ASSERT_TRUE(ants_test::writeFile(dir + "/environ", QByteArray(p.environment).replace(' ', '\0') + '\0'));
        std::filesystem::create_symlink(p.exe.toStdString(), (dir + "/exe").toStdString());
        std::filesystem::create_symlink("/work/of-" + std::to_string(p.pid), (dir + "/cwd").toStdString());
    }
    void hold(int pid, int inode) {
        const auto dir = std::filesystem::path(at(QString::number(pid)).toStdString()) / "fd";
        std::filesystem::create_directories(dir);
        std::filesystem::create_symlink("socket:[" + std::to_string(inode) + "]", dir / std::to_string(inode));
    }
    void ports() {
        const QByteArray head = "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n";
        // 3000 listens; 4000 is a connection. 5000 and 6000 listen on IPv6.
        ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("net/tcp")), head +
            "   0: 0100007F:0BB8 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 501 1\n"
            "   1: 0100007F:0FA0 0100007F:1F90 01 00000000:00000000 00:00000000 00000000  1000        0 502 1\n"));
        ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("net/tcp6")), head +
            "   0: 00000000000000000000000000000000:1388 00000000000000000000000000000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 503 1\n"
            "   1: 00000000000000000000000000000000:1770 00000000000000000000000000000000:0000 0A 00000000:00000000 00:00000000 00000000     0        0 504 1\n"));
    }
    QJsonObject call(const QJsonObject &args) { return serve(args, kRoot, env); }
    QJsonObject ownTab() {
        const QJsonArray tabs = call({}).value("tabs").toArray();
        for (const QJsonValue v : tabs)
            if (v.toObject().value("mine").toBool()) return v.toObject();
        return {};
    }
    static QList<int> pids(const QJsonObject &tab) {
        QList<int> found;
        const QJsonArray rows = tab.value("processes").toArray();
        for (const QJsonValue v : rows) found << v.toObject().value("pid").toInt();
        return found;
    }
    static QJsonObject rowOf(const QJsonObject &tab, int pid) {
        const QJsonArray rows = tab.value("processes").toArray();
        for (const QJsonValue v : rows)
            if (v.toObject().value("pid").toInt() == pid) return v.toObject();
        return {};
    }

    QTemporaryDir proc, jobDir;
    sessionprocs::Env env;
};

// A live "Claude": bash under that name, running the lines it is given. What
// it starts is a sleep of a minute, so a failed case leaves nothing behind.
class LiveClaude {
public:
    LiveClaude() { m_process.start("bash", {"-c", "exec -a claude bash -s"}); }
    ~LiveClaude() {
        m_process.closeWriteChannel();
        m_process.waitForFinished(5000);
    }
    // The pids the line prints.
    QList<pid_t> run(const QByteArray &line) {
        m_process.write(line + '\n');
        while (!m_process.canReadLine())
            if (!m_process.waitForReadyRead(10000)) return {};
        QList<pid_t> pids;
        const auto words = m_process.readLine().trimmed().split(' ');
        for (const QByteArray &word : words) pids << word.toInt();
        return pids;
    }
private:
    QProcess m_process;
};

QJsonObject stopArgs(pid_t pid) {
    return {{"op", "stop"}, {"pid", pid},
            {"start", qint64(ClaudeIntegration::processStartTicks(pid).value_or(0))}};
}

// An ended process stays in /proc until its parent collects it.
bool gone(pid_t pid) {
    const QByteArray stat = ants_test::slurpBytes(QStringLiteral("/proc/%1/stat").arg(pid));
    return stat.isEmpty() || stat.contains(") Z ");
}

}  // namespace

TEST_F(ProcessesFake, Inv1ListsTheCallersTab) {
    add({39, 21, "some-mcp-server"});
    add({40, 21, "npm run dev", "CLAUDE_PID=21"});
    add({41, 40, "node server.js"});
    add({42, 21, "sleep", {}, 1000, "/usr/bin/x", 'Z'});
    const QJsonObject reply = call({});
    ASSERT_EQ(reply.value("tabs").toArray().size(), 1);
    const QJsonObject tab = ownTab();
    EXPECT_EQ(tab.value("root").toString(), "shell");
    EXPECT_EQ(tab.value("root_pid").toInt(), 20);
    EXPECT_EQ(tab.value("cwd").toString(), "/work/of-20");
    EXPECT_EQ(pids(tab), (QList<int>{21, 39, 40, 41}));
    EXPECT_TRUE(rowOf(tab, 39).value("helper").toBool());
    EXPECT_FALSE(rowOf(tab, 40).contains("helper"));
    EXPECT_FALSE(rowOf(tab, 41).contains("helper"));
    EXPECT_TRUE(rowOf(tab, 21).value("protected").toBool());
    EXPECT_FALSE(rowOf(tab, 40).contains("protected"));
    EXPECT_EQ(rowOf(tab, 41).value("command").toString(), "node server.js");
    // Up 100 s, started 1000 ticks after boot.
    EXPECT_EQ(rowOf(tab, 41).value("age_s").toInt(), int(100 - 1000 / ::sysconf(_SC_CLK_TCK)));

    const QJsonArray all = call({{"all_tabs", true}}).value("tabs").toArray();
    ASSERT_EQ(all.size(), 2);
    EXPECT_EQ(pids(all.at(1).toObject()), QList<int>{31});
}

TEST_F(ProcessesFake, Inv1OutsideAntsTheRootIsTheClaude) {
    add({60, 1, "host-app"});
    add({61, 60, "claude"});
    add({62, 61, "ants-mcpd"});
    add({63, 61, "node server.js"});
    add({64, 60, "claude"});
    add({65, 64, "node other.js"});
    env.self = 62;
    const QJsonObject tab = ownTab();
    EXPECT_EQ(tab.value("root").toString(), "claude");
    EXPECT_EQ(pids(tab), QList<int>{63});
}

TEST_F(ProcessesFake, Inv2FindsWhatLetGoOfItsParent) {
    add({50, 1, "node a", "CLAUDE_PID=21"});
    add({51, 1, "node b", "ANTS_OSC133_TAB=t1"});
    add({52, 1, "node old", "CLAUDE_PID=21", 299});   // before Claude 21 began
    add({53, 1, "node c", "ANTS_OSC133_TAB=t2"});
    add({54, 1, "node d"});
    add({55, 50, "worker"});                           // its environment cleared
    const QJsonObject tab = ownTab();
    EXPECT_EQ(pids(tab), (QList<int>{21, 50, 51, 55}));
    EXPECT_TRUE(rowOf(tab, 50).value("detached").toBool());
    EXPECT_FALSE(rowOf(tab, 55).contains("detached"));
    EXPECT_FALSE(rowOf(tab, 55).contains("protected"));
    EXPECT_FALSE(rowOf(tab, 21).contains("detached"));
    const QJsonArray all = call({{"all_tabs", true}}).value("tabs").toArray();
    EXPECT_EQ(pids(all.at(1).toObject()), (QList<int>{31, 53}));
}

// A tab can hold a suspended Claude beside the caller's, and a tmux server
// gives every pane the mark of the tab that started it.
TEST_F(ProcessesFake, Inv6AnotherClaudesProcessesAreNotTheCallers) {
    add({80, 20, "claude", "ANTS_OSC133_TAB=t1"});
    add({81, 80, "node b", "ANTS_OSC133_TAB=t1 CLAUDE_PID=21"});   // inherited
    add({82, 1, "node b2", "ANTS_OSC133_TAB=t1 CLAUDE_PID=80"});
    add({90, 1, "tmux", "ANTS_OSC133_TAB=t1"});
    add({91, 90, "claude", "ANTS_OSC133_TAB=t1"});
    add({92, 1, "node c", "ANTS_OSC133_TAB=t1 CLAUDE_PID=91"});
    add({95, 20, "vim", "ANTS_OSC133_TAB=t1"});                    // the user's
    add({96, 1, "node left", "ANTS_OSC133_TAB=t1 CLAUDE_PID=77"}); // Claude 77 ended
    const QJsonObject tab = ownTab();
    EXPECT_EQ(pids(tab), (QList<int>{21, 80, 81, 82, 90, 91, 95, 96}));
    for (const int pid : {81, 82, 90, 95}) EXPECT_TRUE(rowOf(tab, pid).value("protected").toBool()) << pid;
    for (const int pid : {81, 82, 90, 92, 95}) {
        EXPECT_EQ(call({{"op", "stop"}, {"pid", pid}, {"start", 1000}}).value("code").toString(),
                  "process_protected") << pid;
    }
    EXPECT_FALSE(rowOf(tab, 96).contains("protected"));
}

// A Claude can start the Ants terminal, which then carries its mark.
TEST_F(ProcessesFake, Inv6AMarkedTerminalMakesNothingInItTheClaudes) {
    for (const QByteArray &mark : {QByteArray("CLAUDE_PID=77"), QByteArray("CLAUDE_PID=21")}) {
        ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("10/environ")), mark + '\0'));
        add({95, 20, "vim"});
        add({97, 1, "daemon", "ANTS_OSC133_TAB=t1"});   // the user's, let go of
        add({98, 10, "rg", mark + " ANTS_OSC133_TAB=t1"});   // the terminal's own
        for (const int pid : {30, 31, 95, 97, 98})
            EXPECT_EQ(call({{"op", "stop"}, {"pid", pid}, {"start", pid == 30 ? 200 : 1000}}).value("code").toString(),
                      "process_protected") << pid << mark.toStdString();
        EXPECT_FALSE(pids(ownTab()).contains(30)) << mark.toStdString();
        for (const char *made : {"95", "97", "98"}) std::filesystem::remove_all(at(made).toStdString());
    }
}

TEST_F(ProcessesFake, Inv6WorkInAWindowAClaudeOpenedIsRefused) {
    add({85, 1, "tmux", "CLAUDE_PID=21 ANTS_OSC133_TAB=t1"});
    add({86, 85, "bash", "CLAUDE_PID=21 ANTS_OSC133_TAB=t1", 1000, "/usr/bin/bash", 'S', 34900});
    add({87, 86, "vim", "CLAUDE_PID=21", 1000, "/usr/bin/vim", 'S', 34900});
    const QJsonObject tab = ownTab();
    for (const int pid : {85, 86, 87}) EXPECT_TRUE(rowOf(tab, pid).value("protected").toBool()) << pid;
}

TEST_F(ProcessesFake, Inv6AClaudeItDoesNotRecogniseIsNotEnded) {
    add({88, 30, "renamed-claude", {}, 500});
    add({89, 1, "node x", "CLAUDE_PID=88 ANTS_OSC133_TAB=t1"});
    EXPECT_EQ(call({{"op", "stop"}, {"pid", 89}, {"start", 1000}}).value("code").toString(), "process_protected");
}

TEST_F(ProcessesFake, Inv3PortsAndTheirHolders) {
    ports();
    add({40, 21, "node server.js"});
    hold(40, 501);
    hold(40, 502);
    hold(31, 503);
    EXPECT_EQ(rowOf(ownTab(), 40).value("ports").toArray(), QJsonArray{3000});

    const QJsonArray mine = call({{"port", 3000}}).value("holders").toArray();
    ASSERT_EQ(mine.size(), 1);
    EXPECT_EQ(mine.at(0).toObject().value("pid").toInt(), 40);
    EXPECT_TRUE(mine.at(0).toObject().value("mine").toBool());

    // Another tab's, on IPv6.
    const QJsonObject other = call({{"port", 5000}}).value("holders").toArray().at(0).toObject();
    EXPECT_EQ(other.value("pid").toInt(), 31);
    EXPECT_EQ(other.value("tab_cwd").toString(), "/work/of-30");
    EXPECT_FALSE(other.contains("mine"));

    EXPECT_FALSE(call({{"port", 4000}}).value("in_use").toBool());
    // Listening, but its owner cannot be read.
    const QJsonObject hidden = call({{"port", 6000}});
    EXPECT_TRUE(hidden.value("in_use").toBool());
    EXPECT_TRUE(hidden.value("holders").toArray().isEmpty());
    EXPECT_FALSE(hidden.value("hint").toString().isEmpty());
}

TEST(SessionProcesses, Inv4ACommandShowsNoSecret) {
    const auto shown = [](QByteArray line) { return sessionprocs::shownCommand(line.replace(' ', '\0') + '\0'); };
    EXPECT_EQ(shown("psql --host db --password hunter2 -v"), "psql --host db --password [REDACTED] -v");
    EXPECT_EQ(shown("tool --api-key abc run"), "tool --api-key [REDACTED] run");
    EXPECT_FALSE(shown("tool --token=abcdefgh12345").contains("abcdefgh12345"));  // gitleaks:allow
    EXPECT_FALSE(shown("git clone https://me:sw0rdfish@host/x").contains("sw0rdfish"));
    EXPECT_FALSE(shown("psql --password=hunter2").contains("hunter2"));
    EXPECT_FALSE(shown("tool --db-password hunter2").contains("hunter2"));
    EXPECT_FALSE(shown("tool --db-password=hunter2").contains("hunter2"));
    EXPECT_FALSE(shown("tool --passphrase=short").contains("short"));
    EXPECT_FALSE(sessionprocs::shownCommand(QByteArray("tool\0--password=my pass phrase\0", 32)).contains("phrase"));
    EXPECT_FALSE(sessionprocs::shownCommand(QByteArray("bash\0-c\0tool --db-password hunter2\0", 35)).contains("hunter2"));
    EXPECT_FALSE(shown("mysql -phunter2 db").contains("hunter2"));
    // A shell's whole script is one argument.
    EXPECT_FALSE(sessionprocs::shownCommand(QByteArray("bash\0-c\0psql --password hunter2\0", 32)).contains("hunter2"));
    EXPECT_EQ(shown("node server.js --port 3000"), "node server.js --port 3000");
    EXPECT_LE(shown(QByteArray(5000, 'a')).size(), 201);
}

TEST_F(ProcessesFake, Inv5Jobs) {
    const auto job = [&](const QString &name, const QByteArray &cwd, const QByteArray &day, const QByteArray &exit) {
        const QString base = jobDir.filePath(name);
        ASSERT_TRUE(ants_test::writeFile(base + ".info", "cwd=" + cwd + "\nstarted=2026-12-" + day
                                         + "T10:00:00+02:00\ncommand=make \nowner=s1\n"));
        // cc-job writes the record as the job starts; its age orders the list.
        QFile record(base + ".info");
        ASSERT_TRUE(record.open(QIODevice::ReadWrite)
                    && record.setFileTime(QDateTime(QDate(2026, 12, day.toInt()), QTime(10, 0)), QFileDevice::FileModificationTime));
        ASSERT_TRUE(ants_test::writeFile(base + ".log", "one\ntwo\npassword=abcdefgh12345\nlast\n\n"));  // gitleaks:allow
        if (!exit.isEmpty()) {
            ASSERT_TRUE(ants_test::writeFile(base + ".exit", exit + "\n"));
        }
    };
    job("suite", "/work/project", "01", "0");   // a code left by its last run
    job("build", "/work/project/sub", "02", "2");
    job("lost", "/work/project", "03", "");
    job("other", "/work/project-two", "04", "0");
    add({70, 1, "make"});
    ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("70/cgroup")), "0::/user.slice/app.slice/cc-job-suite.service\n"));
    // Its log viewer, which is no job.
    add({71, 1, "konsole"});
    ASSERT_TRUE(ants_test::writeFile(at(QStringLiteral("71/cgroup")), "0::/user.slice/app.slice/cc-job-watch-suite-9.service\n"));

    const QJsonArray rows = call({}).value("jobs").toArray();
    ASSERT_EQ(rows.size(), 3);
    const auto field = [&](int i, const char *key) { return rows.at(i).toObject().value(QLatin1String(key)); };
    EXPECT_EQ(field(0, "name").toString(), "suite");
    EXPECT_EQ(field(0, "state").toString(), "running");
    EXPECT_TRUE(field(0, "mine").toBool());
    EXPECT_EQ(field(1, "name").toString(), "lost");
    EXPECT_EQ(field(1, "state").toString(), "stopped");
    EXPECT_EQ(field(2, "state").toString(), "finished");
    EXPECT_EQ(field(2, "exit_code").toInt(), 2);
    const QJsonArray tail = field(0, "log_tail").toArray();
    ASSERT_EQ(tail.size(), 3);
    EXPECT_EQ(tail.at(0).toString(), "two");
    EXPECT_FALSE(tail.at(1).toString().contains("abcdefgh12345"));
    EXPECT_EQ(tail.at(2).toString(), "last");
    EXPECT_FALSE(call({{"tail_lines", 0}}).value("jobs").toArray().at(0).toObject().contains("log_tail"));
    EXPECT_EQ(call({{"all_tabs", true}}).value("jobs").toArray().size(), 4);
}

TEST_F(ProcessesFake, Inv5EndedJobsAreCappedAndSaidSo) {
    const auto record = [&](int i, const QByteArray &cwd) {
        ASSERT_TRUE(ants_test::writeFile(jobDir.filePath(QStringLiteral("j%1.info").arg(i)), "cwd=" + cwd + '\n'));
    };
    for (int i = 0; i < 10; ++i) record(i, "/work/project");
    record(10, "/work/elsewhere");
    EXPECT_EQ(call({}).value("jobs").toArray().size(), 10);
    EXPECT_FALSE(call({}).contains("jobs_truncated"));
    record(11, "/work/project");
    EXPECT_EQ(call({}).value("jobs").toArray().size(), 10);
    EXPECT_TRUE(call({}).value("jobs_truncated").toBool());
}

TEST_F(ProcessesFake, Inv4ALogLineCutAtItsStartIsLeftOut) {
    ASSERT_TRUE(ants_test::writeFile(jobDir.filePath(QStringLiteral("j.info")), "cwd=/work/project\n"));
    // One line longer than the part read, so only its end is seen.
    ASSERT_TRUE(ants_test::writeFile(jobDir.filePath(QStringLiteral("j.log")),
                                     "password=" + QByteArray(40000, 'x') + "\nlast\n"));
    EXPECT_EQ(call({}).value("jobs").toArray().at(0).toObject().value("log_tail").toArray(), QJsonArray{"last"});
}

TEST_F(ProcessesFake, Inv6StopRefuses) {
    add({40, 21, "bash"});
    add({41, 40, "claude"});
    add({43, 21, "bash"});
    add({44, 43, "ants-terminal", {}, 1000, "/opt/ants-terminal"});
    const auto code = [&](int pid, int start) {
        return call({{"op", "stop"}, {"pid", pid}, {"start", start}}).value("code").toString();
    };
    EXPECT_EQ(code(40, 999), "not_found");
    EXPECT_EQ(code(99, 1000), "not_found");
    EXPECT_EQ(code(31, 1000), "process_protected");   // another tab's
    EXPECT_EQ(code(20, 200), "process_protected");    // the tab's shell
    EXPECT_EQ(code(21, 300), "process_protected");    // this Claude
    EXPECT_EQ(code(22, 310), "process_protected");    // the server
    EXPECT_EQ(code(40, 1000), "process_protected");   // holds a Claude
    EXPECT_EQ(code(43, 1000), "process_protected");   // holds a terminal
}

TEST(SessionProcesses, Inv7StopEndsTheWholeTree) {
    LiveClaude claude;
    sessionprocs::Env env;
    const QList<pid_t> beside = claude.run("sleep 60 & a=$!; sleep 60 & echo $a $!");
    const QList<pid_t> tree = claude.run("bash -c 'sleep 60 & echo $$ $!; wait' &");
    ASSERT_EQ(beside.size(), 2);
    ASSERT_EQ(tree.size(), 2);
    env.self = beside.at(0);

    // INV-6 on a live one: refused, and not signalled.
    EXPECT_EQ(serve(stopArgs(env.self), kRoot, env).value("code").toString(), "process_protected");
    EXPECT_FALSE(gone(env.self));

    const QJsonObject reply = serve(stopArgs(tree.at(0)), kRoot, env);
    EXPECT_TRUE(reply.value("stopped").toBool()) << QJsonDocument(reply).toJson().toStdString();
    EXPECT_TRUE(gone(tree.at(0)));
    EXPECT_TRUE(gone(tree.at(1)));
    EXPECT_FALSE(reply.contains("killed"));
    EXPECT_FALSE(gone(beside.at(0)));
    EXPECT_FALSE(gone(beside.at(1)));
}

TEST(SessionProcesses, Inv7EndsWhatIgnoresTheRequest) {
    LiveClaude claude;
    sessionprocs::Env env;
    const QList<pid_t> server = claude.run("sleep 60 & echo $!");
    // An ignored signal stays ignored across exec. The sleep has let go of its
    // parent, so the mark alone finds it.
    const QList<pid_t> stubborn =
        claude.run("CLAUDE_PID=$$ bash -c 'trap \"\" TERM; sleep 60 >/dev/null & echo $!'");
    ASSERT_EQ(server.size(), 1);
    ASSERT_EQ(stubborn.size(), 1);
    env.self = server.at(0);
    QJsonObject args = stopArgs(stubborn.at(0));
    args["grace_ms"] = 200;
    const QJsonObject reply = serve(args, kRoot, env);
    EXPECT_EQ(reply.value("killed").toArray(), QJsonArray{int(stubborn.at(0))})
        << QJsonDocument(reply).toJson().toStdString();
    EXPECT_TRUE(reply.value("stopped").toBool());
    EXPECT_TRUE(gone(stubborn.at(0)));
}

TEST_F(ProcessesFake, Inv8BadArguments) {
    const QList<QJsonObject> bad{
        {{"port", 0}}, {{"port", 70000}}, {{"port", "3000"}}, {{"tail_lines", 1.5}},
        {{"op", "stop"}}, {{"op", "stop"}, {"pid", 40}}, {{"op", "stop"}, {"pid", 1}, {"start", 5}},
        {{"op", "stop"}, {"pid", 40}, {"start", 1.5}},
        {{"op", "stop"}, {"pid", 40}, {"start", 1000}, {"grace_ms", 99999}}};
    for (const QJsonObject &args : bad)
        EXPECT_EQ(call(args).value("code").toString(), "bad_args") << QJsonDocument(args).toJson().toStdString();
    EXPECT_EQ(call({{"op", "restart"}}).value("code").toString(), "bad_mode");
}

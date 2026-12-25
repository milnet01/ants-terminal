// ANTS-1005 — replays the saved fuzz inputs. See spec.md.

#include "../../fuzz/terminal_input_check.h"

#include <QDir>
#include <QFile>

#include <gtest/gtest.h>

// INV-1, INV-2, INV-3
TEST(TerminalFuzzCorpus, EverySavedInputLeavesASoundTerminal) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    const QDir dir(QStringLiteral(ANTS_FUZZ_CORPUS_DIR));
    const QStringList names = dir.entryList(QDir::Files);
    ASSERT_FALSE(names.isEmpty()) << dir.path().toStdString();
    for (const QString &name : names) {
        QFile f(dir.filePath(name));
        ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << name.toStdString();
        const QByteArray bytes = f.readAll();
        EXPECT_EQ(ants_fuzz::checkInput(reinterpret_cast<const uint8_t *>(bytes.constData()),
                                        static_cast<size_t>(bytes.size())),
                  std::string())
            << name.toStdString();
    }
}

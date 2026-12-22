#pragma once

// Installs the app stylesheet for one test, in the Dark theme unless another is
// named, and puts the previous one back.

#include "themedstylesheet.h"
#include "themes.h"

#include <QApplication>

namespace ants_test {

struct AppSheet {
    QString previous = qApp->styleSheet();
    explicit AppSheet(const QString &theme = QStringLiteral("Dark")) {
        qApp->setStyleSheet(themedstylesheet::buildAppStylesheet(Themes::byName(theme)));
    }
    ~AppSheet() { qApp->setStyleSheet(previous); }
    AppSheet(const AppSheet &) = delete;
    AppSheet &operator=(const AppSheet &) = delete;
};

}  // namespace ants_test

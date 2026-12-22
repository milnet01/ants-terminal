#pragma once

// Installs the app stylesheet for one test, in the Dark theme, and puts the
// previous one back.

#include "themedstylesheet.h"
#include "themes.h"

#include <QApplication>

namespace ants_test {

struct AppSheet {
    QString previous = qApp->styleSheet();
    AppSheet() {
        qApp->setStyleSheet(themedstylesheet::buildAppStylesheet(
            Themes::byName(QStringLiteral("Dark"))));
    }
    ~AppSheet() { qApp->setStyleSheet(previous); }
    AppSheet(const AppSheet &) = delete;
    AppSheet &operator=(const AppSheet &) = delete;
};

}  // namespace ants_test

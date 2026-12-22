#pragma once

// Drives a headless TerminalWidget: output goes in through onVtBatch, as the
// parse worker delivers it, and the user's scrolling through its scroll bar.

#include <gtest/gtest.h>

#include <QImage>
#include <QMetaObject>
#include <QScrollBar>

#include <memory>
#include <string>

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"
#include "vtstream.h"

namespace ants_test {

struct FedWidget {
    TerminalWidget w;

    FedWidget() {
        w.resize(480, 240);
        w.setMaxScrollback(1000);
        // Delivers the pending resize, so the grid has its size.
        QImage img(w.size(), QImage::Format_ARGB32_Premultiplied);
        w.render(&img);
    }

    void feed(const std::string &s) {
        auto batch = std::make_shared<VtBatch>();
        VtParser parser([&batch](const VtAction &a) { batch->actions.push_back(a); });
        parser.feed(s.data(), static_cast<int>(s.size()));
        batch->rawBytes = QByteArray(s.data(), static_cast<qsizetype>(s.size()));
        VtBatchPtr shipped = batch;
        ASSERT_TRUE(QMetaObject::invokeMethod(&w, "onVtBatch", Qt::DirectConnection,
                                              Q_ARG(VtBatchPtr, shipped)));
    }

    // Scrolls `lines` up from the bottom, as dragging the scroll bar does.
    void scrollUp(int lines) {
        auto *bar = w.findChild<QScrollBar *>();
        ASSERT_NE(bar, nullptr);
        ASSERT_GE(bar->maximum(), lines) << "not enough scrollback to scroll";
        bar->setValue(bar->maximum() - lines);
        ASSERT_EQ(w.scrollOffset(), lines);
    }

    // The visible viewport as text, one line per row.
    std::string viewport() const { return w.accessibleText().toStdString(); }
};

}  // namespace ants_test

// The side panel that lists the tabs.

#pragma once

#include "coloredtabbar.h"

#include <QColor>
#include <QHash>
#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

#include <optional>

class QTreeWidget;
class QTreeWidgetItem;

// ANTS-5645 — one tab as the side panel shows it. MainWindow builds the
// list from its tab widget; the panel stores nothing else about tabs.
struct TabListEntry {
    QWidget *page = nullptr;   // the tab's page widget, the switch target
    QString title;             // the whole title, never the cut tab text
    QColor color;              // the tab colour; invalid means none
    ClaudeTabIndicator::Glyph glyph = ClaudeTabIndicator::Glyph::None;
    QString program = {};      // ClaudeTabIndicator::program

    bool operator==(const TabListEntry &o) const {
        return page == o.page && title == o.title && color == o.color
            && glyph == o.glyph && program == o.program;
    }
};

// ANTS-5645 — a side panel listing every open tab by its full name,
// grouped by tab colour, as an alternative to the scrolling tab bar.
// Contract: tests/features/tab_list_panel/spec.md.
class TabListPanel : public QWidget {
    Q_OBJECT

public:
    explicit TabListPanel(QWidget *parent = nullptr);

    // Replace the rows. `current` is the selected tab's page. A call that
    // changes nothing, or only the tabs' states, rebuilds nothing: a frequent
    // caller keeps the scroll position and a click in progress.
    void setEntries(const QVector<TabListEntry> &entries, QWidget *current);

    // The rows' font size, in points. MainWindow passes the terminal's.
    void setFontPointSize(int points);

    // ANTS-5656 — the row order. Sorting reorders the panel only, never
    // the tabs. The config key `tab_list_panel_sort` stores sortModeKey().
    enum class SortMode { ByColour, ByColourAZ, AZ, TabOrder };
    void setSortMode(SortMode mode);
    SortMode sortMode() const { return m_sort; }
    static QString sortModeKey(SortMode mode);
    // An unknown or empty key is ByColour.
    static SortMode sortModeFromKey(const QString &key);

    // An opaque background and the text colour, from the theme. Under the
    // window's translucent background an unfilled panel shows the desktop.
    void setThemeColors(const QColor &background, const QColor &text);

    // The group header for a tab colour: its palette name, or
    // "Custom colour". An invalid colour is "No colour".
    static QString groupName(const QColor &color);

    // The Claude state in words, for the tooltip and screen readers.
    // Empty for Glyph::None.
    static QString stateLabel(ClaudeTabIndicator::Glyph glyph);
    static QString stateLabel(const TabListEntry &e) { return e.program.isEmpty() ? stateLabel(e.glyph) : e.program; }

    // The colour stripe and Claude dot for one tab, `height` pixels tall,
    // the dot's contrast taken against `background`. Shared with the
    // command palette's tab mode (ANTS-5646).
    static QIcon tabIcon(const TabListEntry &e, int height, const QColor &background,
                         qreal devicePixelRatio);

    // ANTS-5650 — a tab row's background and name colour: the Claude state
    // colour (the panel background for None), changed under the mouse, with
    // black or white ink, whichever reads better on it.
    // ANTS-5658 — at rest a state row fades left to right from `fill`,
    // under the name, to `fade`, the background. ANTS-5660 — the current
    // row, None included, fades to the inverse of the background instead.
    // Hovered, or a None row not current, `fade` equals `fill`: one colour.
    struct RowPaint {
        QColor fill;
        QColor fade;
        QColor ink;
    };
    static RowPaint rowPaint(ClaudeTabIndicator::Glyph glyph, const QColor &background,
                             bool hovered, bool current);

    // Open an editor on `page`'s row, holding its whole title. Rows are
    // not rebuilt while it is open. Returns false when no row shows `page`.
    bool startRename(QWidget *page);

    // ANTS-5709 — where a tab row's close mark sits, given the row's
    // rectangle in viewport coordinates: a square at its right edge, the
    // size of the tab bar's x.
    static QRect closeButtonRect(const QRect &row);

    QTreeWidget *treeForTest() const { return m_tree; }

signals:
    void tabActivated(QWidget *page);
    // A right-click on a tab row. Headers send nothing.
    void tabContextMenuRequested(QWidget *page);
    // The rename editor closed with a changed name. Escape sends nothing.
    void tabRenamed(QWidget *page, const QString &name);
    // ANTS-5709 — a left click on a tab row's close mark.
    void tabCloseRequested(QWidget *page);

public:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void rebuild();
    // The state of `e`'s tab, on its row: the colour, and the words for it.
    static void setRowState(QTreeWidgetItem *item, const TabListEntry &e);
    void onItemActivated(QTreeWidgetItem *item);
    void onEditorClosed(bool submitted);
    // The tab row whose close mark is at `pos`, or null.
    QTreeWidgetItem *closeMarkAt(const QPoint &pos) const;
    // ANTS-6741 — marks the row and close mark under m_mousePos, or none.
    // The panel tracks hover itself because a rebuild deletes the row
    // Qt's own hover state points at, and Qt only finds it again when the
    // mouse moves.
    void updateHover();
    // The live page a row names, or null once that tab's widget is gone:
    // rows outlive their page until the next rebuild (the 50 ms refresh, or
    // the end of a rename), and a click in that window reached a freed page.
    QWidget *pageOf(QTreeWidgetItem *item) const;

    QTreeWidget *m_tree = nullptr;
    QVector<TabListEntry> m_entries;
    QWidget *m_current = nullptr;
    int m_points = 0;
    SortMode m_sort = SortMode::ByColour;
    QTreeWidgetItem *m_renaming = nullptr;  // the row being renamed
    QString m_renameFrom;                   // its title when the editor opened
    QPointer<QWidget> m_renamePage;         // null if the tab closes mid-edit
    QTreeWidgetItem *m_closePressed = nullptr;  // pressed on its close mark
    QTreeWidgetItem *m_closeHover = nullptr;    // mouse over its close mark
    QTreeWidgetItem *m_rowHover = nullptr;      // tab row under the mouse
    std::optional<QPoint> m_mousePos;           // in the viewport; unset outside it
    QHash<QObject *, QPointer<QWidget>> m_pageGuards;  // set by rebuild()
};

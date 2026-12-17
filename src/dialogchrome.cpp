// ANTS-1242 — see dialogchrome.h for design notes.

#include "dialogchrome.h"

#include "config.h"
#include "themes.h"
#include "titlebar.h"

#include <QCursor>
#include <QDialog>
#include <QEvent>
#include <QGuiApplication>
#include <QPalette>
#include <QPointer>
#include <QScreen>
#include <QSizeGrip>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindowStateChangeEvent>

#include <utility>

namespace DialogChrome {

namespace {
// Module-level cache so a dialog ctor doesn't need to receive the
// theme name as a parameter. MainWindow keeps this in sync via
// setActiveTheme() on every theme change.
QString g_activeTheme;

// ANTS-1842 — process-wide Configs for D3 size persistence, one per
// MainWindow, newest last (ANTS-5036: a closed window releases its own, so
// D3 never reaches a freed Config). Empty → D3 silently inert.
QList<Config *> g_configs;

Config *currentConfig() {
    return g_configs.isEmpty() ? nullptr : g_configs.constLast();
}

// ANTS-1842 — D2–D4 affordance driver attached to a dialog as an event
// filter (no Q_OBJECT needed: only the virtual eventFilter() is used).
// Keeps the QSizeGrip pinned to the bottom-right corner (D2), restores
// the persisted size on first show and saves it on close (D3), and
// re-centers over the parent window's current frame on every open (D4).
class ChromeGuard : public QObject {
public:
    ChromeGuard(QDialog *dlg, QSizeGrip *grip, QString sizeKey)
        : QObject(dlg), m_dlg(dlg), m_dlgObj(dlg), m_grip(grip),
          m_sizeKey(std::move(sizeKey)) {
        dlg->installEventFilter(this);
    }

    bool eventFilter(QObject *obj, QEvent *ev) override {
        // Identity-check against the QObject base, never the QPointer<QDialog>
        // (ANTS-1869): events still flow to this filter while `dlg` is mid-
        // destruction (a ~QVBoxLayout ChildRemoved arrives during ~QWidget,
        // before ~QObject clears QPointers). Comparing against
        // QPointer<QDialog> there calls data(), which downcasts the already-
        // QWidget-degraded object to QDialog* — a UBSan vptr error that was
        // reddening every dialog test under the sanitizer build.
        if (obj == m_dlgObj) {
            switch (ev->type()) {
            case QEvent::Show:   onShow(ev->spontaneous()); break;
            case QEvent::Resize: positionGrip(); notePickedSize(); break;
            case QEvent::WindowStateChange:
                if (static_cast<QWindowStateChangeEvent *>(ev)->oldState()
                    & Qt::WindowMinimized)
                    m_unminimising = true;
                break;
            // ANTS-5037 — reject(), accept() and done() hide the dialog
            // without a Close reaching this filter, so save on hide too.
            case QEvent::Close:
            case QEvent::Hide:   saveSize();    break;
            default: break;
            }
        }
        return QObject::eventFilter(obj, ev);
    }

private:
    // ANTS-3358 — GCC's -Wnull-dereference fires ~33 false positives across
    // this method cluster. Each geometry accessor is guarded first
    // (`if (!m_dlg) return;`, or an inline `&& m_dlg`), but once -O3 inlines
    // QWidget::rect/width/height/parentWidget → QScopedPointer::operator->
    // (qscopedpointer.h:93) GCC loses the guard and can't prove the widget's
    // d-pointer is non-null. Same false-positive class as ANTS-1554 (which
    // scoped the identical pragma around the one QHash site in mainwindow.cpp).
    // Guard it GCC-only so clang doesn't warn on an unknown pragma.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
    // `spontaneous` is a Show from the window system: an un-minimise, not an
    // open, so D4 leaves a dialog the user moved where it is.
    void onShow(bool spontaneous) {
        const bool firstShow = !m_restored;
        if (firstShow) {
            m_restored = true;
            // D3 — restore AFTER the ctor (which may resize() to a
            // default); persisted size wins, absent size falls through to
            // the dialog's default. First show only, before first paint.
            Config *cfg = currentConfig();
            if (cfg && !m_sizeKey.isEmpty() && m_dlg) {
                const QSize sz = cfg->dialogSize(m_sizeKey);
                if (sz.isValid()) m_dlg->resize(sz);
            }
        }
        // Qt 6.9 and 6.10.0 send an un-minimise as a non-spontaneous Show, so
        // the state change that preceded it is what marks it.
        if (firstShow || (!spontaneous && !m_unminimising)) recenter();
        m_unminimising = false;
        positionGrip();
    }

    // D3 — the size the user picked is the last one the dialog had in the
    // normal state. Kept here because Qt 6.9 and 6.10.0 report a maximised
    // dialog as normal again by the time it is hidden, so saveSize() alone
    // would store the screen-sized one.
    void notePickedSize() {
        if (m_dlg && m_dlg->windowState() == Qt::WindowNoState)
            m_pickedSize = m_dlg->size();
    }

    void recenter() {
        if (!m_dlg) return;
        // D4 — center over the parent window's *live* frame each open, so
        // a moved/resized terminal still lands the dialog under the eye.
        if (QWidget *p = m_dlg->parentWidget()
                             ? m_dlg->parentWidget()->window() : nullptr)
            m_dlg->move(p->frameGeometry().center() - m_dlg->rect().center());
        else if (QScreen *s = QGuiApplication::screenAt(QCursor::pos()))
            m_dlg->move(s->geometry().center() - m_dlg->rect().center());
    }

    void positionGrip() {
        if (!m_grip || !m_dlg) return;
        m_grip->adjustSize();
        m_grip->move(m_dlg->width() - m_grip->width(),
                     m_dlg->height() - m_grip->height());
        m_grip->raise();
    }

    void saveSize() {
        Config *cfg = currentConfig();
        if (!cfg || m_sizeKey.isEmpty() || !m_dlg) return;
        // D3 keeps the size the user picked, not the screen a maximise filled.
        const bool filled = m_dlg->isMaximized() || m_dlg->isFullScreen();
        const QSize normal = m_pickedSize.isValid() ? m_pickedSize : m_dlg->size();
        cfg->setDialogSize(m_sizeKey, filled ? m_dlg->normalGeometry().size() : normal);
    }
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif

    QPointer<QDialog> m_dlg;
    QPointer<QObject> m_dlgObj;  // same object, base type — downcast-free identity check
    QPointer<QSizeGrip> m_grip;
    QString m_sizeKey;
    QSize m_pickedSize;
    bool m_restored = false;
    bool m_unminimising = false;
};
}  // namespace

void setActiveTheme(const QString &name) {
    g_activeTheme = name;
}

void setConfig(Config *config) {
    if (!config) {
        g_configs.clear();
        return;
    }
    g_configs.removeAll(config);
    g_configs.append(config);
}

void releaseConfig(Config *config) {
    g_configs.removeAll(config);
}

QString activeTheme() {
    return g_activeTheme;
}

void applyTheme(QDialog *dlg, TitleBar *bar, const QString &themeName) {
    if (!dlg && !bar) return;
    const Theme &th = Themes::byName(themeName);
    if (bar) {
        bar->setThemeColors(th.bgSecondary, th.textPrimary,
                            th.accent, th.border);
    }
    if (dlg) {
        QPalette dp = dlg->palette();
        dp.setColor(QPalette::Window, th.bgPrimary);
        dp.setColor(QPalette::WindowText, th.textPrimary);
        dp.setColor(QPalette::Base, th.bgPrimary);
        dp.setColor(QPalette::AlternateBase, th.bgSecondary);
        dp.setColor(QPalette::Text, th.textPrimary);
        dp.setColor(QPalette::ButtonText, th.textPrimary);
        dp.setColor(QPalette::Button, th.bgSecondary);
        // dialogs.md D6 — PlaceholderText is palette-driven (the QSS
        // `color:` property does not reach it); without this it falls
        // back to the OS default and renders unthemed (often dark-on-
        // dark). Muted-but-readable foreground = textSecondary.
        dp.setColor(QPalette::PlaceholderText, th.textSecondary);
        dlg->setPalette(dp);
        dlg->setAutoFillBackground(true);
    }
}

InstallResult install(QDialog *dlg, const QString &themeName,
                      bool resizable, const QString &sizeKey) {
    InstallResult r{nullptr, nullptr};
    if (!dlg) return r;

    dlg->setWindowFlag(Qt::FramelessWindowHint);
    dlg->setAttribute(Qt::WA_StyledBackground, true);

    auto *bar = new TitleBar(dlg);
    bar->setTitle(dlg->windowTitle());
    // ANTS-5391 — follow later retitles. The bar copied the title once, so a
    // dialog that retitles itself after install (the roadmap dialog names its
    // source only once it has read it, ANTS-5368) kept showing the old one.
    QObject::connect(dlg, &QWidget::windowTitleChanged, bar, &TitleBar::setTitle);
    bar->centerButton()->hide();
    QObject::connect(bar, &TitleBar::closeRequested, dlg, &QDialog::reject);
    QObject::connect(bar, &TitleBar::minimizeRequested,
                     dlg, &QWidget::showMinimized);
    QObject::connect(bar, &TitleBar::maximizeRequested, dlg, [dlg]() {
        if (dlg->isMaximized()) dlg->showNormal();
        else dlg->showMaximized();
    });

    auto *root = new QVBoxLayout(dlg);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(bar);

    auto *content = new QWidget(dlg);
    root->addWidget(content, 1);

    applyTheme(dlg, bar, themeName.isEmpty() ? g_activeTheme : themeName);

    if (resizable) {
        // D2 — the frameless window has no OS border to drag, so add a
        // bottom-right size grip. Parented on the dialog (not the layout)
        // so ChromeGuard can float it over the corner regardless of the
        // dialog's own content layout. The guard also drives D3 + D4.
        auto *grip = new QSizeGrip(dlg);
        grip->setFixedSize(grip->sizeHint());
        new ChromeGuard(dlg, grip, sizeKey);
    }

    r.titleBar = bar;
    r.contentArea = content;
    return r;
}

}  // namespace DialogChrome

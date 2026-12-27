// ANTS-7223 — the window in which the user types a value Claude asked for. It
// runs in its own program, ants-secret-box, so no other process holds the
// value. Contract: docs/specs/ANTS-7223-secret-box.md § 2.3.

#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;

class SecretBox : public QDialog {
    Q_OBJECT
public:
    struct Request {
        QString root;     // the project's folder
        QString name;
        QString file;     // relative to the root
        QString reason;   // Claude's words: shown as text, never as markup
    };

    // `replaces`: the file sets the name already.
    SecretBox(Request request, bool replaces, QWidget *parent = nullptr);

    // Once closed: {"status": "saved" | "declined", …}, without the value.
    QJsonObject answer() const { return m_answer; }

private:
    void buildFacts(class QVBoxLayout *into, bool replaces);
    void showProblem();
    void save();

    const Request m_request;
    QJsonObject m_answer{{QStringLiteral("status"), QStringLiteral("declined")}};
    bool m_gitignoreAdded = false;
    QLineEdit *m_value = nullptr;
    QLabel *m_problem = nullptr;
    QPushButton *m_save = nullptr;
};

#pragma once

#include "controller.h"

#include <QCache>
#include <QWidget>

class QComboBox;
class QLabel;
class QListWidget;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTextBrowser;
class QSyntaxHighlighter;

namespace orbite {

class ReviewPanel : public QWidget {
    Q_OBJECT
public:
    explicit ReviewPanel(Controller &controller, QWidget *parent = nullptr);
    void bind(const QString &id);
    void refresh();
    void updateActivity();
    void updateActions();
    void updateTheme();
    void showActivity(qsizetype turn);
    void focusActivity();

signals:
    void reference(const QString &path, int line);
    void dismissed();

private:
    enum class Delivery { Export, Apply };
    struct Filter {
        QString text;
        QString selection;
    };
    void setWorkspaceSummary(const QString &text);
    void filterWorkspace(bool reload = false);
    void filterSession();
    void loadFile(int row);
    void rememberPatchPosition();
    void clearPatch();
    void setSessionDiff();
    void findReference();
    void buildDelivery(Delivery action);
    void withScope(const std::function<void(const Scope &)> &ready);
    void reveal();

    Controller &controller_;
    QString id_;
    Review review_;
    QHash<QString, Filter> workspaceFilters_;
    QHash<QString, Filter> sessionFilters_;
    struct PatchPosition {
        QByteArray fingerprint;
        int cursor;
        int verticalScroll;
        int horizontalScroll;
    };
    QCache<QString, PatchPosition> patchPositions_{24};
    QString patchPath_;
    QByteArray patchFingerprint_;
    QStringList sessionPaths_;
    qsizetype refreshSequence_ = 0;
    qsizetype fileSequence_ = 0;
    bool refreshing_ = false;
    bool workspaceLoaded_ = false;
    bool patchReady_ = false;
    bool exporting_ = false;
    QTabWidget *tabs_ = nullptr;
    QLabel *summary_ = nullptr;
    QLineEdit *workspaceSearch_ = nullptr;
    QLineEdit *sessionSearch_ = nullptr;
    QLabel *workspaceMatches_ = nullptr;
    QLabel *sessionMatches_ = nullptr;
    QListWidget *files_ = nullptr;
    QListWidget *changes_ = nullptr;
    QPlainTextEdit *patch_ = nullptr;
    QPlainTextEdit *sessionDiff_ = nullptr;
    QComboBox *sessionViewMode_ = nullptr;
    struct ActivityRow {
        QString text;
        QString state;
        bool heading = false;
        bool operator==(const ActivityRow &other) const
        {
            return text == other.text && state == other.state && heading == other.heading;
        }
    };
    QList<ActivityRow> activityRows_;
    qsizetype activityTurn_ = 0;
    qsizetype renderedActivityTurn_ = 0;
    bool activityDirty_ = true;
    QLabel *activityScope_ = nullptr;
    QPushButton *activityAll_ = nullptr;
    QTextBrowser *activity_ = nullptr;
    QPushButton *reference_ = nullptr;
    QPushButton *export_ = nullptr;
    QPushButton *apply_ = nullptr;
    QPushButton *reveal_ = nullptr;
    QSyntaxHighlighter *highlighter_ = nullptr;
};

}

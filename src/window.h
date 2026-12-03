#pragma once

#include "controller.h"

#include <QMainWindow>
#include <QTimer>
#include <functional>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDialog;
class QFileDialog;
class QFrame;
class QHBoxLayout;
class QImage;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTextBrowser;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace orbite {

class QuestionDialog;
class ReviewPanel;
class Workbench;

class Window : public QMainWindow {
    Q_OBJECT
public:
    explicit Window(Controller &controller, std::function<void(const QString &)> copyText = {});
    void openPath(const QString &path);
    QString currentId() const { return current_; }

signals:
    void sessionViewChanged();

protected:
    bool event(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void chooseProject();
    void createSession();
    void showHome();
    void switchSession();
    void selectThread(const QString &id);
    void rebuildNavigation();
    bool revealSearchHit(const QString &id);
    void revealTranscriptMatch(const QString &query, qsizetype hit, qsizetype size);
    void showTranscriptFind();
    void findInTranscript(int direction, bool refreshOnly = false);
    void closeTranscriptFind(bool restoreLatest);
    void returnToLatest();
    void clearSearchHighlight();
    void showTranscriptMenu(const QPoint &position);
    QString copyableTranscriptText(const QString &id, qsizetype index, bool reply) const;
    void syncThread();
    void scheduleTranscript();
    void renderTranscript(bool prepend = false, qsizetype reveal = -1, bool forceLatest = false);
    void paintApprovals(const Runtime &run);
    void syncQuestion(const Runtime &run, bool eligible);
    void showQuestion();
    void syncApprovalDetail();
    void updateApprovalDetailToggle();
    void appendFiles(const QStringList &paths, const QImage &image);
    void chooseAttachment(bool folder);
    void replaceAttachment(const QString &id, const QString &path, bool folder);
    void renderFiles(const Draft &draft);
    void showAttachmentNotice(const QString &message = {});
    void syncAttachmentTray();
    void removeDraftAttachments(const QString &id, const QString &path = {});
    void restoreRemovedAttachment();
    void buildModelMenu();
    void buildEffortMenu();
    void buildCommandMenu();
    void threadMenu(const QPoint &position, const QString &id);
    void exportConversation(const QString &id);
    void showSettings();
    void showExtension();
    void previewQueue();
    void showRemote(const QString &project, const QList<RemoteThread> &rows);
    void showTerminalLogin(const QString &command, const QString &historyProject = {});
    void importLegacy();
    void applyAppearance(const QString &choice);
    void displayReview(bool open);
    void updateSidebarForReview(bool reviewing, int availableWidth);
    void saveReviewWidth();
    void info(const QString &message);
    void action(const std::function<void()> &execute);

    Controller &controller_;
    std::function<void(const QString &)> copyText_;
    struct TranscriptCopyRange {
        int begin;
        int end;
        qsizetype index;
        bool reply;
    };
    QList<TranscriptCopyRange> transcriptCopyRanges_;
    quint64 sessionViewSerial_ = 0;
    QString current_;
    QString project_;
    QString stageId_;
    QString transcriptId_;
    QMap<QString, QString> transcriptAttachmentLinks_;
    QMap<QString, bool> transcriptAttachmentAvailability_;
    QMap<QString, qsizetype> transcriptActivityLinks_;
    static constexpr qsizetype transcriptPageSize_ = 120;
    qsizetype transcriptLimit_ = transcriptPageSize_;
    qsizetype transcriptFirst_ = 0;
    qsizetype searchHistoryEnd_ = 0;
    qsizetype searchHighlightIndex_ = -1;
    QString searchHighlightQuery_;
    qsizetype transcriptFirstMessage_ = -1;
    int transcriptFirstPosition_ = 0;
    int sidebarWidth_ = 222;
    QAction *sidebarAction_ = nullptr;
    bool sidebarSuppressedForReview_ = false;
    QString reviewId_;
    QString reviewReturnId_;
    int reviewWidth_ = 370;
    QTimer reviewWidthTimer_;
    bool transcriptDeferred_ = false;
    Phase lastPhase_ = Phase::Offline;
    QTimer transcriptTimer_;
    quint64 attachmentTraySerial_ = 0;
    QStringList displayedFiles_;
    QSet<QString> foldedProjects_;
    QString navigationQuery_;
    QString navigationProject_;
    QString navigationThread_;
    bool navigationArchived_ = false;
    QSet<QString> unavailableFiles_;
    struct RemovedAttachment {
        QString thread;
        QStringList original;
        QStringList removed;
        QStringList remaining;
        qsizetype messageCount;
        quint64 draftTransfer;
    };
    std::optional<RemovedAttachment> removedAttachment_;
    QStringList permissionKeys_;
    QMap<QString, Permission> shownPermissions_;
    QTreeWidget *nav_ = nullptr;
    QLineEdit *search_ = nullptr;
    QWidget *navigationEmpty_ = nullptr;
    QLabel *navigationEmptyText_ = nullptr;
    QPushButton *resetNavigationFilter_ = nullptr;
    QCheckBox *archiveFilter_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    QTextBrowser *transcript_ = nullptr;
    QWidget *transcriptFind_ = nullptr;
    bool transcriptFindFromComposer_ = false;
    QLineEdit *transcriptQuery_ = nullptr;
    QLabel *transcriptFindCount_ = nullptr;
    QPushButton *transcriptFindOlder_ = nullptr;
    QPushButton *transcriptFindNewer_ = nullptr;
    QLabel *projectLabel_ = nullptr;
    QLabel *workspaceContext_ = nullptr;
    QLabel *title_ = nullptr;
    QLabel *status_ = nullptr;
    QLabel *connectionNotice_ = nullptr;
    QPushButton *connectionSettings_ = nullptr;
    QHBoxLayout *composerActions_ = nullptr;
    QHBoxLayout *connectionActions_ = nullptr;
    Workbench *home_ = nullptr;
    QWidget *welcomeLead_ = nullptr;
    QWidget *welcome_ = nullptr;
    QWidget *welcomeSpace_ = nullptr;
    QPushButton *homeButton_ = nullptr;
    QPushButton *newButton_ = nullptr;
    QPushButton *moreButton_ = nullptr;
    QPushButton *reviewButton_ = nullptr;
    QFrame *composer_ = nullptr;
    QPlainTextEdit *input_ = nullptr;
    QWidget *files_ = nullptr;
    QWidget *attachmentNotice_ = nullptr;
    QLabel *attachmentNoticeText_ = nullptr;
    QPointer<QFileDialog> attachmentPicker_;
    QPointer<QDialog> driverDiagnostics_;
    quint64 driverDiagnosticsView_ = 0;
    QHash<QString, QString> attachmentPickerLocations_;
    QPushButton *attachmentTrayToggle_ = nullptr;
    QPushButton *undoAttachment_ = nullptr;
    bool attachmentTrayExpanded_ = false;
    QAction *clearAttachments_ = nullptr;
    QPushButton *isolated_ = nullptr;
    QPushButton *add_ = nullptr;
    QPushButton *send_ = nullptr;
    QLabel *composerHint_ = nullptr;
    QPushButton *retryAutosave_ = nullptr;
    QString submitKeyLabel_;
    QPushButton *stop_ = nullptr;
    QPushButton *queue_ = nullptr;
    QPushButton *connect_ = nullptr;
    QPushButton *cuaMode_ = nullptr;
    QAction *disableCua_ = nullptr;
    QPushButton *loginHelp_ = nullptr;
    QToolButton *model_ = nullptr;
    QToolButton *commands_ = nullptr;
    QToolButton *effort_ = nullptr;
    QMenu *modelMenu_ = nullptr;
    QMenu *commandMenu_ = nullptr;
    QMenu *effortMenu_ = nullptr;
    QFrame *queuedCard_ = nullptr;
    QLabel *queueState_ = nullptr;
    QLabel *queuedText_ = nullptr;
    QPushButton *runQueued_ = nullptr;
    QPushButton *restoreQueued_ = nullptr;
    QFrame *approvalCard_ = nullptr;
    QFrame *questionCard_ = nullptr;
    QPointer<QuestionDialog> questionDialog_;
    QPointer<AcpClient> reviewedQuestionClient_;
    quint64 reviewedQuestionSerial_ = 0;
    quint64 reviewedQuestionView_ = 0;
    QComboBox *approvalChoice_ = nullptr;
    QLabel *approvalTitle_ = nullptr;
    QString renderedApprovalSession_;
    QString renderedApprovalKey_;
    QPlainTextEdit *approvalBody_ = nullptr;
    QPushButton *approvalDetailToggle_ = nullptr;
    bool approvalDetailExpanded_ = false;
    QPushButton *allow_ = nullptr;
    QPushButton *reject_ = nullptr;
    ReviewPanel *review_ = nullptr;
};

}

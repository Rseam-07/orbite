#pragma once

#include <QLabel>
#include <QWidget>

class QFrame;
class QGridLayout;
class QPushButton;
class QVBoxLayout;

namespace orbite {

class Controller;
struct Runtime;
struct Thread;

struct SessionRowStatus {
    QString text;
    QString tone;
};

SessionRowStatus sessionRowStatus(const Thread &thread, const Runtime &run);
SessionRowStatus sessionNavigationStatus(const Thread &thread, const Runtime &run);

class ElidedLabel : public QLabel {
public:
    explicit ElidedLabel(const QString &text, QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
};

class Workbench : public QWidget {
    Q_OBJECT
public:
    Workbench(Controller &controller, QWidget *parent);
    void rebuild(const QString &project = {});

signals:
    void openProject();
    void newSessionRequested(const QString &project);
    void projectFolderDropped(const QString &path);
    void projectSelected(const QString &id);
    void threadSelected(const QString &id);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void setProjectDropActive(bool active);
    void setFirstRun(bool firstRun);

    Controller &controller_;
    bool firstRun_ = false;
    QString scopedProject_;
    QGridLayout *heading_ = nullptr;
    QLabel *headingTitle_ = nullptr;
    QLabel *headingDescription_ = nullptr;
    QLabel *headingPath_ = nullptr;
    QLabel *projectDropHint_ = nullptr;
    QPushButton *openProject_ = nullptr;
    QFrame *pinnedTable_ = nullptr;
    QLabel *pinnedTitle_ = nullptr;
    QVBoxLayout *pinned_ = nullptr;
    QFrame *projectTable_ = nullptr;
    QFrame *attentionTable_ = nullptr;
    QLabel *attentionTitle_ = nullptr;
    QVBoxLayout *attention_ = nullptr;
    QFrame *recentTable_ = nullptr;
    QLabel *recentTitle_ = nullptr;
    QLabel *emptyProject_ = nullptr;
    QLabel *projectTitle_ = nullptr;
    QVBoxLayout *projects_ = nullptr;
    QVBoxLayout *recent_ = nullptr;
};

}

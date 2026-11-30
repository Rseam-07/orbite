#pragma once

#include <QLabel>
#include <QWidget>

class QFrame;
class QPushButton;
class QVBoxLayout;

namespace orbite {

class Controller;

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

    Controller &controller_;
    QLabel *projectDropHint_ = nullptr;
    QPushButton *openProject_ = nullptr;
    QFrame *projectTable_ = nullptr;
    QFrame *recentTable_ = nullptr;
    QLabel *recentTitle_ = nullptr;
    QLabel *projectTitle_ = nullptr;
    QVBoxLayout *projects_ = nullptr;
    QVBoxLayout *recent_ = nullptr;
};

}

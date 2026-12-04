#include "workbench.h"
#include "controller.h"
#include "theme.h"

#include <QApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

namespace orbite {
namespace {

QString projectFolder(const QDropEvent *event)
{
    if (!event->possibleActions().testFlag(Qt::CopyAction) || !event->mimeData()->hasUrls())
        return {};
    const auto urls = event->mimeData()->urls();
    if (urls.size() != 1 || !urls.first().isLocalFile() || !urls.first().host().isEmpty())
        return {};
    const auto path = QDir::fromNativeSeparators(urls.first().toLocalFile());
    if (!QDir::isAbsolutePath(path) || path.startsWith("//") || path.split('/').contains(".."))
        return {};
    const QFileInfo info(QDir::cleanPath(path));
    if (info.isSymLink() || !info.isDir() || info.isRoot() || info.absoluteFilePath() == QDir::homePath())
        return {};
    return info.absoluteFilePath();
}

QString projectName(const Project &project)
{
    const auto name = QFileInfo(project.root).fileName();
    return name.isEmpty() ? project.root : name;
}

QString displayPath(const QString &path)
{
    const auto home = QDir::homePath();
    return path.startsWith(home + "/") ? "~" + path.mid(home.size()) : path;
}

bool needsAttention(const SessionRowStatus &status)
{
    return status.tone == "attention" || status.tone == "warning";
}

QString recentTime(const QDateTime &time)
{
    const auto local = time.toLocalTime();
    const auto today = QDate::currentDate();
    if (local.date() == today)
        return local.toString("HH:mm");
    if (local.date() == today.addDays(-1))
        return "昨天";
    return local.toString("M月d日");
}

QLabel *label(const QString &text, const QString &name, QWidget *parent, bool elided = false)
{
    auto *value = elided ? new ElidedLabel(text, parent) : new QLabel(text, parent);
    value->setObjectName(name);
    value->setTextFormat(Qt::PlainText);
    value->setAttribute(Qt::WA_TransparentForMouseEvents);
    return value;
}

QLabel *iconLabel(Icon icon, QWidget *parent, int size = 17)
{
    auto *item = new QLabel(parent);
    item->setPixmap(lineIcon(icon, colors().accent).pixmap(QSize(size, size), 2));
    item->setAlignment(Qt::AlignCenter);
    item->setAttribute(Qt::WA_TransparentForMouseEvents);
    return item;
}

void clear(QVBoxLayout *layout)
{
    while (auto *entry = layout->takeAt(0)) {
        entry->widget()->hide();
        entry->widget()->deleteLater();
        delete entry;
    }
}

void divider(QVBoxLayout *layout, QWidget *parent)
{
    if (!layout->count())
        return;
    auto *rule = new QFrame(parent);
    rule->setObjectName("homeRule");
    rule->setFixedHeight(1);
    layout->addWidget(rule);
}

QPushButton *row(QWidget *table, QVBoxLayout *layout, const QString &title, int height)
{
    divider(layout, table);
    auto *cell = new QWidget(table);
    cell->setFixedHeight(height);
    auto *cellLayout = new QVBoxLayout(cell);
    cellLayout->setContentsMargins(0, 0, 0, 0);
    auto *button = new QPushButton(cell);
    button->setProperty("homeRow", true);
    button->setFocusPolicy(Qt::StrongFocus);
    button->setAccessibleName(title);
    button->setCursor(Qt::PointingHandCursor);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    cellLayout->addWidget(button);
    layout->addWidget(cell);
    return button;
}

}

SessionRowStatus sessionRowStatus(const Thread &thread, const Runtime &run)
{
    if (run.client && !run.client->permissions().isEmpty())
        return {"待审批", "attention"};
    if (run.waitingForQuestion())
        return {"待回答", "attention"};
    if (run.phase == Phase::Running)
        return {"运行中", "active"};
    if (run.phase == Phase::NeedAuth)
        return {"待登录", "attention"};
    if (run.phase == Phase::Preparing || run.phase == Phase::Connecting)
        return {"准备中", "active"};
    if (run.recovery == ConnectionRecovery::MissingCli)
        return {"缺少 CLI", "attention"};
    if (run.recovery == ConnectionRecovery::DriverUnavailable)
        return {"驱动未就绪", "warning"};
    if (run.recovery == ConnectionRecovery::Failed)
        return {"连接失败", "attention"};
    if (run.recovery == ConnectionRecovery::TerminalLogin)
        return {"需终端登录", "attention"};
    if (run.recovery == ConnectionRecovery::ImportedProject)
        return {"待确认目录", "attention"};
    if (!run.preparationError.isEmpty())
        return {"附件准备失败", "warning"};
    if (thread.interrupted)
        return {"已中断", "attention"};
    return {};
}

SessionRowStatus sessionNavigationStatus(const Thread &thread, const Runtime &run)
{
    const auto active = sessionRowStatus(thread, run);
    if (!active.text.isEmpty())
        return active;
    if (!thread.queued.empty())
        return {run.autoRunQueued ? "有排队消息" : "队列已暂停", {}};
    if (!thread.draft.empty())
        return {"有草稿", {}};
    return {};
}

ElidedLabel::ElidedLabel(const QString &text, QWidget *parent)
    : QLabel(text, parent)
{
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    setMinimumWidth(0);
}

void ElidedLabel::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setFont(font());
    painter.setPen(palette().color(QPalette::WindowText));
    const auto area = contentsRect();
    const bool path = objectName() == "homePath" || property("projectPath").toBool();
    painter.drawText(area, alignment() | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), path ? Qt::ElideMiddle : Qt::ElideRight,
                                              qMax(0, area.width())));
}

Workbench::Workbench(Controller &controller, QWidget *parent)
    : QWidget(parent), controller_(controller)
{
    setObjectName("workbench");
    setAcceptDrops(true);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    scroll_ = new QScrollArea(this);
    scroll_->setObjectName("workbenchScroll");
    scroll_->setWidgetResizable(true);
    outer->addWidget(scroll_);

    auto *body = new QWidget(scroll_);
    body->setObjectName("workbench");
    auto *horizontal = new QHBoxLayout(body);
    horizontal->setContentsMargins(30, 34, 30, 24);
    horizontal->setSpacing(0);
    horizontal->addStretch(1);
    auto *content = new QWidget(body);
    content->setMaximumWidth(870);
    horizontal->addWidget(content, 100);
    horizontal->addStretch(1);
    scroll_->setWidget(body);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    heading_ = new QGridLayout;
    heading_->setHorizontalSpacing(10);
    heading_->setVerticalSpacing(9);
    headingTitle_ = label("工作台", "homeTitle", content, true);
    headingPath_ = label({}, "homePath", content, true);
    headingPath_->setObjectName("workbenchProjectPath");
    headingPath_->setProperty("projectPath", true);
    headingPath_->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    headingPath_->hide();
    headingDescription_ = label("一个本地目录，收纳这个项目的会话和文件。", "workbenchOpeningDescription", content);
    headingDescription_->setWordWrap(true);
    headingDescription_->hide();
    openProject_ = new QPushButton("打开项目", content);
    openProject_->setObjectName("workbenchOpenProject");
    openProject_->setCursor(Qt::PointingHandCursor);
    openProject_->setFocusPolicy(Qt::StrongFocus);
    openProject_->setProperty("primary", true);
    connect(openProject_, &QPushButton::clicked, this, [this] {
        if (scopedProject_.isEmpty())
            emit openProject();
        else
            emit newSessionRequested(scopedProject_);
    });
    projectDropHint_ = label("拖入文件夹以打开项目", "workbenchDropHint", content);
    heading_->addWidget(headingTitle_, 0, 0);
    heading_->addWidget(projectDropHint_, 0, 1, Qt::AlignVCenter);
    heading_->addWidget(openProject_, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
    heading_->addWidget(headingPath_, 1, 0, 1, 3);
    heading_->setColumnStretch(0, 1);
    layout->addLayout(heading_);
    layout->addSpacing(8);

    // Actionable sessions stay above lists that can grow with projects or pins.
    attentionTitle_ = label("需要处理", "sectionTitle", content);
    layout->addWidget(attentionTitle_);
    attentionTable_ = new QFrame(content);
    attentionTable_->setObjectName("homeTable");
    attention_ = new QVBoxLayout(attentionTable_);
    attention_->setContentsMargins(0, 0, 0, 0);
    attention_->setSpacing(0);
    layout->addWidget(attentionTable_);
    attentionTitle_->hide();
    attentionTable_->hide();

    pinnedTitle_ = label("置顶会话", "sectionTitle", content);
    layout->addWidget(pinnedTitle_);
    pinnedTable_ = new QFrame(content);
    pinnedTable_->setObjectName("homeTable");
    pinned_ = new QVBoxLayout(pinnedTable_);
    pinned_->setContentsMargins(0, 0, 0, 0);
    pinned_->setSpacing(0);
    layout->addWidget(pinnedTable_);
    pinnedTitle_->hide();
    pinnedTable_->hide();

    projectTitle_ = label("项目", "sectionTitle", content);
    layout->addWidget(projectTitle_);
    projectTable_ = new QFrame(content);
    projectTable_->setObjectName("homeTable");
    projects_ = new QVBoxLayout(projectTable_);
    projects_->setContentsMargins(0, 0, 0, 0);
    projects_->setSpacing(0);
    layout->addWidget(projectTable_);

    recentTitle_ = label("最近会话", "sectionTitle", content);
    layout->addWidget(recentTitle_);
    recentTable_ = new QFrame(content);
    recentTable_->setObjectName("homeTable");
    recent_ = new QVBoxLayout(recentTable_);
    recent_->setContentsMargins(0, 0, 0, 0);
    recent_->setSpacing(0);
    layout->addWidget(recentTable_);
    moreRecent_ = new QPushButton(content);
    moreRecent_->setObjectName("workbenchMoreRecent");
    moreRecent_->setProperty("ghost", true);
    moreRecent_->setCursor(Qt::PointingHandCursor);
    moreRecent_->setFocusPolicy(Qt::StrongFocus);
    auto *recentControls = new QHBoxLayout;
    recentControls->setSpacing(6);
    recentControls->addWidget(moreRecent_);
    lessRecent_ = new QPushButton(QString("只看最近 %1 个").arg(initialRecentLimit_), content);
    lessRecent_->setObjectName("workbenchLessRecent");
    lessRecent_->setProperty("ghost", true);
    lessRecent_->setCursor(Qt::PointingHandCursor);
    lessRecent_->setFocusPolicy(Qt::StrongFocus);
    recentControls->addWidget(lessRecent_);
    recentControls->addStretch(1);
    layout->addLayout(recentControls);
    moreRecent_->hide();
    lessRecent_->hide();
    connect(moreRecent_, &QPushButton::clicked, this, [this] {
        focusRecentIndex_ = recentLimit_;
        recentLimit_ += recentPageSize_;
        rebuild(scopedProject_);
    });
    connect(lessRecent_, &QPushButton::clicked, this, [this] {
        if (recentLimit_ <= initialRecentLimit_)
            return;
        recentLimit_ = initialRecentLimit_;
        rebuild(scopedProject_);
        if (moreRecent_->isVisible()) {
            moreRecent_->setFocus(Qt::OtherFocusReason);
            scroll_->ensureWidgetVisible(moreRecent_, 0, 12);
        }
    });
    emptyProject_ = new QFrame(content);
    emptyProject_->setObjectName("workbenchEmptyProjectPanel");
    auto *emptyLayout = new QVBoxLayout(emptyProject_);
    emptyLayout->setContentsMargins(15, 13, 15, 13);
    emptyLayout->setSpacing(5);
    emptyLayout->addWidget(label("此项目还没有会话。", "workbenchEmptyProject", emptyProject_));
    auto *emptyHint = label("点击「新建会话」开始。创建会话不会连接 Antigravity，也不会发送文件。",
                            "workbenchEmptyProjectHint", emptyProject_);
    emptyHint->setWordWrap(true);
    emptyLayout->addWidget(emptyHint);
    emptyProject_->hide();
    layout->addWidget(emptyProject_);
    layout->addStretch(1);
}

void Workbench::setProjectDropActive(bool active)
{
    if (projectDropHint_->property("activeDrop").toBool() == active)
        return;
    projectDropHint_->setProperty("activeDrop", active);
    projectDropHint_->setVisible(active || scopedProject_.isEmpty());
    projectDropHint_->style()->unpolish(projectDropHint_);
    projectDropHint_->style()->polish(projectDropHint_);
    projectDropHint_->update();
}

void Workbench::dragEnterEvent(QDragEnterEvent *event)
{
    dragMoveEvent(event);
}

void Workbench::dragMoveEvent(QDragMoveEvent *event)
{
    const bool accepted = !projectFolder(event).isEmpty();
    setProjectDropActive(accepted);
    if (!accepted) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void Workbench::dragLeaveEvent(QDragLeaveEvent *event)
{
    setProjectDropActive(false);
    event->accept();
}

void Workbench::dropEvent(QDropEvent *event)
{
    setProjectDropActive(false);
    const auto path = projectFolder(event);
    if (path.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit projectFolderDropped(path);
}

void Workbench::hideEvent(QHideEvent *event)
{
    setProjectDropActive(false);
    QWidget::hideEvent(event);
}

void Workbench::setFirstRun(bool firstRun)
{
    if (firstRun_ == firstRun)
        return;
    firstRun_ = firstRun;
    for (auto *item : {static_cast<QWidget *>(headingTitle_), static_cast<QWidget *>(headingDescription_),
                       static_cast<QWidget *>(openProject_), static_cast<QWidget *>(projectDropHint_),
                       static_cast<QWidget *>(headingPath_)})
        heading_->removeWidget(item);

    headingDescription_->setVisible(firstRun);
    projectDropHint_->setProperty("openingDrop", firstRun);
    projectDropHint_->setText(firstRun ? "或将本地文件夹拖到这里" : "拖入文件夹以打开项目");
    projectDropHint_->setAlignment(firstRun ? Qt::AlignCenter : Qt::AlignLeft | Qt::AlignVCenter);
    projectDropHint_->style()->unpolish(projectDropHint_);
    projectDropHint_->style()->polish(projectDropHint_);
    heading_->setContentsMargins(0, firstRun ? 36 : 0, 0, 0);
    heading_->setColumnStretch(0, firstRun ? 0 : 1);
    heading_->setColumnStretch(2, firstRun ? 1 : 0);
    if (firstRun) {
        heading_->addWidget(headingTitle_, 0, 0, 1, 3);
        heading_->addWidget(headingDescription_, 1, 0, 1, 3);
        heading_->setRowMinimumHeight(2, 7);
        heading_->addWidget(openProject_, 3, 0, Qt::AlignLeft);
        heading_->addWidget(projectDropHint_, 4, 0, 1, 3);
    } else {
        heading_->setRowMinimumHeight(2, 0);
        heading_->addWidget(headingTitle_, 0, 0);
        heading_->addWidget(projectDropHint_, 0, 1, Qt::AlignVCenter);
        heading_->addWidget(openProject_, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
        heading_->addWidget(headingPath_, 1, 0, 1, 3);
    }
}

void Workbench::rebuild(const QString &project)
{
    // Copy before updating scopedProject_: the pager passes it by reference.
    const auto wantedScope = project;
    const auto currentProject = controller_.projects().value(wantedScope);
    const auto newScope = currentProject.root.isEmpty() ? QString() : wantedScope;
    if (newScope != scopedProject_) {
        recentLimit_ = initialRecentLimit_;
        focusRecentIndex_ = -1;
    }
    scopedProject_ = newScope;
    const bool scoped = !scopedProject_.isEmpty();
    // Background navigation updates replace row widgets. Keep the keyboard
    // target by identity, even when the row moves or two titles are identical.
    QString focusedProject, focusedThread;
    if (auto *focused = QApplication::focusWidget(); focused && isAncestorOf(focused)) {
        focusedProject = focused->property("workbenchProjectId").toString();
        focusedThread = focused->property("workbenchThreadId").toString();
    }
    QPushButton *replacement = nullptr;
    QList<QPushButton *> pinnedButtons, projectButtons, attentionButtons, recentButtons;
    clear(projects_);
    clear(pinned_);
    clear(attention_);
    clear(recent_);
    auto ordered = controller_.projects().values();
    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
        return projectName(a).localeAwareCompare(projectName(b)) < 0;
    });
    QList<const Thread *> threads;
    for (const auto &thread : controller_.threads()) {
        if (!thread.archived && (!scoped || thread.project == scopedProject_))
            threads << &thread;
    }
    std::sort(threads.begin(), threads.end(), [](const auto *a, const auto *b) { return a->updated > b->updated; });

    setFirstRun(ordered.isEmpty());
    headingTitle_->setText(scoped ? projectName(currentProject) : (firstRun_ ? "从项目开始" : "工作台"));
    headingPath_->setText(scoped ? displayPath(currentProject.root) : QString());
    headingPath_->setAccessibleName(scoped ? currentProject.root : QString());
    headingPath_->setToolTip(scoped ? "<p>" + QDir::toNativeSeparators(currentProject.root).toHtmlEscaped() + "</p>"
                                    : QString());
    headingPath_->setVisible(scoped);
    projectDropHint_->setVisible(!scoped || projectDropHint_->property("activeDrop").toBool());
    openProject_->setText(scoped ? "新建会话" : "打开项目");
    openProject_->setAccessibleDescription(scoped ? "在当前项目里新建会话" : QString());

    const bool showProjects = !scoped && !ordered.isEmpty();
    projectTitle_->setVisible(showProjects);
    projectTable_->setVisible(showProjects);
    if (showProjects) {
        for (const auto &item : ordered) {
            const auto name = projectName(item);
            auto *button = row(projectTable_, projects_, name, 52);
            projectButtons.append(button);
            button->setProperty("workspaceRow", true);
            button->setProperty("workbenchProjectId", item.id);
            if (!focusedProject.isEmpty() && focusedProject == item.id)
                replacement = button;
            button->setToolTip(item.root);
            auto *layout = new QHBoxLayout(button);
            layout->setContentsMargins(10, 0, 9, 0);
            layout->setSpacing(11);
            auto *tile = iconLabel(Icon::Folder, button, 18);
            tile->setFixedSize(23, 30);
            layout->addWidget(tile);
            auto *details = new QVBoxLayout;
            details->setSpacing(2);
            details->addWidget(label(name, "homeProjectName", button, true));
            details->addWidget(label(displayPath(item.root), "homePath", button, true));
            layout->addLayout(details, 3);

            int count = 0;
            int running = 0;
            const Thread *last = nullptr;
            for (const auto *thread : threads) {
                if (thread->project != item.id)
                    continue;
                if (!last)
                    last = thread;
                ++count;
                if (controller_.runtime(thread->id).busy())
                    ++running;
            }
            if (last)
                layout->addWidget(label(last->title, "homeMuted", button, true), 2);
            layout->addWidget(label(running ? QString("%1 项运行中").arg(running) : QString("%1 个会话").arg(count),
                                    "homeMuted", button));
            layout->addWidget(iconLabel(Icon::Chevron, button, 13));
            connect(button, &QPushButton::clicked, this, [this, id = item.id] { emit projectSelected(id); });
        }
    }

    const bool hasPinned = std::any_of(threads.cbegin(), threads.cend(),
                                       [](const auto *thread) { return thread->pinned; });
    pinnedTitle_->setVisible(hasPinned);
    pinnedTable_->setVisible(hasPinned);
    recentTitle_->setText("最近会话");
    // Do not let a newer conversation push an unresolved issue out of sight.
    // A pinned conversation is already easy to find and only appears once.
    QHash<QString, SessionRowStatus> statuses;
    qsizetype totalAttention = 0;
    qsizetype totalRecent = 0;
    for (const auto *thread : threads) {
        const auto status = sessionNavigationStatus(*thread, controller_.runtime(thread->id));
        statuses.insert(thread->id, status);
        if (!thread->pinned) {
            const bool actionable = needsAttention(status);
            if (actionable)
                ++totalAttention;
            else
                ++totalRecent;
        }
    }
    attentionTitle_->setText(QString("需要处理 · %1").arg(totalAttention));
    attentionTitle_->setVisible(totalAttention > 0);
    attentionTable_->setVisible(totalAttention > 0);
    recentTitle_->setVisible(totalRecent > 0);
    recentTable_->setVisible(totalRecent > 0);
    const auto remaining = totalRecent - recentLimit_;
    moreRecent_->setVisible(remaining > 0);
    const bool showLess = recentLimit_ > initialRecentLimit_ && totalRecent > initialRecentLimit_;
    lessRecent_->setVisible(showLess);
    if (remaining > 0)
        moreRecent_->setText(QString("显示更早的会话（还剩 %1 个）").arg(remaining));
    emptyProject_->setVisible(scoped && threads.isEmpty());
    const auto &allProjects = controller_.projects();
    QHash<QString, int> projectNames, projectParents;
    const auto parentAndName = [](const Project &item) {
        const auto parent = QFileInfo(QFileInfo(item.root).absolutePath()).fileName();
        return parent.isEmpty() ? displayPath(item.root) : parent + "/" + projectName(item);
    };
    if (!scoped) {
        for (const auto &item : allProjects) {
            ++projectNames[projectName(item).toCaseFolded()];
            ++projectParents[parentAndName(item).toCaseFolded()];
        }
    }
    QPushButton *firstNewRecent = nullptr;
    qsizetype recentCount = 0;
    for (const auto *thread : threads) {
        const auto status = statuses.value(thread->id);
        const bool actionable = !thread->pinned && needsAttention(status);
        if (!thread->pinned && !actionable) {
            if (recentCount >= recentLimit_)
                continue;
            ++recentCount;
        }
        auto *table = thread->pinned ? pinnedTable_ : (actionable ? attentionTable_ : recentTable_);
        auto *section = thread->pinned ? pinned_ : (actionable ? attention_ : recent_);
        const auto &state = status.text;
        const auto time = thread->updated.isValid() ? recentTime(thread->updated) : QString();
        const auto workspace = allProjects.value(thread->project);
        const auto workspaceName = projectName(workspace);
        const bool duplicateWorkspaceName = projectNames.value(workspaceName.toCaseFolded()) > 1;
        QString context;
        bool fullPath = false;
        if (!scoped && !workspace.root.isEmpty()) {
            context = duplicateWorkspaceName ? parentAndName(workspace) : workspaceName;
            if (duplicateWorkspaceName && projectParents.value(context.toCaseFolded()) > 1) {
                context = displayPath(workspace.root);
                fullPath = true;
            }
        }
        const auto updated = thread->updated.isValid()
            ? QString("最近更新：") + thread->updated.toLocalTime().toString("yyyy年M月d日 HH:mm") : QString();
        const auto accessible = state.isEmpty() ? thread->title : thread->title + "，" + state;
        const bool hasSecondary = !context.isEmpty() || (!state.isEmpty() && !time.isEmpty());
        auto *button = row(table, section, accessible, hasSecondary ? 47 : 40);
        (thread->pinned ? pinnedButtons : (actionable ? attentionButtons : recentButtons)).append(button);
        button->setObjectName(thread->pinned ? "workbenchPinnedRow"
                                            : (actionable ? "workbenchAttentionRow" : "workbenchRecentRow"));
        button->setProperty("workbenchThreadId", thread->id);
        if (!focusedThread.isEmpty() && focusedThread == thread->id)
            replacement = button;
        if (!thread->pinned && !actionable && recentCount - 1 == focusRecentIndex_)
            firstNewRecent = button;
        QStringList details;
        if (!context.isEmpty())
            details << ("项目：" + workspace.root);
        if (!updated.isEmpty())
            details << updated;
        button->setAccessibleDescription(details.join("，"));
        button->setToolTip((QStringList{accessible} + details).join('\n'));
        auto *layout = new QHBoxLayout(button);
        layout->setContentsMargins(10, 0, 11, 0);
        layout->setSpacing(10);
        layout->addWidget(iconLabel(Icon::Chat, button, 15));

        auto *identity = new QVBoxLayout;
        identity->setSpacing(2);
        identity->addWidget(label(thread->title, "homeRecentName", button, true));
        if (!context.isEmpty()) {
            auto *workspaceLabel = label(context, "homeRecentProject", button, true);
            workspaceLabel->setProperty("projectPath", fullPath);
            identity->addWidget(workspaceLabel);
        }
        layout->addLayout(identity, 1);

        auto *meta = new QVBoxLayout;
        meta->setSpacing(2);
        auto *metadata = label(state.isEmpty() ? time : state, "homeRecentState", button);
        metadata->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        metadata->setProperty("tone", status.tone);
        meta->addWidget(metadata);
        if (!state.isEmpty() && !time.isEmpty()) {
            auto *when = label(time, "homeRecentTime", button);
            when->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            meta->addWidget(when);
        }
        layout->addLayout(meta);
        connect(button, &QPushButton::clicked, this, [this, id = thread->id] { emit threadSelected(id); });
    }

    auto *previous = openProject_;
    for (const auto *group : {&attentionButtons, &pinnedButtons, &projectButtons, &recentButtons}) {
        for (auto *button : *group) {
            QWidget::setTabOrder(previous, button);
            previous = button;
        }
    }
    if (remaining > 0) {
        QWidget::setTabOrder(previous, moreRecent_);
        previous = moreRecent_;
    }
    if (showLess)
        QWidget::setTabOrder(previous, lessRecent_);
    focusRecentIndex_ = -1;
    if (auto *target = firstNewRecent ? firstNewRecent : replacement) {
        // A newly added layout item may not have received its deferred show yet.
        target->parentWidget()->show();
        target->show();
        target->setFocus();
        if (firstNewRecent)
            scroll_->ensureWidgetVisible(target, 0, 12);
    } else if (!focusedProject.isEmpty() || !focusedThread.isEmpty()) {
        openProject_->setFocus();
    }
}

}

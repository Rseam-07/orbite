#include "review_panel.h"
#include "jobs.h"
#include "theme.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QShortcut>
#include <QSplitter>
#include <QStyle>
#include <QSyntaxHighlighter>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QUrl>
#include <algorithm>
#include <limits>

namespace orbite {
namespace {

// Keep long Git branch names and diagnostics from shrinking the patch viewport.
class ReviewSummaryLabel final : public QLabel {
public:
    explicit ReviewSummaryLabel(QWidget *parent) : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setFont(font());
        const auto area = contentsRect();
        const auto line = fontMetrics().elidedText(text().simplified(), Qt::ElideMiddle, area.width());
        style()->drawItemText(&painter, area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                              palette(), isEnabled(), line, QPalette::WindowText);
    }
};

struct LoadedPatch {
    QString text;
    QByteArray fingerprint;
};

class DiffColors : public QSyntaxHighlighter {
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

protected:
    void highlightBlock(const QString &line) override
    {
        const auto c = colors();
        QColor foreground = c.text;
        if (line.startsWith('+') && !line.startsWith("+++"))
            foreground = c.added;
        else if (line.startsWith('-') && !line.startsWith("---"))
            foreground = c.removed;
        else if (line.startsWith("@@") || line.startsWith("diff ") || line.startsWith("index "))
            foreground = c.muted;
        QTextCharFormat style;
        style.setForeground(foreground);
        setFormat(0, line.size(), style);
    }
};

QRegularExpressionMatch matchHunk(const QString &line)
{
    static const QRegularExpression pattern(R"(^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@(?: |$))");
    return pattern.match(line);
}

int referenceLine(const QTextBlock &target)
{
    // Git coordinates on the new side do not advance for deletions.
    auto header = target;
    QRegularExpressionMatch match;
    for (; header.isValid(); header = header.previous()) {
        const auto text = header.text();
        match = matchHunk(text);
        if (match.hasMatch())
            break;
        if (text.startsWith("diff "))
            return 0;
    }
    if (!header.isValid())
        return 0;
    bool startOk = false;
    bool countOk = true;
    const auto start = match.captured(1).toInt(&startOk);
    auto remaining = match.capturedLength(2) ? match.captured(2).toInt(&countOk) : 1;
    if (!startOk || !countOk || start <= 0 || remaining <= 0)
        return 0;
    qint64 line = start;
    for (auto block = header.next(); block.isValid(); block = block.next()) {
        const auto text = block.text();
        if (!text.isEmpty() && (text[0] == '+' || text[0] == ' ')) {
            if (!remaining-- || line > std::numeric_limits<int>::max())
                return 0;
            if (block == target || (target == header && text[0] == '+'))
                return int(line);
            ++line;
        } else if (block == target || (!text.startsWith('-') && !text.startsWith("\\ "))) {
            // Unknown rows, another hunk/header and deleted rows are file-level.
            return 0;
        }
    }
    return 0;
}

class HunkNavigation : public QWidget {
public:
    HunkNavigation(QPlainTextEdit *patch, QWidget *parent)
        : QWidget(parent), patch_(patch)
    {
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);
        counter_ = new QLabel(this);
        counter_->setObjectName("hunkCounter");
        counter_->setProperty("muted", true);
        row->addWidget(counter_, 1);
        previous_ = button("↑", "上一个差异块", "previousHunk", Qt::Key_Up);
        next_ = button("↓", "下一个差异块", "nextHunk", Qt::Key_Down);
        row->addWidget(previous_);
        row->addWidget(next_);
        connect(patch_, &QPlainTextEdit::textChanged, this, [this] {
            starts_.clear();
            for (auto line = patch_->document()->firstBlock(); line.isValid(); line = line.next()) {
                if (matchHunk(line.text()).hasMatch())
                    starts_ << line.blockNumber();
            }
            setVisible(!starts_.isEmpty());
            updatePosition();
        });
        connect(patch_, &QPlainTextEdit::cursorPositionChanged, this, &HunkNavigation::updatePosition);
        hide();
    }

private:
    QPushButton *button(const QString &glyph, const QString &name, const QString &object, Qt::Key key)
    {
        auto *control = new QPushButton(glyph, this);
        control->setObjectName(object);
        control->setAccessibleName(name);
        control->setProperty("ghost", true);
        control->setProperty("small", true);
        const QKeySequence chord(Qt::ALT | key);
        control->setToolTip(name + " · " + chord.toString(QKeySequence::NativeText));
        auto *shortcut = new QShortcut(chord, patch_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, control, &QPushButton::click);
        connect(control, &QPushButton::clicked, this, [this, key] {
            const int current = patch_->textCursor().blockNumber();
            const auto first = starts_.cbegin();
            const auto last = starts_.cend();
            auto target = key == Qt::Key_Up ? std::lower_bound(first, last, current) :
                                                std::upper_bound(first, last, current);
            if (key == Qt::Key_Up) {
                if (target == first)
                    return;
                --target;
            } else if (target == last) {
                return;
            }
            patch_->setTextCursor(QTextCursor(patch_->document()->findBlockByNumber(*target)));
            patch_->centerCursor();
            patch_->setFocus(Qt::ShortcutFocusReason);
        });
        return control;
    }

    void updatePosition()
    {
        const int current = patch_->textCursor().blockNumber();
        const auto first = starts_.cbegin();
        const auto last = starts_.cend();
        const auto after = std::upper_bound(first, last, current);
        const auto active = after - first;
        counter_->setText(active ? QString("差异块 %1 / %2").arg(active).arg(starts_.size())
                                 : QString("共 %1 个差异块").arg(starts_.size()));
        counter_->setAccessibleName(active ? QString("第 %1 个差异块，共 %2 个").arg(active).arg(starts_.size())
                                           : counter_->text());
        previous_->setEnabled(first != std::lower_bound(first, last, current));
        next_->setEnabled(after != last);
    }

    QPlainTextEdit *patch_;
    QList<int> starts_;
    QLabel *counter_ = nullptr;
    QPushButton *previous_ = nullptr;
    QPushButton *next_ = nullptr;
};

QPlainTextEdit *reader(const QString &name, QWidget *parent)
{
    auto *edit = new QPlainTextEdit(parent);
    edit->setObjectName(name);
    edit->setReadOnly(true);
    return edit;
}

class ReviewFilter : public QLineEdit {
public:
    ReviewFilter(const QString &name, QListWidget *files, QPlainTextEdit *diff, QWidget *parent)
        : QLineEdit(parent), files_(files), diff_(diff)
    {
        setObjectName(name);
        setPlaceholderText("筛选文件名或路径");
        setAccessibleName("筛选变更文件");
        setToolTip("↑ ↓ 选择匹配文件，Enter 查看差异，Esc 清除筛选");
        setAccessibleDescription(toolTip());
        setClearButtonEnabled(true);
        auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        escape->setContext(Qt::WidgetShortcut);
        connect(escape, &QShortcut::activated, this, &QLineEdit::clear);
    }

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        const auto key = event->key();
        if ((event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                if (const auto *item = files_->currentItem(); item && !item->isHidden())
                    diff_->setFocus(Qt::ShortcutFocusReason);
                event->accept();
                return;
            }
            if (key == Qt::Key_Up || key == Qt::Key_Down) {
                const int step = key == Qt::Key_Up ? -1 : 1;
                const int current = files_->currentRow();
                const int start = current >= 0 ? current + step :
                                  step > 0 ? 0 : files_->count() - 1;
                for (int row = start; row >= 0 && row < files_->count(); row += step) {
                    auto *item = files_->item(row);
                    if (!item->isHidden()) {
                        files_->setCurrentRow(row);
                        files_->scrollToItem(item);
                        break;
                    }
                }
                event->accept();
                return;
            }
        }
        QLineEdit::keyPressEvent(event);
    }

private:
    QListWidget *files_;
    QPlainTextEdit *diff_;
};

QLabel *addFilterRow(QVBoxLayout *layout, QLineEdit *filter, const char *name, QWidget *parent)
{
    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    row->addWidget(filter, 1);
    auto *count = new QLabel(parent);
    count->setObjectName(name);
    count->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    count->hide();
    row->addWidget(count);
    layout->addLayout(row);
    return count;
}

void showFilterCount(QLabel *count, bool visible, int matches, int total)
{
    if (visible) {
        const auto detail = QString("匹配 %1 项，共 %2 项文件").arg(matches).arg(total);
        count->setText(QString("%1 / %2").arg(matches).arg(total));
        count->setAccessibleName(detail);
        count->setToolTip(detail);
    }
    count->setVisible(visible);
}

int selectFiltered(QListWidget *list, const QString &query, const QString &preferred)
{
    const QSignalBlocker blocked(list);
    int first = -1;
    int selected = -1;
    int matches = 0;
    for (int index = 0; index < list->count(); ++index) {
        auto *row = list->item(index);
        const auto path = row->data(Qt::UserRole).toString();
        const bool show = path.contains(query, Qt::CaseInsensitive);
        row->setHidden(!show);
        if (show) {
            if (first < 0)
                first = index;
            if (path == preferred)
                selected = index;
            ++matches;
        }
    }
    list->setCurrentRow(selected >= 0 ? selected : first);
    return matches;
}


}

ReviewPanel::ReviewPanel(Controller &controller, QWidget *parent)
    : QWidget(parent), controller_(controller)
{
    setObjectName("reviewPanel");
    setMinimumWidth(340);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 15, 16, 13);
    layout->setSpacing(11);
    auto *heading = new QHBoxLayout;
    auto *label = new QLabel("变更审阅", this);
    label->setObjectName("reviewTitle");
    auto *refreshButton = new QPushButton(this);
    auto *closeButton = new QPushButton(this);
    refreshButton->setObjectName("refreshReview");
    refreshButton->setAccessibleName("刷新审阅");
    refreshButton->setToolTip("刷新审阅");
    closeButton->setAccessibleName("收起审阅");
    closeButton->setToolTip("收起审阅");
    setLineIcon(refreshButton, Icon::Refresh);
    setLineIcon(closeButton, Icon::Close);
    refreshButton->setProperty("ghost", true);
    closeButton->setProperty("ghost", true);
    refreshButton->setProperty("small", true);
    closeButton->setProperty("small", true);
    heading->addWidget(label, 1);
    heading->addWidget(refreshButton);
    heading->addWidget(closeButton);
    layout->addLayout(heading);

    tabs_ = new QTabWidget(this);
    auto *workspace = new QWidget(tabs_);
    auto *workspaceLayout = new QVBoxLayout(workspace);
    workspaceLayout->setContentsMargins(0, 8, 0, 0);
    summary_ = new ReviewSummaryLabel(workspace);
    summary_->setObjectName("reviewSummary");
    workspaceLayout->addWidget(summary_);
    auto *split = new QSplitter(Qt::Vertical, workspace);
    files_ = new QListWidget(split);
    files_->setObjectName("changedFiles");
    files_->setAccessibleName("Git 工作区变更文件");
    files_->setTextElideMode(Qt::ElideMiddle);
    files_->setMinimumHeight(40);
    files_->setMaximumHeight(175);
    patch_ = reader("gitPatch", split);
    patch_->setAccessibleName("Git 工作区差异");
    patch_->setLineWrapMode(QPlainTextEdit::NoWrap);
    auto monospace = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monospace.setPointSize(11);
    patch_->setFont(monospace);
    highlighter_ = new DiffColors(patch_->document());
    split->setChildrenCollapsible(false);
    split->setSizes({112, 420});
    workspaceSearch_ = new ReviewFilter("workspaceFilter", files_, patch_, workspace);
    workspaceMatches_ = addFilterRow(workspaceLayout, workspaceSearch_, "workspaceReviewMatches", workspace);
    workspaceLayout->addWidget(split, 1);
    setTabOrder(workspaceSearch_, files_);
    setTabOrder(files_, patch_);
    workspaceLayout->addWidget(new HunkNavigation(patch_, workspace));
    auto *actions = new QHBoxLayout;
    reference_ = new QPushButton("引用到草稿", this);
    reference_->setObjectName("insertReviewReference");
    reference_->setToolTip("引用当前行；在差异块标题上引用第一处新增行，没有对应行时仅引用文件。");
    export_ = new QPushButton("导出补丁", this);
    apply_ = new QPushButton("应用到项目", this);
    apply_->setProperty("primary", true);
    actions->addWidget(reference_);
    actions->addStretch();
    actions->addWidget(export_);
    actions->addWidget(apply_);
    workspaceLayout->addLayout(actions);
    reveal_ = new QPushButton("显示工作树目录", workspace);
    reveal_->setProperty("ghost", true);
    setLineIcon(reveal_, Icon::Folder);
    workspaceLayout->addWidget(reveal_);
    tabs_->addTab(workspace, "工作区");

    auto *session = new QWidget(tabs_);
    auto *sessionLayout = new QVBoxLayout(session);
    sessionLayout->setContentsMargins(0, 8, 0, 0);
    auto *sessionSplit = new QSplitter(Qt::Vertical, session);
    changes_ = new QListWidget(sessionSplit);
    changes_->setTextElideMode(Qt::ElideMiddle);
    sessionDiff_ = reader("sessionDiff", sessionSplit);
    sessionDiff_->setFont(monospace);
    sessionSplit->setChildrenCollapsible(false);
    sessionSplit->setSizes({145, 360});
    sessionSearch_ = new ReviewFilter("sessionFilter", changes_, sessionDiff_, session);
    sessionMatches_ = addFilterRow(sessionLayout, sessionSearch_, "sessionReviewMatches", session);
    sessionLayout->addWidget(sessionSplit, 1);
    sessionViewMode_ = new QComboBox(session);
    sessionViewMode_->setObjectName("sessionDiffViewMode");
    sessionViewMode_->setAccessibleName("会话变更显示方式");
    sessionViewMode_->addItem("前后一起看", "both");
    sessionViewMode_->addItem("只看变更前", "before");
    sessionViewMode_->addItem("只看变更后", "after");
    sessionLayout->addWidget(sessionViewMode_, 0, Qt::AlignLeft);
    connect(sessionViewMode_, &QComboBox::currentIndexChanged, this, [this] { setSessionDiff(); });
    setTabOrder(sessionSearch_, changes_);
    setTabOrder(changes_, sessionDiff_);
    setTabOrder(sessionDiff_, sessionViewMode_);
    tabs_->addTab(session, "会话变更");

    auto *activityPage = new QWidget(tabs_);
    auto *activityLayout = new QVBoxLayout(activityPage);
    activityLayout->setContentsMargins(0, 8, 0, 0);
    auto *activityHeader = new QHBoxLayout;
    activityScope_ = new QLabel("本会话", activityPage);
    activityScope_->setObjectName("activityScope");
    activityAll_ = new QPushButton("查看整个会话", activityPage);
    activityAll_->setObjectName("activityShowAll");
    activityAll_->setProperty("ghost", true);
    activityAll_->setProperty("small", true);
    activityAll_->hide();
    activityHeader->addWidget(activityScope_);
    activityHeader->addStretch();
    activityHeader->addWidget(activityAll_);
    activityLayout->addLayout(activityHeader);
    activity_ = new QTextBrowser(activityPage);
    activity_->setObjectName("activityText");
    activity_->setAccessibleName("会话计划与工具状态");
    activity_->setOpenLinks(false);
    activity_->setFocusPolicy(Qt::StrongFocus);
    activity_->setPlaceholderText("会话开始后，这里会显示计划和工具状态。");
    activity_->document()->setDocumentMargin(5);
    activityLayout->addWidget(activity_, 1);
    tabs_->addTab(activityPage, "计划与工具");
    connect(activityAll_, &QPushButton::clicked, this, [this] {
        showActivity(0);
        focusActivity(); // The "show all" button hides itself.
    });
    auto *closeActivity = new QShortcut(QKeySequence(Qt::Key_Escape), activityPage);
    closeActivity->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeActivity, &QShortcut::activated, this, &ReviewPanel::dismissed);
    layout->addWidget(tabs_, 1);

    connect(refreshButton, &QPushButton::clicked, this, &ReviewPanel::refresh);
    connect(closeButton, &QPushButton::clicked, this, &ReviewPanel::dismissed);
    connect(files_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0)
            workspaceFilters_[id_].selection = files_->item(row)->data(Qt::UserRole).toString();
        loadFile(row);
    });
    connect(changes_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0)
            sessionFilters_[id_].selection = changes_->item(row)->data(Qt::UserRole).toString();
        setSessionDiff();
    });
    connect(workspaceSearch_, &QLineEdit::textChanged, this, [this](const QString &text) {
        workspaceFilters_[id_].text = text;
        filterWorkspace();
    });
    connect(sessionSearch_, &QLineEdit::textChanged, this, [this](const QString &text) {
        sessionFilters_[id_].text = text;
        filterSession();
    });
    connect(tabs_, &QTabWidget::currentChanged, this, &ReviewPanel::updateActivity);
    connect(reference_, &QPushButton::clicked, this, &ReviewPanel::findReference);
    connect(export_, &QPushButton::clicked, this, [this] { buildDelivery(Delivery::Export); });
    connect(apply_, &QPushButton::clicked, this, [this] { buildDelivery(Delivery::Apply); });
    connect(reveal_, &QPushButton::clicked, this, &ReviewPanel::reveal);
    bind({});
}

void ReviewPanel::bind(const QString &id)
{
    id_ = id;
    activityTurn_ = 0;
    renderedActivityTurn_ = 0;
    activityRows_.clear();
    activity_->clear();
    activityDirty_ = true;
    review_ = {};
    workspaceLoaded_ = false;
    workspaceMatches_->hide();
    refreshing_ = false;
    patchReady_ = false;
    ++refreshSequence_;
    ++fileSequence_;
    files_->clear();
    patchPositions_.clear();
    clearPatch();
    changes_->clear();
    sessionPaths_.clear();
    sessionDiff_->clear();
    {
        const QSignalBlocker blockWorkspace(workspaceSearch_);
        const QSignalBlocker blockSession(sessionSearch_);
        const QSignalBlocker blockMode(sessionViewMode_);
        sessionViewMode_->setCurrentIndex(0);
        workspaceSearch_->setText(workspaceFilters_.value(id).text);
        sessionSearch_->setText(sessionFilters_.value(id).text);
    }
    setWorkspaceSummary(id_.isEmpty() ? "选择一个会话以查看变更。" : "点击刷新查看工作区。");
    filterSession();
    updateActivity();
    updateActions();
    if (isVisible() && !id_.isEmpty())
        refresh();
}

void ReviewPanel::setWorkspaceSummary(const QString &text)
{
    summary_->setText(text);
    // Tooltips recognize HTML automatically. Always show the branch or diagnostic literally.
    summary_->setToolTip(Qt::mightBeRichText(text) ?
                         "<qt>" + text.toHtmlEscaped() + "</qt>" : text);
}

void ReviewPanel::refresh()
{
    if (id_.isEmpty())
        return;
    const auto id = id_;
    const auto generation = ++refreshSequence_;
    ++fileSequence_;
    refreshing_ = true;
    workspaceLoaded_ = false;
    workspaceMatches_->hide();
    patchReady_ = false;
    updateActions();
    try {
        const auto scope = controller_.scopeFor(id);
        const auto path = controller_.profileDirectory();
        const auto isolated = controller_.thread(id)->isolated;
        setWorkspaceSummary("正在读取 Git 状态…");
        runJob(this, [scope, path, id, isolated] {
            const auto active = openScope(scope.root, path, id, isolated, false);
            return readReview(active);
        }, [this, generation](const JobResult<Review> &result) {
            if (generation != refreshSequence_)
                return;
            refreshing_ = false;
            workspaceLoaded_ = result.value.has_value();
            {
                const QSignalBlocker block(files_);
                files_->clear();
                review_ = result.value.value_or(Review{});
                for (const auto &change : std::as_const(review_.files)) {
                    const auto &status = change.status;
                    // Unmerged index pairs take precedence over ordinary adds and deletes.
                    const bool unmerged = status == "DD" || status == "AU" || status == "UD" ||
                                          status == "UA" || status == "DU" || status == "AA" || status == "UU";
                    const auto kind = unmerged ? QString("冲突") :
                                      status == "??" || status.contains('A') ? QString("新增") :
                                      status.contains('D') ? QString("删除") : QString("修改");
                    auto *item = new QListWidgetItem(kind + "  " + change.path, files_);
                    item->setData(Qt::UserRole, change.path);
                    item->setToolTip(change.path);
                }
            }
            setWorkspaceSummary(result.value ? QString("%1  ·  %2 个变更").arg(review_.branch).arg(review_.files.size())
                                             : result.error);
            filterWorkspace(true);
        });
    } catch (const Failure &error) {
        refreshing_ = false;
        rememberPatchPosition();
        clearPatch();
        review_ = {};
        {
            const QSignalBlocker block(files_);
            files_->clear();
        }
        filterWorkspace();
        setWorkspaceSummary(error.text);
    }
    updateActivity();
    updateActions();
}

void ReviewPanel::filterWorkspace(bool reload)
{
    const auto filter = workspaceFilters_.value(id_);
    const auto query = filter.text.trimmed();
    const auto matches = selectFiltered(files_, query, filter.selection);
    showFilterCount(workspaceMatches_, workspaceLoaded_ && !query.isEmpty(), matches, files_->count());
    files_->setMaximumHeight(qBound(43, matches * 32 + 8, 175));
    const auto row = files_->currentRow();
    if (row < 0) {
        ++fileSequence_;
        patchReady_ = false;
        rememberPatchPosition();
        clearPatch();
        if (refreshing_)
            patch_->setPlaceholderText("正在读取 Git 状态…");
        else if (!workspaceLoaded_ && !id_.isEmpty())
            patch_->setPlaceholderText("未读取到工作区状态，无法查看差异。请尝试刷新。");
        else
            patch_->setPlaceholderText(query.isEmpty() ? "没有可审阅的改动。" : "没有匹配的文件。");
    } else if (reload || patchPath_ != files_->item(row)->data(Qt::UserRole).toString()) {
        loadFile(row);
    }
    updateActions();
}

void ReviewPanel::filterSession()
{
    const auto filter = sessionFilters_.value(id_);
    const auto query = filter.text.trimmed();
    const auto matches = selectFiltered(changes_, query, filter.selection);
    showFilterCount(sessionMatches_, !id_.isEmpty() && !query.isEmpty(), matches, changes_->count());
    setSessionDiff();
}

void ReviewPanel::rememberPatchPosition()
{
    if (patchPath_.isEmpty() || patchFingerprint_.isEmpty())
        return;
    patchPositions_.insert(patchPath_, new PatchPosition{
        patchFingerprint_, patch_->textCursor().position(),
        patch_->verticalScrollBar()->value(), patch_->horizontalScrollBar()->value()
    });
}

void ReviewPanel::clearPatch()
{
    patch_->clear();
    patchPath_.clear();
    patchFingerprint_.clear();
}

void ReviewPanel::loadFile(int row)
{
    const auto generation = ++fileSequence_;
    patchReady_ = false;
    updateActions();
    if (row < 0 || row >= review_.files.size()) {
        rememberPatchPosition();
        clearPatch();
        return;
    }
    const auto id = id_;
    const auto change = review_.files[row];
    if (patchPath_ != change.path) {
        rememberPatchPosition();
        clearPatch();
        patchPath_ = change.path;
    }
    patch_->setPlaceholderText("正在读取差异…");
    if (refreshing_)
        return;
    try {
        const auto scope = controller_.scopeFor(id);
        const auto path = controller_.profileDirectory();
        const auto isolated = controller_.thread(id)->isolated;
        runJob(this, [scope, path, id, isolated, change] {
            auto text = readPatch(openScope(scope.root, path, id, isolated, false), change);
            auto fingerprint = QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256);
            return LoadedPatch{std::move(text), std::move(fingerprint)};
        }, [this, generation](const JobResult<LoadedPatch> &result) {
            if (generation != fileSequence_)
                return;
            patchReady_ = result.value && !result.value->text.isEmpty();
            if (patchReady_) {
                if (patchFingerprint_ != result.value->fingerprint) {
                    const bool entering = patchFingerprint_.isEmpty();
                    patchFingerprint_ = result.value->fingerprint;
                    patch_->setPlainText(result.value->text);
                    const auto *saved = entering ? patchPositions_.object(patchPath_) : nullptr;
                    // A character offset and scroll position only belong to this exact patch.
                    if (saved && saved->fingerprint == patchFingerprint_) {
                        QTextCursor cursor(patch_->document());
                        cursor.setPosition(qBound(0, saved->cursor, patch_->document()->characterCount() - 1));
                        patch_->setTextCursor(cursor);
                        patch_->verticalScrollBar()->setValue(saved->verticalScroll);
                        patch_->horizontalScrollBar()->setValue(saved->horizontalScroll);
                    }
                }
            } else {
                rememberPatchPosition();
                clearPatch();
                patch_->setPlaceholderText(result.value ? "没有可显示的文本差异。" : result.error);
            }
            updateActions();
        });
    } catch (const Failure &error) {
        rememberPatchPosition();
        clearPatch();
        patch_->setPlaceholderText(error.text);
    }
}

void ReviewPanel::updateActivity()
{
    const auto *thread = controller_.thread(id_);
    if (tabs_->currentIndex() == 1) {
        const auto paths = thread ? thread->diffs.keys() : QStringList{};
        if (sessionPaths_ != paths) {
            sessionPaths_ = paths;
            const QSignalBlocker blocked(changes_);
            changes_->clear();
            for (const auto &path : paths) {
                auto *row = new QListWidgetItem(path, changes_);
                row->setData(Qt::UserRole, path);
                row->setToolTip(path);
            }
            filterSession();
        } else {
            setSessionDiff();
        }
        return;
    }
    if (tabs_->currentIndex() != 2)
        return;

    const auto appendTools = [](QList<ActivityRow> &rows, const QJsonArray &tools) {
        for (const auto &entry : tools) {
            const auto item = entry.toObject();
            const auto title = item.value("title").toString().simplified();
            rows.append({title.isEmpty() ? QString("工具操作") : title, item.value("status").toString()});
        }
    };
    const Message *focused = nullptr;
    if (thread && activityTurn_ > 0) {
        qsizetype turn = 0;
        for (const auto &message : thread->messages) {
            if (message.role == "assistant" && ++turn == activityTurn_) {
                if (!message.tools.isEmpty())
                    focused = &message;
                break;
            }
        }
    }
    if (!focused)
        activityTurn_ = 0;
    activityScope_->setText(focused ? QString("第 %1 轮 · 工具操作").arg(activityTurn_) : "本会话");
    activityAll_->setVisible(focused != nullptr);
    QList<ActivityRow> rows;
    if (focused) {
        appendTools(rows, focused->tools);
    } else if (thread) {
        if (!thread->plan.isEmpty())
            rows.append({"会话计划", {}, true});
        for (const auto &entry : thread->plan) {
            const auto item = entry.toObject();
            rows.append({item.value("content").toString().simplified(), item.value("status").toString()});
        }
        qsizetype turn = 0;
        for (const auto &message : thread->messages) {
            if (message.role != "assistant")
                continue;
            ++turn;
            if (message.tools.isEmpty())
                continue;
            rows.append({QString("第 %1 轮 · 工具操作").arg(turn), {}, true});
            appendTools(rows, message.tools);
        }
    }
    const bool sameScope = renderedActivityTurn_ == activityTurn_;
    if (sameScope && rows == activityRows_ && !activityDirty_)
        return;
    renderedActivityTurn_ = activityTurn_;
    activityDirty_ = false;
    activityRows_ = std::move(rows);
    auto *scroll = activity_->verticalScrollBar();
    const auto previous = sameScope ? scroll->value() : 0;
    const auto c = colors();
    activity_->clear();
    QTextCursor cursor(activity_->document());
    bool first = true;
    for (const auto &row : activityRows_) {
        QTextBlockFormat block;
        block.setTopMargin(row.heading && !first ? 13 : 2);
        block.setBottomMargin(row.heading ? 7 : 5);
        block.setLeftMargin(row.heading ? 0 : 7);
        if (!first)
            cursor.insertBlock(block);
        else
            cursor.setBlockFormat(block);
        first = false;
        QTextCharFormat label;
        label.setForeground(row.heading ? c.muted : c.text);
        label.setFontWeight(row.heading ? QFont::DemiBold : QFont::Normal);
        if (!row.heading) {
            const auto state = row.state;
            const auto status = state == "completed" ? QString("完成") : state == "in_progress" ? QString("执行中") :
                                state == "failed" ? QString("失败") : state == "pending" ? QString("等待") : state.simplified();
            if (!status.isEmpty()) {
                QTextCharFormat marker;
                marker.setFontWeight(QFont::DemiBold);
                marker.setForeground(state == "failed" ? c.removed : state == "in_progress" ? c.accent : c.muted);
                cursor.insertText(status, marker);
                cursor.insertText("  ·  ", label);
            }
        }
        // ACP-provided labels must remain selectable literal text, never rich markup.
        cursor.insertText(row.text, label);
    }
    scroll->setValue(previous);
}

void ReviewPanel::setSessionDiff()
{
    const auto *thread = controller_.thread(id_);
    const auto *selected = changes_->currentItem();
    sessionViewMode_->setEnabled(thread && selected);
    if (!thread || !selected) {
        sessionDiff_->clear();
        sessionDiff_->setPlaceholderText(sessionSearch_->text().trimmed().isEmpty() ?
            "会话工具返回的文件变更会出现在这里。" : "没有匹配的文件。");
        return;
    }
    const auto file = thread->diffs.value(selected->data(Qt::UserRole).toString()).toObject();
    const auto before = file.value("before").toString();
    const auto after = file.value("after").toString();
    const auto mode = sessionViewMode_->currentData().toString();
    const auto text = mode == "before" ? before : mode == "after" ? after :
                     "变更前\n\n" + before + "\n\n变更后\n\n" + after;
    sessionDiff_->setPlaceholderText(mode == "before" ? "这项变更没有变更前文本。" :
                                     mode == "after" ? "这项变更没有变更后文本。" : QString());
    if (sessionDiff_->toPlainText() != text)
        sessionDiff_->setPlainText(text);
}

void ReviewPanel::updateActions()
{
    const auto *thread = controller_.thread(id_);
    const bool isolated = thread && thread->isolated;
    const bool idle = thread && !controller_.runtime(id_).busy() && !controller_.applying() && !exporting_;
    reference_->setEnabled(!refreshing_ && patchReady_ && files_->currentRow() >= 0);
    export_->setVisible(isolated);
    apply_->setVisible(isolated);
    reveal_->setVisible(isolated);
    export_->setEnabled(idle);
    apply_->setEnabled(idle);
}

void ReviewPanel::updateTheme()
{
    highlighter_->rehighlight();
    activityDirty_ = true;
    if (tabs_->currentIndex() == 2)
        updateActivity();
}

void ReviewPanel::showActivity(qsizetype turn)
{
    activityTurn_ = turn;
    if (tabs_->currentIndex() != 2)
        tabs_->setCurrentIndex(2);
    else
        updateActivity();
}

void ReviewPanel::focusActivity()
{
    activity_->setFocus(Qt::OtherFocusReason);
}

void ReviewPanel::findReference()
{
    const auto row = files_->currentRow();
    if (refreshing_ || !patchReady_ || row < 0 || row >= review_.files.size() ||
        review_.files[row].path != patchPath_)
        return;
    emit reference(review_.files[row].path, referenceLine(patch_->textCursor().block()));
}

void ReviewPanel::withScope(const std::function<void(const Scope &)> &ready)
{
    try {
        const auto scope = controller_.scopeFor(id_);
        const auto id = id_;
        const auto profile = controller_.profileDirectory();
        const auto isolated = controller_.thread(id)->isolated;
        runJob(this, [scope, id, profile, isolated] {
            return openScope(scope.root, profile, id, isolated, false);
        }, [this, id, ready](const JobResult<Scope> &result) {
            if (id != id_)
                return;
            if (result.value)
                ready(*result.value);
            else
                setWorkspaceSummary(result.error);
        });
    } catch (const Failure &error) {
        setWorkspaceSummary(error.text);
    }
}

void ReviewPanel::reveal()
{
    withScope([](const Scope &scope) { QDesktopServices::openUrl(QUrl::fromLocalFile(scope.cwd)); });
}

void ReviewPanel::buildDelivery(Delivery action)
{
    const auto id = id_;
    try {
        const auto raw = controller_.scopeFor(id, true);
        const auto profile = controller_.profileDirectory();
        exporting_ = true;
        updateActions();
        setWorkspaceSummary("正在生成完整补丁…");
        runJob(this, [raw, profile, id, action] {
            auto patch = buildPatch(openScope(raw.root, profile, id, true, false));
            if (action == Delivery::Apply && !patch.data.isEmpty())
                checkApply(raw.root, patch);
            return patch;
        }, [this, id, action, destination = raw.root](const JobResult<Patch> &result) {
            exporting_ = false;
            updateActions();
            if (id != id_)
                return;
            if (!result.value) {
                setWorkspaceSummary(result.error);
                return;
            }
            const auto &patch = *result.value;
            if (patch.data.isEmpty()) {
                setWorkspaceSummary("工作树没有可交付的改动。");
                return;
            }
            if (action == Delivery::Apply) {
                QMessageBox dialog(QMessageBox::Question, "应用工作树变更",
                                   QString("将 %1 个文件的改动应用到\n%2").arg(patch.paths.size()).arg(destination),
                                   QMessageBox::Apply | QMessageBox::Cancel, this);
                dialog.setTextFormat(Qt::PlainText);
                dialog.setInformativeText("改动写入项目工作区，保留由你审阅和提交。");
                dialog.setDetailedText(patch.paths.join('\n'));
                dialog.setDefaultButton(QMessageBox::Cancel);
                if (dialog.exec() == QMessageBox::Apply) {
                    try {
                        controller_.deliver(id, patch);
                        setWorkspaceSummary("已提交应用请求。");
                    } catch (const Failure &error) {
                        setWorkspaceSummary(error.text);
                    }
                } else {
                    refresh();
                }
                return;
            }
            const auto path = QFileDialog::getSaveFileName(this, "导出补丁", "Orbite-" + id.left(8) + ".patch",
                                                          "Git 补丁 (*.patch)");
            if (path.isEmpty()) {
                refresh();
                return;
            }
            QSaveFile out(path);
            if (!out.open(QIODevice::WriteOnly) || out.write(patch.data) != patch.data.size() || !out.commit()) {
                setWorkspaceSummary("未能写入补丁文件。");
                return;
            }
            setWorkspaceSummary(QString("已导出 %1 个文件的改动。").arg(patch.paths.size()));
        });
    } catch (const Failure &error) {
        setWorkspaceSummary(error.text);
    }
}

}

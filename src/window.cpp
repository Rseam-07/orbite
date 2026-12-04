#include "window.h"
#include "computer_use.h"
#include "jobs.h"
#include "question_dialog.h"
#include "review_panel.h"
#include "theme.h"
#include "workbench.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBuffer>
#include <QAction>
#include <QCheckBox>
#include <QCloseEvent>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QQueue>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHideEvent>
#include <QHeaderView>
#include <QIcon>
#include <QImageReader>
#include <QPixmap>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLoggingCategory>
#include <QMenu>
#include <QMenuBar>
#include <QtMath>
#include <QPainter>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSlider>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStandardPaths>
#include <QStringListModel>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QStyleHints>
#include <QTextBrowser>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFrame>
#include <QTextLayout>
#include <QToolButton>
#include <QTransform>
#include <QTreeWidget>
#include <QUrl>
#include <QVariantAnimation>
#include <QWidgetAction>
#include <algorithm>
#include <array>
#include <cmath>

namespace orbite {
namespace {

Q_LOGGING_CATEGORY(pageMotionLog, "orbite.motion", QtWarningMsg)

constexpr QTextDocument::MarkdownFeatures replyMarkdown{
    QTextDocument::MarkdownDialectGitHub, QTextDocument::MarkdownNoHTML};

// The queue preview can shrink, but its state and actions stay readable.
class QueuePreviewLabel final : public QLabel {
public:
    explicit QueuePreviewLabel(QWidget *parent) : QLabel(parent)
    {
        setObjectName("queuePreview");
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

    void setPreview(const QString &preview)
    {
        preview_ = preview;
        setAccessibleName("排队消息摘要：" + preview);
        setToolTip("选择「预览」查看完整内容和附件，不会发送");
        updateText();
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QLabel::resizeEvent(event);
        updateText();
    }

    void changeEvent(QEvent *event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            updateText();
    }

private:
    void updateText()
    {
        const auto shown = fontMetrics().elidedText(preview_, Qt::ElideRight, contentsRect().width());
        if (text() != shown)
            setText(shown);
    }

    QString preview_;
};

// Keep the actual filename as the button's text for accessibility and layout.
class AttachmentChip final : public QPushButton {
public:
    AttachmentChip(const QString &prefix, const QString &name, QWidget *parent)
        : QPushButton(prefix + name, parent), prefix_(prefix), name_(name)
    {
        setMinimumWidth(1);
        setMaximumWidth(166);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        const auto contents = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
        const auto available = qMax(0, contents.width() - (option.icon.isNull() ? 0 : option.iconSize.width() + 4));
        // In narrow panes preserve the tail (e.g. "-12.txt"), not a common
        // leading fragment. Keep source numbers and stale status at the front.
        const auto fm = fontMetrics();
        auto prefix = prefix_;
        const QString staleMark = QStringLiteral("失效 · ");
        if (prefix.startsWith(staleMark) && fm.horizontalAdvance(prefix + name_) > available)
            prefix.replace(0, staleMark.size(), QStringLiteral("! "));
        const auto budget = qMax(0, available - fm.horizontalAdvance(prefix));
        option.text = prefix + fm.elidedText(name_, Qt::ElideLeft, budget);
        if (fm.horizontalAdvance(option.text) > available)
            option.text = fm.elidedText(prefix.isEmpty() ? name_ : prefix.trimmed(), Qt::ElideRight, available);
        option.text.replace('&', "&&");
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButton, option);
    }

private:
    QString prefix_;
    QString name_;
};

// Keep the bounded original; fit mode never destroys detail needed at 1:1.
class AttachmentImageCanvas final : public QWidget {
public:
    AttachmentImageCanvas(QImage image, QWidget *parent)
        : QWidget(parent), image_(std::move(image)) {}

    void setActualSize(bool actual)
    {
        actual_ = actual;
        if (actual_) {
            const auto size = image_.size() / devicePixelRatioF();
            resize(size);
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        const auto native = QSizeF(image_.size()) / devicePixelRatioF();
        if (actual_) {
            painter.drawImage(QRectF(QPointF(), native), image_);
            return;
        }
        auto target = native;
        if (target.width() > width() || target.height() > height())
            target.scale(size(), Qt::KeepAspectRatio);
        const QPointF origin((width() - target.width()) / 2, (height() - target.height()) / 2);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(QRectF(origin, target), image_);
    }

private:
    QImage image_;
    bool actual_ = false;
};

// Render two bounded snapshots, not two live widget hierarchies per frame.
class PageFlip : public QWidget {
public:
    explicit PageFlip(QWidget *parent) : QWidget(parent), timeline_(this)
    {
        setObjectName("pageFlip");
        timeline_.setObjectName("pageFlipTimeline");
        parent->installEventFilter(this);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setFocusPolicy(Qt::NoFocus);
        timeline_.setStartValue(0.0);
        timeline_.setEndValue(1.0);
        timeline_.setDuration(180);
        // Keep the angular jump at the face swap smaller without adding frames or wait time.
        timeline_.setEasingCurve(QEasingCurve::InOutSine);
        connect(&timeline_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            progress_ = value.toReal();
            update();
        });
        connect(&timeline_, &QVariantAnimation::finished, this, &PageFlip::cancel);
        hide();
    }

    void cancel()
    {
        if (isVisible())
            qCDebug(pageMotionLog) << "overlay hide at progress" << progress_;
        timeline_.stop();
        qApp->removeEventFilter(this);
        hide();
        from_ = {};
        to_ = {};
    }

    void start(QPixmap from, QPixmap to, bool forward)
    {
        if (from.isNull() || to.isNull() || from.size() != to.size() ||
            from.devicePixelRatio() != to.devicePixelRatio()) {
            qCDebug(pageMotionLog) << "incompatible snapshots" << from.size() << from.devicePixelRatio()
                                   << to.size() << to.devicePixelRatio();
            return;
        }
        from_ = std::move(from);
        to_ = std::move(to);
        direction_ = forward ? 1.0 : -1.0;
        progress_ = 0.0;
        setGeometry(parentWidget()->rect());
        raise();
        show();
        qCDebug(pageMotionLog) << "overlay started" << isVisible() << forward;
        qApp->installEventFilter(this);
        timeline_.start();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parentWidget() && (event->type() == QEvent::Resize || event->type() == QEvent::Hide)) {
            cancel();
        } else if (isVisible() && (event->type() == QEvent::KeyPress || event->type() == QEvent::MouseButtonPress ||
                                   event->type() == QEvent::Wheel || event->type() == QEvent::DragEnter)) {
            const auto *target = qobject_cast<QWidget *>(watched);
            if (target && (target == parentWidget() || parentWidget()->isAncestorOf(target))) {
                // Do not hide the first edit, click or scroll behind a stale
                // snapshot. Always let the input reach the live widget.
                cancel();
            }
        }
        return false;
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter paint(this);
        paint.fillRect(rect(), palette().window());
        const bool incoming = progress_ >= 0.5;
        const auto &face = incoming ? to_ : from_;
        // Switch faces at the edge of the same rotating plane, with no mirrored text.
        const qreal angle = direction_ * (progress_ - (incoming ? 1.0 : 0.0)) * 180.0;
        if (face.isNull())
            return;
        const qreal turn = qAbs(angle);
        if (turn < 89.7) {
            const QPointF center(width() * 0.5, height() * 0.5);
            QTransform projection;
            projection.translate(center.x(), center.y());
            projection.rotate(angle, Qt::YAxis, qMax(1, width() * 2));
            projection.translate(-center.x(), -center.y());
            paint.setTransform(projection);
            paint.setRenderHint(QPainter::SmoothPixmapTransform);
            paint.drawPixmap(QRectF(rect()), face, QRectF(face.rect()));
            paint.resetTransform();
        }
        // Give the plane a narrow visible edge through the singular projection,
        // rather than flashing an empty surface as the two faces trade places.
        if (turn > 84.0) {
            auto edge = palette().color(QPalette::WindowText);
            edge.setAlphaF(0.34 * (turn - 84.0) / 6.0);
            paint.fillRect(QRect(width() / 2 - 1, 0, 2, height()), edge);
        }
    }

private:
    QVariantAnimation timeline_;
    QPixmap from_;
    QPixmap to_;
    qreal direction_ = 1.0;
    qreal progress_ = 0.0;
};

class PageStack : public QStackedWidget {
public:
    explicit PageStack(QWidget *parent) : QStackedWidget(parent), flip_(new PageFlip(parent)) {}

    void cancelFlip() { flip_->cancel(); }

    // Include the header in the same surface. The header has different heights
    // on the workbench and in a conversation, but the surrounding pane is stable.
    QPixmap captureSurface() const
    {
        auto *surface = parentWidget();
        const auto extent = surface->size();
        const qreal logicalArea = extent.width() * qreal(extent.height());
        const auto dpr = surface->devicePixelRatioF();
        constexpr qreal snapshotPixels = 2100000;
        if (logicalArea * dpr * dpr <= snapshotPixels)
            return surface->grab();

        // Only the moving face is lower resolution; the destination is still
        // rendered live at native resolution. Do not allocate a native grab
        // just to discard most of its pixels.
        const qreal sampleDpr = std::sqrt(snapshotPixels / logicalArea);
        QPixmap sample(qFloor(extent.width() * sampleDpr), qFloor(extent.height() * sampleDpr));
        if (sample.isNull())
            return {};
        sample.setDevicePixelRatio(sampleDpr);
        sample.fill(surface->palette().color(QPalette::Window));
        surface->render(&sample);
        qCDebug(pageMotionLog) << "bounded snapshot" << extent << sample.size() << sampleDpr;
        return sample;
    }

    bool wantsFlip(int index) const
    {
        const auto *surface = parentWidget();
        const auto dpr = surface->devicePixelRatioF();
        const auto extent = surface->size();
        const auto duration = style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, this);
        if (currentIndex() != index)
            qCDebug(pageMotionLog) << "eligibility" << currentIndex() << index << isVisible()
                                   << window()->isMinimized() << extent << dpr << duration;
        return currentIndex() != index && isVisible() && !window()->isMinimized() &&
            extent.width() >= 240 && extent.height() >= 200 &&
            // Still limit the native-resolution compositing pass itself.
            extent.width() * qreal(extent.height()) * dpr * dpr <= 7000000 && duration > 0;
    }

    void startFlip(QPixmap from, QPixmap to, bool forward)
    {
        flip_->start(std::move(from), std::move(to), forward);
    }

private:
    PageFlip *flip_;
};

QStringList localAttachmentPaths(const QMimeData *data)
{
    QStringList paths;
    QSet<QString> seen;
    for (const auto &url : data->urls()) {
        if (!url.isLocalFile())
            continue;
        const auto path = url.toLocalFile();
        if (!path.isEmpty() && !seen.contains(path)) {
            seen.insert(path);
            paths << path;
        }
    }
    return paths;
}

bool acceptAttachmentCopy(QDropEvent *event)
{
    if (!event->possibleActions().testFlag(Qt::CopyAction)) {
        event->ignore();
        return false;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    return true;
}

// A rejected or stale hover must never attach to a different draft at drop time.
struct AttachmentDragView {
    std::function<quint64()> currentView;

    void begin()
    {
        entered = currentView ? std::optional<quint64>(currentView()) : std::nullopt;
    }

    bool matches() const { return currentView && entered && *entered == currentView(); }
    void clear() { entered.reset(); }

private:
    std::optional<quint64> entered;
};

class ComposerFrame : public QFrame {
public:
    using QFrame::QFrame;
    std::function<void(const QStringList &)> dropFiles;
    std::function<void(qsizetype)> dropFeedback;
    AttachmentDragView attachmentDrag;

    void showDropTarget(qsizetype count)
    {
        if (dragCount_ == count)
            return;
        const bool wasActive = dragCount_ > 0;
        const bool active = count > 0;
        dragCount_ = count;
        if (dropFeedback)
            dropFeedback(count);
        if (wasActive != active) {
            setProperty("attachmentHover", active);
            style()->unpolish(this);
            style()->polish(this);
            update();
        }
    }

protected:
    void dragEnterEvent(QDragEnterEvent *event) override
    {
        attachmentDrag.begin();
        dragMoveEvent(event);
        if (!event->isAccepted())
            attachmentDrag.clear();
    }

    void dragMoveEvent(QDragMoveEvent *event) override
    {
        const auto paths = localAttachmentPaths(event->mimeData());
        if (!attachmentDrag.matches() || !dropFiles || paths.isEmpty()) {
            event->ignore();
            showDropTarget(0);
            return;
        }
        showDropTarget(acceptAttachmentCopy(event) ? paths.size() : 0);
    }

    void dragLeaveEvent(QDragLeaveEvent *event) override
    {
        attachmentDrag.clear();
        showDropTarget(0);
        event->accept();
    }

    void hideEvent(QHideEvent *event) override
    {
        attachmentDrag.clear();
        showDropTarget(0);
        QFrame::hideEvent(event);
    }

    void dropEvent(QDropEvent *event) override
    {
        const bool sameView = attachmentDrag.matches();
        attachmentDrag.clear();
        showDropTarget(0);
        const auto paths = localAttachmentPaths(event->mimeData());
        if (!sameView || !dropFiles || paths.isEmpty()) {
            event->ignore();
            return;
        }
        if (acceptAttachmentCopy(event))
            dropFiles(paths);
    }

private:
    qsizetype dragCount_ = 0;
};

// Suggestions read names only, never contents, and don't run Git or a project command.
QStringList workspaceFileMatches(const QString &root, const QString &query)
{
    if (canonicalDirectory(root) != root || root.isEmpty())
        return {};
    QQueue<QString> pending;
    pending.enqueue(root);
    QList<QPair<int, QString>> matches;
    QElapsedTimer timer;
    timer.start();
    int visited = 0;
    while (!pending.isEmpty() && visited < 4500 && timer.elapsed() < 100) {
        const auto directory = pending.dequeue();
        if (canonicalDirectory(directory) != directory)
            continue;
        QDirIterator it(directory, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        while (it.hasNext() && visited < 4500 && timer.elapsed() < 100) {
            const auto item = it.nextFileInfo();
            ++visited;
            if (item.isSymLink() || item.isJunction())
                continue;
            const auto name = item.fileName();
            if (item.isDir()) {
                if (pending.size() < 256 && name.compare("node_modules", Qt::CaseInsensitive) != 0 &&
                    name.compare("build", Qt::CaseInsensitive) != 0)
                    pending.enqueue(item.filePath());
                continue;
            }
            if (!item.isFile() || name.startsWith('.') ||
                QStringList{"pem", "p12", "pfx", "key"}.contains(item.suffix().toLower()))
                continue;
            const auto relative = QDir(root).relativeFilePath(item.filePath());
            if (relative.contains('`') || std::any_of(relative.cbegin(), relative.cend(), [](QChar c) {
                    return !c.isPrint() && c.category() != QChar::Other_Surrogate;
                }))
                continue;
            if (query.isEmpty() || name.startsWith(query, Qt::CaseInsensitive))
                matches.append({0, relative});
            else if (name.contains(query, Qt::CaseInsensitive))
                matches.append({1, relative});
            else if (relative.contains(query, Qt::CaseInsensitive))
                matches.append({2, relative});
        }
    }
    std::sort(matches.begin(), matches.end(), [](const auto &a, const auto &b) {
        if (a.first != b.first)
            return a.first < b.first;
        return a.second < b.second;
    });
    QStringList result;
    for (qsizetype i = 0; i < qMin<qsizetype>(matches.size(), 24); ++i)
        result << matches[i].second;
    return result;
}

class ComposerEdit : public QPlainTextEdit {
public:
    explicit ComposerEdit(QWidget *parent)
        : QPlainTextEdit(parent), commands_(new QStringListModel(this)), completer_(new QCompleter(commands_, this)),
          fileChoices_(new QListWidget(window()))
    {
        completer_->setWidget(this);
        completer_->setCaseSensitivity(Qt::CaseInsensitive);
        completer_->setMaxVisibleItems(7);
        fileChoices_->setObjectName("workspaceFileChoices");
        fileChoices_->setAccessibleName("工作区文件");
        fileChoices_->setFocusPolicy(Qt::NoFocus);
        fileChoices_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        fileChoices_->setTextElideMode(Qt::ElideMiddle);
        fileChoices_->hide();
        connect(this, &QObject::destroyed, fileChoices_, &QWidget::deleteLater);
        fileTimer_.setSingleShot(true);
        fileTimer_.setInterval(120);
        connect(&fileTimer_, &QTimer::timeout, this, &ComposerEdit::findFileSuggestions);
        connect(this, &QPlainTextEdit::textChanged, this, &ComposerEdit::updateSuggestions);
        connect(this, &QPlainTextEdit::textChanged, this, &ComposerEdit::scheduleFileSuggestions);
        connect(this, &QPlainTextEdit::cursorPositionChanged, this, &ComposerEdit::scheduleFileSuggestions);
        connect(fileChoices_, &QListWidget::itemClicked, this, &ComposerEdit::acceptFileChoice);
        // Listen to the document: switching threads restores drafts with the edit's signals blocked.
        connect(document(), &QTextDocument::contentsChanged, this, &ComposerEdit::scheduleHeight);
        setFixedHeight(73);
        scheduleHeight();
        connect(completer_, qOverload<const QString &>(&QCompleter::activated), this, [this](const QString &command) {
            setPlainText(command + " ");
            moveCursor(QTextCursor::End);
        });
    }

    void setCommands(const QList<QPair<QString, QString>> &commands)
    {
        QStringList names;
        for (const auto &[name, detail] : commands)
            names << "/" + name;
        if (commands_->stringList() != names) {
            completer_->popup()->hide();
            commands_->setStringList(names);
        }
    }

    void setWorkspace(const QString &session, const QString &root)
    {
        if (session != fileSession_ || root != fileRoot_) {
            cancelFileSuggestions();
            fileSession_ = session;
            fileRoot_ = root;
        }
    }

    std::function<void(const QStringList &, const QImage &)> attachments;
    std::function<void(bool)> focusChanged;
    std::function<void(qsizetype)> attachmentHover;
    AttachmentDragView attachmentDrag;

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QPlainTextEdit::resizeEvent(event);
        if (event->size().width() != event->oldSize().width()) {
            cancelFileSuggestions();
            scheduleHeight();
        }
    }

    void changeEvent(QEvent *event) override
    {
        QPlainTextEdit::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            scheduleHeight();
    }

    void inputMethodEvent(QInputMethodEvent *event) override
    {
        const bool wasComposing = inputMethodComposing_;
        inputMethodComposing_ = !event->preeditString().isEmpty();
        if (inputMethodComposing_) {
            cancelFileSuggestions();
            completer_->popup()->hide();
        }
        QPlainTextEdit::inputMethodEvent(event);
        if (wasComposing && !inputMethodComposing_)
            scheduleFileSuggestions();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (inputMethodComposing_) {
            QPlainTextEdit::keyPressEvent(event);
            return;
        }
        const auto key = event->key();
        if (fileChoices_->isVisible() && event->modifiers() == Qt::NoModifier) {
            if (key == Qt::Key_Escape) {
                cancelFileSuggestions();
                return;
            }
            if (key == Qt::Key_Up || key == Qt::Key_Down) {
                const int next = fileChoices_->currentRow() + (key == Qt::Key_Up ? -1 : 1);
                fileChoices_->setCurrentRow(qBound(0, next, fileChoices_->count() - 1));
                fileChoices_->scrollToItem(fileChoices_->currentItem());
                return;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Tab) {
                acceptFileChoice(fileChoices_->currentItem());
                return;
            }
        }
        if (key == Qt::Key_Escape)
            cancelFileSuggestions();
        if (completer_->popup()->isVisible() &&
            (key == Qt::Key_Enter || key == Qt::Key_Return || key == Qt::Key_Escape ||
             key == Qt::Key_Tab || key == Qt::Key_Backtab)) {
            event->ignore();
            return;
        }
        QPlainTextEdit::keyPressEvent(event);
    }

    void focusInEvent(QFocusEvent *event) override
    {
        QPlainTextEdit::focusInEvent(event);
        if (focusChanged)
            focusChanged(true);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        QPlainTextEdit::focusOutEvent(event);
        inputMethodComposing_ = false;
        cancelFileSuggestions();
        if (focusChanged)
            focusChanged(false);
    }

    void dragEnterEvent(QDragEnterEvent *event) override
    {
        attachmentDrag.clear();
        const auto paths = localAttachmentPaths(event->mimeData());
        if (attachments && !paths.isEmpty()) {
            const bool accepted = acceptAttachmentCopy(event);
            if (accepted)
                attachmentDrag.begin();
            if (attachmentHover)
                attachmentHover(accepted ? paths.size() : 0);
        } else {
            if (attachmentHover)
                attachmentHover(0);
            QPlainTextEdit::dragEnterEvent(event);
        }
    }

    void dragMoveEvent(QDragMoveEvent *event) override
    {
        const auto paths = localAttachmentPaths(event->mimeData());
        if (attachments && !paths.isEmpty()) {
            const bool sameView = attachmentDrag.matches();
            if (!sameView)
                event->ignore();
            const bool accepted = sameView && acceptAttachmentCopy(event);
            if (attachmentHover)
                attachmentHover(accepted ? paths.size() : 0);
        } else {
            if (attachmentHover)
                attachmentHover(0);
            QPlainTextEdit::dragMoveEvent(event);
        }
    }

    void dragLeaveEvent(QDragLeaveEvent *event) override
    {
        attachmentDrag.clear();
        if (attachmentHover)
            attachmentHover(0);
        QPlainTextEdit::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent *event) override
    {
        const bool sameView = attachmentDrag.matches();
        attachmentDrag.clear();
        if (attachmentHover)
            attachmentHover(0);
        const auto paths = localAttachmentPaths(event->mimeData());
        if (attachments && !paths.isEmpty()) {
            if (!sameView)
                event->ignore();
            else if (acceptAttachmentCopy(event))
                attachments(paths, {});
        } else {
            QPlainTextEdit::dropEvent(event);
        }
    }

    bool canInsertFromMimeData(const QMimeData *data) const override
    {
        return data->hasUrls() || data->hasImage() || QPlainTextEdit::canInsertFromMimeData(data);
    }

    void insertFromMimeData(const QMimeData *data) override
    {
        const auto paths = localAttachmentPaths(data);
        const auto image = paths.isEmpty() ? qvariant_cast<QImage>(data->imageData()) : QImage();
        if ((!paths.isEmpty() || !image.isNull()) && attachments)
            attachments(paths, image);
        else
            QPlainTextEdit::insertFromMimeData(data);
    }

private:
    struct Mention {
        int start;
        int end;
        QString query;
        bool operator==(const Mention &) const = default;
    };

    std::optional<Mention> fileMention() const
    {
        if (inputMethodComposing_)
            return {};
        const auto cursor = textCursor();
        if (cursor.hasSelection())
            return {};
        const auto line = cursor.block().text();
        const int position = cursor.positionInBlock();
        static const QRegularExpression pattern(R"((?:^|\s)@([^\s@]{0,120})$)");
        const auto match = pattern.match(line.left(position));
        if (!match.hasMatch())
            return {};
        int end = position;
        while (end < line.size() && !line.at(end).isSpace() && line.at(end) != '@')
            ++end;
        return Mention{cursor.block().position() + int(match.capturedStart(1)) - 1,
                       cursor.block().position() + end, match.captured(1)};
    }

    void cancelFileSuggestions()
    {
        ++fileGeneration_;
        fileTimer_.stop();
        fileChoices_->hide();
    }

    void acceptFileChoice(QListWidgetItem *item)
    {
        const auto mention = fileMention();
        if (!item || !mention || !fileChoices_->isVisible() || shownGeneration_ != fileGeneration_)
            return;
        const auto path = item->text();
        auto cursor = textCursor();
        cursor.setPosition(mention->start);
        cursor.setPosition(mention->end, QTextCursor::KeepAnchor);
        const bool trailingSpace = cursor.atEnd();
        cancelFileSuggestions();
        cursor.insertText("`" + path + "`" + (trailingSpace ? " " : ""));
        setTextCursor(cursor);
    }

    void scheduleFileSuggestions()
    {
        cancelFileSuggestions();
        if (hasFocus() && isEnabled() && !fileRoot_.isEmpty() && fileMention())
            fileTimer_.start();
    }

    void findFileSuggestions()
    {
        const auto mention = fileMention();
        if (!mention || !hasFocus() || fileRoot_.isEmpty())
            return;
        if (fileScanInFlight_) {
            fileTimer_.start();
            return;
        }
        fileScanInFlight_ = true;
        const auto generation = fileGeneration_;
        runJob(this, [root = fileRoot_, query = mention->query] { return workspaceFileMatches(root, query); },
               [this, generation, mention](const JobResult<QStringList> &result) {
            fileScanInFlight_ = false;
            if (!result.value || result.value->isEmpty() || generation != fileGeneration_ ||
                !hasFocus() || !isEnabled() || mention != fileMention())
                return;
            fileChoices_->clear();
            fileChoices_->addItems(*result.value);
            fileChoices_->setCurrentRow(0);
            const auto bounds = fileChoices_->parentWidget()->rect();
            const auto at = viewport()->mapTo(fileChoices_->parentWidget(), cursorRect().bottomLeft());
            const int w = qMin(width(), 350);
            const int h = qMin(7, fileChoices_->count()) * qMax(28, fileChoices_->sizeHintForRow(0)) + 6;
            const int y = at.y() + h + 7 <= bounds.bottom() ? at.y() + 5 :
                          qMax(bounds.top(), at.y() - cursorRect().height() - h - 5);
            fileChoices_->setGeometry(qBound(0, at.x(), qMax(0, bounds.width() - w)), y, w, h);
            shownGeneration_ = generation;
            fileChoices_->raise();
            fileChoices_->show();
        });
    }

    void scheduleHeight()
    {
        if (heightPending_)
            return;
        heightPending_ = true;
        QTimer::singleShot(0, this, [this] {
            heightPending_ = false;
            constexpr int minLines = 3;
            constexpr int maxLines = 7;
            int lines = document()->blockCount();
            if (lines < maxLines) {
                lines = 0;
                for (auto block = document()->firstBlock(); block.isValid() && lines < maxLines; block = block.next()) {
                    // This asks Qt for the exact visual wrap of this block, not an estimate from character count.
                    blockBoundingRect(block);
                    lines += qMax(1, block.layout()->lineCount());
                }
            }
            const auto spacing = qCeil(QFontMetricsF(font()).lineSpacing());
            const int minimum = qMax(73, minLines * spacing + 16);
            const int target = minimum + (qBound(minLines, lines, maxLines) - minLines) * spacing;
            if (minimumHeight() != target)
                setFixedHeight(target);
        });
    }

    void updateSuggestions()
    {
        static const QRegularExpression slash(R"(^/[A-Za-z0-9_-]*$)");
        const QString text = toPlainText();
        if (inputMethodComposing_ || !hasFocus() || commands_->rowCount() == 0 || !slash.match(text).hasMatch()) {
            completer_->popup()->hide();
            return;
        }
        completer_->setCompletionPrefix(text);
        if (!completer_->completionCount()) {
            completer_->popup()->hide();
            return;
        }
        auto area = cursorRect();
        area.setWidth(230);
        completer_->complete(area);
        completer_->popup()->setCurrentIndex(completer_->completionModel()->index(0, 0));
    }

    QStringListModel *commands_;
    QCompleter *completer_;
    QListWidget *fileChoices_;
    QTimer fileTimer_;
    QString fileSession_;
    QString fileRoot_;
    quint64 fileGeneration_ = 0;
    quint64 shownGeneration_ = 0;
    bool fileScanInFlight_ = false;
    bool inputMethodComposing_ = false;
    bool heightPending_ = false;

};

class Transcript : public QTextBrowser {
public:
    static constexpr int followDistance = 28;

    explicit Transcript(QWidget *parent) : QTextBrowser(parent)
    {
        latest_ = new QPushButton("↓  回到最新", viewport());
        latest_->setObjectName("transcriptLatest");
        latest_->setAccessibleName("回到最新消息");
        latest_->setProperty("small", true);
        latest_->hide();
        auto *scroll = verticalScrollBar();
        connect(scroll, &QScrollBar::valueChanged, this, &Transcript::positionLatest);
        connect(scroll, &QScrollBar::rangeChanged, this, &Transcript::positionLatest);
    }

    QPushButton *latestButton() const { return latest_; }

    void setHistorical(bool historical)
    {
        historical_ = historical;
        positionLatest();
    }

    bool following() const
    {
        const auto *scroll = verticalScrollBar();
        return !historical_ && scroll->maximum() - scroll->value() <= followDistance;
    }

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }

    void resizeEvent(QResizeEvent *event) override
    {
        QTextBrowser::resizeEvent(event);
        if (latest_)
            positionLatest();
    }

private:
    void positionLatest()
    {
        const bool show = !following();
        if (show) {
            latest_->adjustSize();
            const auto area = viewport()->rect();
            latest_->move(qMax(0, area.width() - latest_->width() - 12),
                          qMax(0, area.height() - latest_->height() - 12));
            latest_->raise();
        }
        latest_->setVisible(show);
    }

    QPushButton *latest_ = nullptr;
    bool historical_ = false;
};

QPushButton *button(const QString &title, QWidget *parent, bool primary = false)
{
    auto *result = new QPushButton(title, parent);
    if (primary)
        result->setProperty("primary", true);
    return result;
}

QLabel *label(const QString &text, const QString &name, QWidget *parent)
{
    auto *result = new QLabel(text, parent);
    result->setObjectName(name);
    result->setTextFormat(Qt::PlainText);
    return result;
}

QString projectName(const Project &project)
{
    const QString name = QFileInfo(project.root).fileName();
    return name.isEmpty() ? project.root : name;
}

QList<Project> orderedProjects(const QMap<QString, Project> &projects)
{
    auto ordered = projects.values();
    std::sort(ordered.begin(), ordered.end(), [](const Project &a, const Project &b) {
        const auto nameOrder = projectName(a).localeAwareCompare(projectName(b));
        if (nameOrder)
            return nameOrder < 0;
        return a.root == b.root ? a.id < b.id : a.root < b.root;
    });
    return ordered;
}

QHash<QString, QString> qualifiedProjectNames(const QList<Project> &ordered)
{
    QHash<QString, int> projectNames, nameOrdinals;
    QHash<QString, QSet<QString>> parentNames;
    QSet<QString> needsNumber;
    QHash<QString, QString> displayNames;
    const auto parentName = [](const Project &project) {
        return QFileInfo(QFileInfo(project.root).absolutePath()).fileName();
    };
    for (const auto &project : ordered) {
        const auto key = projectName(project).toCaseFolded();
        ++projectNames[key];
        const auto parent = parentName(project).toCaseFolded();
        if (parent.isEmpty() || parentNames[key].contains(parent))
            needsNumber.insert(key);
        parentNames[key].insert(parent);
    }
    // Keep labels stable while searching or switching between active and archived.
    for (const auto &project : ordered) {
        const auto name = projectName(project);
        const auto key = name.toCaseFolded();
        if (projectNames.value(key) < 2)
            continue;
        const auto ordinal = ++nameOrdinals[key];
        const auto qualifier = needsNumber.contains(key) ? QString("项目 %1").arg(ordinal) : parentName(project);
        displayNames.insert(project.id, qualifier + " · " + name);
    }
    return displayNames;
}

QString readableToolState(const QString &status)
{
    if (status == "completed")
        return "完成";
    if (status == "in_progress")
        return "执行中";
    if (status == "failed")
        return "失败";
    if (status == "pending")
        return "等待";
    return status;
}

}

Window::Window(Controller &controller, std::function<void(const QString &)> copyText)
    : controller_(controller), copyText_(std::move(copyText))
{
    setWindowTitle("Orbite");
    setWindowIcon(QIcon(":/assets/orbite-mark.png"));
    resize(1240, 800);
    setMinimumSize(850, 610);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setHandleWidth(1);
    splitter->setChildrenCollapsible(false);
    setCentralWidget(splitter);

    auto *rail = new QWidget(splitter);
    rail->setObjectName("rail");
    rail->setMinimumWidth(195);
    rail->setMaximumWidth(340);
    auto *side = new QVBoxLayout(rail);
    side->setContentsMargins(10, 12, 10, 10);
    side->setSpacing(3);
    auto *brand = new QHBoxLayout;
    auto *mark = new QLabel(rail);
    mark->setPixmap(QPixmap(":/assets/orbite-mark.png").scaled(20, 20, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    brand->addWidget(mark);
    brand->addWidget(label("Orbite", "brand", rail), 1);
    side->addLayout(brand);
    side->addSpacing(8);
    homeButton_ = button("工作台", rail);
    homeButton_->setObjectName("workbenchButton");
    homeButton_->setCheckable(true);
    auto *sideNew = button("新会话", rail);
    sideNew->setObjectName("workspaceNewSession");
    sideNew->setAccessibleDescription("在当前项目创建会话；没有项目时先选择目录");
    auto *extensions = button("扩展", rail);
    extensions->setObjectName("workspaceExtensions");
    for (auto *entry : {homeButton_, sideNew, extensions}) {
        entry->setProperty("ghost", true);
        entry->setProperty("railNav", true);
    }
    setLineIcon(homeButton_, Icon::Home);
    setLineIcon(sideNew, Icon::Compose);
    setLineIcon(extensions, Icon::Extension);
    side->addWidget(sideNew);
    side->addWidget(homeButton_);
    side->addWidget(extensions);
    search_ = new QLineEdit(rail);
    search_->setObjectName("projectSearch");
    search_->setPlaceholderText("搜索项目和会话");
    search_->setClearButtonEnabled(true);
    side->addWidget(search_);
    side->addSpacing(8);
    auto *projectRow = new QHBoxLayout;
    projectRow->addWidget(label("工作区", "railLabel", rail), 1);
    auto *open = button("", rail);
    open->setProperty("ghost", true);
    open->setObjectName("openProject");
    open->setAccessibleName("打开项目");
    open->setToolTip("打开项目…");
    open->setFixedWidth(28);
    setLineIcon(open, Icon::Plus);
    projectRow->addWidget(open);
    side->addLayout(projectRow);
    navigationEmpty_ = new QWidget(rail);
    auto *navEmptyLayout = new QVBoxLayout(navigationEmpty_);
    navEmptyLayout->setContentsMargins(4, 4, 4, 0);
    navEmptyLayout->setSpacing(4);
    navigationEmptyText_ = label({}, "caption", navigationEmpty_);
    navigationEmptyText_->setProperty("navigationEmpty", true);
    navigationEmptyText_->setWordWrap(true);
    navigationEmptyText_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    navEmptyLayout->addWidget(navigationEmptyText_);
    resetNavigationFilter_ = button({}, navigationEmpty_);
    resetNavigationFilter_->setObjectName("resetNavigationFilter");
    resetNavigationFilter_->setProperty("small", true);
    resetNavigationFilter_->setProperty("ghost", true);
    navEmptyLayout->addWidget(resetNavigationFilter_, 0, Qt::AlignLeft);
    side->addWidget(navigationEmpty_);
    navigationEmpty_->hide();
    connect(resetNavigationFilter_, &QPushButton::clicked, this, [this] {
        if (!search_->text().trimmed().isEmpty()) {
            search_->clear();
            search_->setFocus(Qt::ShortcutFocusReason);
        } else {
            archiveFilter_->setChecked(false);
            archiveFilter_->setFocus(Qt::ShortcutFocusReason);
        }
    });
    nav_ = new QTreeWidget(rail);
    nav_->setObjectName("navigation");
    nav_->setColumnCount(2);
    nav_->setHeaderHidden(true);
    nav_->header()->setStretchLastSection(false);
    nav_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    nav_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    nav_->setIndentation(17);
    nav_->setTextElideMode(Qt::ElideRight);
    nav_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    nav_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    nav_->setContextMenuPolicy(Qt::CustomContextMenu);
    side->addWidget(nav_, 1);
    archiveFilter_ = new QCheckBox("已归档会话", rail);
    archiveFilter_->setObjectName("archiveFilter");
    side->addWidget(archiveFilter_);
    auto *railRule = new QFrame(rail);
    railRule->setObjectName("railRule");
    railRule->setFixedHeight(1);
    side->addWidget(railRule);
    auto *railActions = new QHBoxLayout;
    auto *settings = button("设置", rail);
    settings->setProperty("ghost", true);
    settings->setProperty("railNav", true);
    setLineIcon(settings, Icon::Settings);
    railActions->addWidget(settings);
    side->addLayout(railActions);

    auto *conversation = new QWidget(splitter);
    conversation->setObjectName("conversation");
    conversation->setMinimumWidth(420);
    auto *main = new QVBoxLayout(conversation);
    main->setContentsMargins(0, 0, 0, 0);
    main->setSpacing(0);

    auto *header = new QWidget(conversation);
    header->setObjectName("projectHeader");
    auto *heading = new QHBoxLayout(header);
    heading->setContentsMargins(12, 6, 12, 6);
    heading->setSpacing(7);
    projectLabel_ = new ElidedLabel("工作台", header);
    projectLabel_->setObjectName("workspaceCrumb");
    projectLabel_->setMaximumWidth(155);
    projectLabel_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    projectLabel_->setMinimumWidth(52);
    status_ = new ElidedLabel("", header);
    status_->setObjectName("engineStatus");
    status_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    auto *sidebarButton = button("", header);
    sidebarButton->setObjectName("sidebarToggle");
    sidebarButton->setProperty("ghost", true);
    sidebarButton->setProperty("small", true);
    sidebarButton->setCheckable(true);
    sidebarButton->setChecked(true);
    sidebarButton->setFixedWidth(32);
    setLineIcon(sidebarButton, Icon::Sidebar);
    heading->addWidget(sidebarButton);
    heading->addWidget(projectLabel_);
    title_ = new ElidedLabel("", header);
    title_->setObjectName("threadTitle");
    newButton_ = button("", header);
    newButton_->setObjectName("headerNewSession");
    newButton_->setProperty("ghost", true);
    newButton_->setProperty("small", true);
    newButton_->setFixedWidth(32);
    newButton_->setAccessibleName("新会话");
    newButton_->setToolTip("新会话");
    setLineIcon(newButton_, Icon::Compose);
    moreButton_ = button("⋯", header);
    moreButton_->setProperty("ghost", true);
    moreButton_->setProperty("small", true);
    moreButton_->setFixedWidth(30);
    moreButton_->setAccessibleName("会话菜单");
    moreButton_->setToolTip("会话菜单");
    reviewButton_ = button("审阅", header);
    reviewButton_->setCheckable(true);
    reviewButton_->setObjectName("reviewToggle");
    reviewButton_->setProperty("ghost", true);
    reviewButton_->setProperty("small", true);
    setLineIcon(reviewButton_, Icon::Review);
    heading->addWidget(title_, 5);
    heading->addWidget(status_);
    auto *quickSwitch = button("", header);
    quickSwitch->setObjectName("headerQuickSwitch");
    quickSwitch->setProperty("ghost", true);
    quickSwitch->setProperty("small", true);
    quickSwitch->setFixedWidth(32);
    quickSwitch->setAccessibleName("快速切换会话");
    setLineIcon(quickSwitch, Icon::Search);
    heading->addWidget(quickSwitch);
    heading->addWidget(newButton_);
    heading->addWidget(reviewButton_);
    heading->addWidget(moreButton_);
    main->addWidget(header);

    pages_ = new PageStack(conversation);
    home_ = new Workbench(controller_, pages_);
    pages_->addWidget(home_);

    auto *work = new QWidget(pages_);
    auto *workShell = new QHBoxLayout(work);
    workShell->setContentsMargins(23, 0, 23, 15);
    workShell->setSpacing(0);
    auto *lane = new QWidget(work);
    lane->setMaximumWidth(800);
    workShell->addStretch(1);
    workShell->addWidget(lane, 100);
    workShell->addStretch(1);
    auto *workLayout = new QVBoxLayout(lane);
    workLayout->setContentsMargins(0, 0, 0, 0);
    workLayout->setSpacing(9);
    welcomeLead_ = new QWidget(lane);
    workLayout->addWidget(welcomeLead_, 3);
    welcome_ = new QWidget(lane);
    auto *welcomeLayout = new QVBoxLayout(welcome_);
    welcomeLayout->setContentsMargins(0, 0, 0, 13);
    welcomeLayout->setSpacing(5);
    welcomeLayout->addWidget(label("新会话", "sessionWelcomeTitle", welcome_), 0, Qt::AlignHCenter);
    workspaceContext_ = new ElidedLabel("", welcome_);
    workspaceContext_->setObjectName("sessionWorkspaceContext");
    workspaceContext_->setAlignment(Qt::AlignHCenter);
    welcomeLayout->addWidget(workspaceContext_);
    workLayout->addWidget(welcome_);

    transcriptFind_ = new QWidget(lane);
    transcriptFind_->setObjectName("transcriptFind");
    auto *findRow = new QHBoxLayout(transcriptFind_);
    findRow->setContentsMargins(12, 0, 12, 0);
    findRow->setSpacing(5);
    transcriptQuery_ = new QLineEdit(transcriptFind_);
    transcriptQuery_->setObjectName("transcriptQuery");
    transcriptQuery_->setPlaceholderText("在此会话中查找");
    transcriptQuery_->setAccessibleName("在此会话中查找");
    transcriptQuery_->setToolTip("回车跳到较早的结果，Shift + 回车跳到较晚的结果");
    transcriptQuery_->setClearButtonEnabled(true);
    findRow->addWidget(transcriptQuery_, 1);
    transcriptFindCount_ = label({}, "caption", transcriptFind_);
    transcriptFindCount_->setObjectName("transcriptFindCount");
    transcriptFindCount_->setAlignment(Qt::AlignCenter);
    transcriptFindCount_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    transcriptFindCount_->setMinimumWidth(
        transcriptFindCount_->fontMetrics().horizontalAdvance("999 / 999 条") + 8);
    findRow->addWidget(transcriptFindCount_);
    transcriptFindOlder_ = button("较早", transcriptFind_);
    transcriptFindOlder_->setAccessibleName("较早的查找结果");
    transcriptFindOlder_->setToolTip("较早的结果（回车）");
    transcriptFindNewer_ = button("较晚", transcriptFind_);
    transcriptFindNewer_->setAccessibleName("较晚的查找结果");
    transcriptFindNewer_->setToolTip("较晚的结果（Shift + 回车）");
    auto *closeFind = button("关闭", transcriptFind_);
    closeFind->setAccessibleName("关闭会话查找");
    for (auto *entry : {transcriptFindOlder_, transcriptFindNewer_, closeFind}) {
        entry->setProperty("ghost", true);
        entry->setProperty("small", true);
        findRow->addWidget(entry);
    }
    workLayout->addWidget(transcriptFind_);
    transcriptFind_->hide();

    transcript_ = new Transcript(work);
    transcript_->setObjectName("transcript");
    transcript_->setOpenLinks(false);
    transcript_->setOpenExternalLinks(false);
    transcript_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(transcript_, &QTextBrowser::customContextMenuRequested, this, &Window::showTranscriptMenu);
    auto baseFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    baseFont.setPointSizeF(12.5);
    transcript_->document()->setDefaultFont(baseFont);
    transcript_->document()->setDocumentMargin(7);
    workLayout->addWidget(transcript_, 1);

    approvalCard_ = new QFrame(work);
    approvalCard_->setObjectName("approvalCard");
    auto *permission = new QVBoxLayout(approvalCard_);
    permission->setContentsMargins(9, 7, 9, 8);
    auto *permissionHead = new QHBoxLayout;
    permissionHead->addWidget(label("需要审批", "approvalLabel", approvalCard_));
    approvalTitle_ = new ElidedLabel("", approvalCard_);
    approvalTitle_->setObjectName("singleApprovalTitle");
    approvalTitle_->setTextFormat(Qt::PlainText);
    permissionHead->addWidget(approvalTitle_, 1);
    approvalChoice_ = new QComboBox(approvalCard_);
    approvalChoice_->setObjectName("pendingApprovalChoice");
    approvalChoice_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    approvalChoice_->setMinimumContentsLength(3);
    approvalChoice_->setAccessibleName("选择要审阅的审批请求");
    permissionHead->addWidget(approvalChoice_, 1);
    reject_ = button("拒绝", approvalCard_);
    reject_->setObjectName("rejectApproval");
    allow_ = button("允许一次", approvalCard_, true);
    allow_->setObjectName("allowOnce");
    permissionHead->addWidget(reject_);
    permissionHead->addWidget(allow_);
    permission->addLayout(permissionHead);
    approvalBody_ = new QPlainTextEdit(approvalCard_);
    approvalBody_->setObjectName("permissionBody");
    approvalBody_->setAccessibleName("审批请求详情");
    approvalBody_->setReadOnly(true);
    approvalBody_->setFixedHeight(90);
    permission->addWidget(approvalBody_);
    approvalDetailToggle_ = button("展开详情", approvalCard_);
    approvalDetailToggle_->setObjectName("approvalDetailToggle");
    approvalDetailToggle_->setProperty("small", true);
    approvalDetailToggle_->setProperty("ghost", true);
    approvalDetailToggle_->hide();
    permission->addWidget(approvalDetailToggle_, 0, Qt::AlignLeft);
    connect(approvalBody_->verticalScrollBar(), &QScrollBar::rangeChanged,
            this, &Window::updateApprovalDetailToggle);
    connect(approvalDetailToggle_, &QPushButton::clicked, this, [this] {
        approvalDetailExpanded_ = !approvalDetailExpanded_;
        approvalBody_->setFixedHeight(approvalDetailExpanded_ ? qBound(90, height() / 3, 300) : 90);
        updateApprovalDetailToggle();
    });
    workLayout->addWidget(approvalCard_);

    questionCard_ = new QFrame(work);
    questionCard_->setObjectName("agentQuestionCard");
    questionCard_->hide();
    auto *questionRow = new QHBoxLayout(questionCard_);
    questionRow->setContentsMargins(10, 5, 8, 5);
    questionRow->setSpacing(8);
    auto *questionLabel = label("Antigravity 等待你的回答", "agentQuestionLabel", questionCard_);
    questionLabel->setWordWrap(true);
    questionRow->addWidget(questionLabel, 1);
    auto *reviewQuestion = button("查看提问…", questionCard_);
    reviewQuestion->setObjectName("reviewAgentQuestion");
    reviewQuestion->setProperty("small", true);
    reviewQuestion->setAccessibleName("查看 Antigravity 的提问");
    questionRow->addWidget(reviewQuestion);
    connect(reviewQuestion, &QPushButton::clicked, this, &Window::showQuestion);
    workLayout->addWidget(questionCard_);

    queuedCard_ = new QFrame(work);
    queuedCard_->setObjectName("queueCard");
    auto *queued = new QHBoxLayout(queuedCard_);
    queued->setContentsMargins(10, 4, 8, 4);
    queued->setSpacing(6);
    queueState_ = label("", "queueState", queuedCard_);
    queueState_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    queuedText_ = new QueuePreviewLabel(queuedCard_);
    auto *previewQueued = button("预览", queuedCard_);
    previewQueued->setObjectName("previewQueuedDraft");
    previewQueued->setAccessibleName("预览排队消息");
    previewQueued->setToolTip("只读查看完整消息和附件，不会发送");
    previewQueued->setProperty("small", true);
    previewQueued->setProperty("ghost", true);
    connect(previewQueued, &QPushButton::clicked, this, &Window::previewQueue);
    runQueued_ = button("运行", queuedCard_);
    runQueued_->setObjectName("runQueuedDraft");
    runQueued_->setAccessibleName("运行排队消息");
    runQueued_->setToolTip("运行排队消息，不发送编辑框里的草稿");
    runQueued_->setProperty("small", true);
    restoreQueued_ = button("取回草稿", queuedCard_);
    restoreQueued_->setObjectName("restoreQueuedDraft");
    restoreQueued_->setProperty("small", true);
    restoreQueued_->setProperty("ghost", true);
    queued->addWidget(queueState_);
    queued->addWidget(queuedText_, 1);
    queued->addWidget(previewQueued);
    queued->addWidget(restoreQueued_);
    queued->addWidget(runQueued_);
    workLayout->addWidget(queuedCard_);

    auto *composerFrame = new ComposerFrame(work);
    composerFrame->attachmentDrag.currentView = [this] { return sessionViewSerial_; };
    composerFrame->dropFiles = [this](const auto &paths) { appendFiles(paths, {}); };
    composer_ = composerFrame;
    composer_->setObjectName("composerCard");
    auto *composerLayout = new QVBoxLayout(composer_);
    composerLayout->setContentsMargins(10, 9, 10, 9);
    composerLayout->setSpacing(6);
    files_ = new QWidget(composer_);
    auto *fileGrid = new QGridLayout(files_);
    fileGrid->setContentsMargins(3, 0, 3, 0);
    fileGrid->setSpacing(4);
    fileGrid->setColumnStretch(4, 1);
    attachmentTrayToggle_ = button({}, files_);
    attachmentTrayToggle_->setObjectName("attachmentTrayToggle");
    attachmentTrayToggle_->setProperty("ghost", true);
    attachmentTrayToggle_->setProperty("small", true);
    attachmentTrayToggle_->hide();
    connect(attachmentTrayToggle_, &QPushButton::clicked, this, [this] {
        attachmentTrayExpanded_ = !attachmentTrayExpanded_;
        syncAttachmentTray();
    });
    auto *collapseAttachmentTray = new QShortcut(QKeySequence(Qt::Key_Escape), files_);
    collapseAttachmentTray->setContext(Qt::WidgetWithChildrenShortcut);
    collapseAttachmentTray->setAutoRepeat(false);
    collapseAttachmentTray->setEnabled(false);
    collapseAttachmentTray->setObjectName("collapseAttachmentTrayShortcut");
    connect(collapseAttachmentTray, &QShortcut::activated, this, [this] {
        // Popup menus keep Escape for dismissing the menu itself.
        if (!attachmentTrayExpanded_ || QApplication::activePopupWidget())
            return;
        attachmentTrayExpanded_ = false;
        syncAttachmentTray();
        // Hiding the focused chip can change focus. Restore it after the
        // surviving toggle and the rows have reached their new state.
        attachmentTrayToggle_->setFocus(Qt::ShortcutFocusReason);
    });
    composerLayout->addWidget(files_);
    attachmentNotice_ = new QWidget(composer_);
    attachmentNotice_->setObjectName("attachmentIntakeNotice");
    auto *attachmentNoticeRow = new QHBoxLayout(attachmentNotice_);
    attachmentNoticeRow->setContentsMargins(3, 0, 0, 0);
    attachmentNoticeRow->setSpacing(4);
    attachmentNoticeText_ = label({}, "attachmentIntakeNoticeText", attachmentNotice_);
    attachmentNoticeText_->setWordWrap(true);
    attachmentNoticeText_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    attachmentNoticeRow->addWidget(attachmentNoticeText_, 1);
    auto *dismissAttachmentNotice = button("×", attachmentNotice_);
    dismissAttachmentNotice->setObjectName("dismissAttachmentIntakeNotice");
    dismissAttachmentNotice->setProperty("small", true);
    dismissAttachmentNotice->setProperty("ghost", true);
    dismissAttachmentNotice->setAccessibleName("关闭附件提示");
    dismissAttachmentNotice->setToolTip("关闭附件提示，不移除附件");
    attachmentNoticeRow->addWidget(dismissAttachmentNotice, 0, Qt::AlignTop);
    connect(dismissAttachmentNotice, &QPushButton::clicked, this, [this, dismissAttachmentNotice] {
        const bool restoreFocus = dismissAttachmentNotice->hasFocus();
        showAttachmentNotice();
        if (restoreFocus && input_->isEnabled())
            input_->setFocus(Qt::OtherFocusReason);
    });
    attachmentNotice_->hide();
    composerLayout->addWidget(attachmentNotice_);
    undoAttachment_ = button("撤销移除附件", composer_);
    undoAttachment_->setObjectName("undoAttachmentRemoval");
    undoAttachment_->setProperty("ghost", true);
    undoAttachment_->setProperty("small", true);
    undoAttachment_->hide();
    composerLayout->addWidget(undoAttachment_, 0, Qt::AlignLeft);
    connect(undoAttachment_, &QPushButton::clicked, this, &Window::restoreRemovedAttachment);
    auto *edit = new ComposerEdit(composer_);
    edit->setObjectName("composerEdit");
    edit->setAccessibleName("消息输入");
    edit->setPlaceholderText("描述任务，输入 @ 引用文件，或拖入附件…");
    edit->focusChanged = [this](bool focused) {
        composer_->setProperty("focused", focused);
        composer_->style()->unpolish(composer_);
        composer_->style()->polish(composer_);
        composer_->update();
    };
    edit->attachmentDrag.currentView = composerFrame->attachmentDrag.currentView;
    edit->attachmentHover = [composerFrame](qsizetype count) { composerFrame->showDropTarget(count); };
    edit->attachments = [this](const auto &paths, const auto &image) { appendFiles(paths, image); };
    input_ = edit;
    composerLayout->addWidget(input_);
    auto *composerRow = new QHBoxLayout;
    composerActions_ = composerRow;
    composerRow->setSpacing(5);
    add_ = button("附件", composer_);
    add_->setObjectName("addAttachments");
    add_->setProperty("ghost", true);
    setLineIcon(add_, Icon::Attachment);
    add_->setAccessibleName("添加附件");
    add_->setToolTip("选择或拖入文件和文件夹，发送前可移除");
    auto *attachments = new QMenu(add_);
    auto *addFiles = attachments->addAction("选择文件…", this, [this] { chooseAttachment(false); });
    addFiles->setObjectName("chooseAttachmentFiles");
    auto *addFolder = attachments->addAction("选择文件夹…", this, [this] { chooseAttachment(true); });
    addFolder->setObjectName("chooseAttachmentFolder");
    addFiles->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A));
    addFolder->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O));
    addFiles->setShortcutVisibleInContextMenu(true);
    addFolder->setShortcutVisibleInContextMenu(true);
    addAction(addFiles);
    addAction(addFolder);
    attachments->addSeparator();
    attachments->addAction("粘贴截图或文件", input_, &QPlainTextEdit::paste);
    clearAttachments_ = attachments->addAction("移除全部附件", this, [this] { removeDraftAttachments(current_); });
    clearAttachments_->setObjectName("clearDraftAttachments");
    clearAttachments_->setEnabled(false);
    add_->setMenu(attachments);
    isolated_ = button("项目目录", composer_);
    isolated_->setCheckable(true);
    isolated_->setProperty("pill", true);
    isolated_->setToolTip("从项目当前提交创建独立 Git 工作树");
    setLineIcon(isolated_, Icon::Folder);
    commands_ = new QToolButton(composer_);
    commands_->setText("/");
    commands_->setAccessibleName("斜杠命令");
    commands_->setToolTip("斜杠命令");
    commands_->setProperty("ghost", true);
    commands_->setProperty("pill", true);
    commands_->setPopupMode(QToolButton::InstantPopup);
    commandMenu_ = new QMenu(commands_);
    commands_->setMenu(commandMenu_);
    model_ = new QToolButton(composer_);
    model_->setText("模型");
    model_->setProperty("pill", true);
    model_->setProperty("ghost", true);
    model_->setMaximumWidth(120);
    model_->setPopupMode(QToolButton::InstantPopup);
    modelMenu_ = new QMenu(model_);
    model_->setMenu(modelMenu_);
    effort_ = new QToolButton(composer_);
    effort_->setText("思考");
    effort_->setObjectName("effortControl");
    effort_->setPopupMode(QToolButton::InstantPopup);
    effort_->setProperty("ghost", true);
    effort_->setProperty("pill", true);
    effortMenu_ = new QMenu(effort_);
    effort_->setMenu(effortMenu_);
    effort_->hide();
    connect_ = button("连接", composer_);
    connect_->setObjectName("connectAntigravity");
    loginHelp_ = button("登录帮助", composer_);
    loginHelp_->setObjectName("terminalLoginHelp");
    loginHelp_->setProperty("ghost", true);
    loginHelp_->hide();
    stop_ = button("", composer_);
    stop_->setProperty("ghost", true);
    stop_->setAccessibleName("停止");
    stop_->setToolTip("停止运行");
    stop_->setFixedWidth(30);
    setLineIcon(stop_, Icon::Stop);
    queue_ = button("排队", composer_);
    queue_->setObjectName("queueDraft");
    queue_->setToolTip("排到下一轮；当前任务正常结束后运行。");
    queue_->setAccessibleDescription(queue_->toolTip());
    send_ = button("", composer_, true);
    send_->setObjectName("sendPrompt");
    send_->setAccessibleName("发送消息");
    const QKeySequence submitKey(Qt::CTRL | Qt::Key_Return);
    submitKeyLabel_ = submitKey.toString(QKeySequence::NativeText);
    composerRow->addWidget(add_);
    composerRow->addWidget(isolated_);
    composerRow->addWidget(model_);
    composerRow->addWidget(effort_);
    composerRow->addWidget(commands_);
    composerRow->addStretch();
    composerRow->addWidget(connect_);
    composerRow->addWidget(queue_);
    composerRow->addWidget(stop_);
    composerRow->addWidget(send_);
    composerLayout->addLayout(composerRow);
    connectionNotice_ = label({}, "connectionNotice", composer_);
    connectionNotice_->setWordWrap(true);
    connectionNotice_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    connectionNotice_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    connectionNotice_->hide();
    auto *connectionRow = new QHBoxLayout;
    connectionActions_ = connectionRow;
    connectionRow->addWidget(connectionNotice_, 1);
    connectionRow->addWidget(loginHelp_, 0, Qt::AlignVCenter);
    connectionSettings_ = button("设置 CLI 路径…", composer_);
    connectionSettings_->setObjectName("connectionSettings");
    connectionSettings_->setProperty("small", true);
    connectionSettings_->setProperty("ghost", true);
    connectionSettings_->hide();
    connectionRow->addWidget(connectionSettings_, 0, Qt::AlignVCenter);
    composerLayout->addLayout(connectionRow);
    connect(connectionSettings_, &QPushButton::clicked, this, [this] {
        const auto recovery = controller_.runtime(current_).recovery;
        if (recovery == ConnectionRecovery::DriverUnavailable)
            showExtension();
        else if (recovery == ConnectionRecovery::ImportedProject) {
            const auto *thread = controller_.thread(current_);
            if (!thread)
                return;
            const auto project = thread->project;
            action([this, project] {
                controller_.confirmImportedProject(project);
                if (connect_->isVisible())
                    connect_->setFocus(Qt::OtherFocusReason);
                info("已确认原项目目录。可以手动连接，会话和草稿仍保留。");
            });
        } else {
            showSettings();
        }
    });
    workLayout->addWidget(composer_);
    auto *composerFeedback = new QStackedWidget(lane);
    composerFeedback->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *composerStatus = new QWidget(composerFeedback);
    auto *composerStatusRow = new QHBoxLayout(composerStatus);
    composerStatusRow->setContentsMargins(0, 0, 0, 0);
    composerStatusRow->setSpacing(6);
    composerHint_ = label({}, "composerFootnote", composerStatus);
    composerHint_->setAlignment(Qt::AlignCenter);
    composerStatusRow->addWidget(composerHint_);
    retryAutosave_ = button("重试保存", composerStatus);
    retryAutosave_->setObjectName("retryAutosave");
    retryAutosave_->setProperty("small", true);
    retryAutosave_->setProperty("ghost", true);
    retryAutosave_->setToolTip("只保存当前会话的本地内容，不发送消息");
    retryAutosave_->setAccessibleDescription(retryAutosave_->toolTip());
    retryAutosave_->hide();
    composerStatusRow->addWidget(retryAutosave_);
    connect(retryAutosave_, &QPushButton::clicked, this, [this] {
        const bool restoreFocus = retryAutosave_->hasFocus();
        if (controller_.retryAutosave(current_) && restoreFocus && input_->isEnabled())
            input_->setFocus(Qt::OtherFocusReason);
    });
    auto *dropHint = label("松开添加附件，不会发送", "composerDropFeedback", composerFeedback);
    dropHint->setAlignment(Qt::AlignCenter);
    composerFeedback->addWidget(composerStatus);
    composerFeedback->addWidget(dropHint);
    composerFrame->dropFeedback = [feedback = QPointer<QStackedWidget>(composerFeedback),
                                   hint = QPointer<QLabel>(dropHint)](qsizetype count) {
        if (!feedback || !hint)
            return;
        if (count > 0)
            hint->setText(count == 1 ? QString("松开添加附件，不会发送") :
                                      QString("%1 项待添加 · 不会发送").arg(count));
        feedback->setCurrentIndex(count > 0 ? 1 : 0);
    };
    auto *composerNotes = new QHBoxLayout;
    composerNotes->addStretch();
    composerNotes->addWidget(composerFeedback);
    cuaMode_ = button("Computer Use · 已选", lane);
    cuaMode_->setObjectName("composerCuaMode");
    cuaMode_->setProperty("small", true);
    cuaMode_->setProperty("ghost", true);
    cuaMode_->setAccessibleName("本会话已选择 Computer Use，查看诊断或停用");
    cuaMode_->setToolTip("仅表示本会话已选择桌面控制，不代表驱动或系统权限已就绪。");
    auto *cuaOptions = new QMenu(cuaMode_);
    cuaOptions->addAction("打开诊断…", this, &Window::showExtension);
    disableCua_ = cuaOptions->addAction("在本会话停用", this, [this] {
        action([this] { controller_.setCua(current_, false); });
    });
    disableCua_->setObjectName("disableComposerCua");
    cuaMode_->setMenu(cuaOptions);
    cuaMode_->hide();
    composerNotes->addWidget(cuaMode_);
    composerNotes->addStretch();
    workLayout->addLayout(composerNotes);
    welcomeSpace_ = new QWidget(lane);
    workLayout->addWidget(welcomeSpace_, 4);
    pages_->addWidget(work);
    main->addWidget(pages_, 1);

    review_ = new ReviewPanel(controller_, splitter);
    splitter->addWidget(rail);
    splitter->addWidget(conversation);
    splitter->addWidget(review_);
    review_->hide();
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 10);
    splitter->setStretchFactor(2, 0);
    splitter->setSizes({sidebarWidth_, 650, reviewWidth_});
    bool hasWidth = false;
    try {
        const int preferredWidth = controller_.setting("reviewPaneWidth").toInt(&hasWidth);
        if (hasWidth)
            reviewWidth_ = qBound(review_->minimumWidth(), preferredWidth, review_->maximumWidth());
    } catch (const Failure &) {
        // A layout preference is optional and must not keep the app from opening.
    }
    reviewWidthTimer_.setSingleShot(true);
    reviewWidthTimer_.setInterval(300);
    connect(&reviewWidthTimer_, &QTimer::timeout, this, &Window::saveReviewWidth);
    connect(splitter, &QSplitter::splitterMoved, this, [this, splitter](int, int handle) {
        if (handle != 2 || review_->isHidden())
            return;
        const int preferred = qBound(review_->minimumWidth(), splitter->sizes().at(2), review_->maximumWidth());
        if (preferred == reviewWidth_)
            return;
        reviewWidth_ = preferred;
        reviewWidthTimer_.start();
    });

    auto *fileMenu = menuBar()->addMenu("项目");
    fileMenu->addAction("打开项目…", QKeySequence::Open, this, &Window::chooseProject);
    fileMenu->addAction("新会话", QKeySequence::New, this, &Window::createSession);
    fileMenu->addAction("导入 Antigravity 会话…", this, [this] {
        if (project_.isEmpty())
            return info("请先选择项目。");
        info("正在读取该项目的 Antigravity 会话…");
        controller_.listRemote(project_);
    })->setObjectName("importAntigravitySessions");
    fileMenu->addAction("导入 Orbite 0.7 资料…", this, &Window::importLegacy);
    fileMenu->addSeparator();
    auto *exportText = fileMenu->addAction("导出当前会话正文…", this, [this] { exportConversation(current_); });
    exportText->setObjectName("exportConversation");
    connect(fileMenu, &QMenu::aboutToShow, this, [this, exportText] {
        const auto *thread = controller_.thread(current_);
        exportText->setEnabled(thread && !thread->messages.isEmpty() && !controller_.runtime(current_).busy());
    });
    auto *viewMenu = menuBar()->addMenu("视图");
    viewMenu->addAction("工作台", QKeySequence(Qt::CTRL | Qt::Key_1), this, &Window::showHome);
    auto *showSidebar = viewMenu->addAction("显示项目侧栏");
    sidebarAction_ = showSidebar;
    showSidebar->setObjectName("showProjectSidebar");
    showSidebar->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_B));
    showSidebar->setCheckable(true);
    showSidebar->setChecked(true);
    const auto updateSidebarTooltip = [sidebarButton, showSidebar](bool show) {
        const auto verb = show ? QStringLiteral("隐藏项目侧栏") : QStringLiteral("显示项目侧栏");
        sidebarButton->setAccessibleName(verb);
        sidebarButton->setToolTip(verb + " · " + showSidebar->shortcut().toString(QKeySequence::NativeText));
    };
    updateSidebarTooltip(true);
    connect(sidebarButton, &QPushButton::toggled, showSidebar, &QAction::setChecked);
    connect(showSidebar, &QAction::toggled, this,
            [this, splitter, rail, sidebarButton, updateSidebarTooltip](bool show) {
        if (show && sidebarSuppressedForReview_) {
            // An explicit sidebar request in a two-pane layout takes priority.
            sidebarSuppressedForReview_ = false;
            displayReview(false);
        }
        const QSignalBlocker guard(sidebarButton);
        sidebarButton->setChecked(show);
        updateSidebarTooltip(show);
        static_cast<PageStack *>(pages_)->cancelFlip();
        auto sizes = splitter->sizes();
        if (show) {
            sizes[0] = sidebarWidth_;
            sizes[1] = qMax(420, sizes[1] - sidebarWidth_ - splitter->handleWidth());
            rail->show();
            splitter->setSizes(sizes);
        } else {
            const auto *focused = QApplication::focusWidget();
            const bool returnsFocus = focused && (focused == rail || rail->isAncestorOf(focused));
            if (sizes[0] > 0)
                sidebarWidth_ = sizes[0];
            rail->hide();
            if (returnsFocus) {
                if (input_->isVisible() && input_->isEnabled())
                    input_->setFocus(Qt::ShortcutFocusReason);
                else
                    sidebarButton->setFocus(Qt::ShortcutFocusReason);
            }
        }
    });
    auto *switchSessionAction = viewMenu->addAction(
        "快速切换会话…", QKeySequence(Qt::CTRL | Qt::Key_P), this, &Window::switchSession);
    switchSessionAction->setObjectName("quickSwitchSession");
    quickSwitch->setToolTip("快速切换会话 · " + switchSessionAction->shortcut().toString(QKeySequence::NativeText));
    connect(quickSwitch, &QPushButton::clicked, switchSessionAction, &QAction::trigger);
    viewMenu->addAction("搜索会话", QKeySequence(Qt::CTRL | Qt::Key_K), this, [this, showSidebar] {
        showSidebar->setChecked(true);
        search_->setFocus(Qt::ShortcutFocusReason);
    });
    viewMenu->addAction("切换审阅", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R), this,
                        [this] { displayReview(review_->isHidden()); });
    auto *reduceMotion = viewMenu->addAction("减少动态效果");
    reduceMotion->setObjectName("reduceMotion");
    reduceMotion->setCheckable(true);
    reduceMotion->setChecked(controller_.setting("reduceMotion") == "true");
    connect(reduceMotion, &QAction::toggled, this, [this](bool reduced) {
        static_cast<PageStack *>(pages_)->cancelFlip();
        action([this, reduced] { controller_.setSetting("reduceMotion", reduced ? "true" : "false"); });
    });
    viewMenu->addAction("设置…", QKeySequence::Preferences, this, &Window::showSettings);
    menuBar()->addMenu("扩展")->addAction("Computer Use…", this, &Window::showExtension)
        ->setObjectName("showComputerUseDiagnostics");
    auto *about = menuBar()->addMenu("帮助")->addAction("关于 Orbite");
    about->setObjectName("aboutOrbite");
    about->setMenuRole(QAction::AboutRole);
    connect(about, &QAction::triggered, this, [this] {
        auto *dialog = findChild<QDialog *>("aboutOrbiteDialog", Qt::FindDirectChildrenOnly);
        if (!dialog) {
            dialog = new QDialog(this);
            dialog->setObjectName("aboutOrbiteDialog");
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowTitle("关于 Orbite");
            dialog->resize(560, 138);
            auto *layout = new QVBoxLayout(dialog);
            auto *label = new QLabel("构建信息（反馈问题时可附上这一行）", dialog);
            auto *identity = new QLineEdit(buildIdentity(), dialog);
            identity->setObjectName("aboutBuildIdentity");
            identity->setAccessibleName("构建信息");
            identity->setReadOnly(true);
            identity->setCursorPosition(0);
            label->setBuddy(identity);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
            connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
            layout->addWidget(label);
            layout->addWidget(identity);
            layout->addWidget(buttons);
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });

    transcriptTimer_.setSingleShot(true);
    transcriptTimer_.setInterval(64);
    connect(&transcriptTimer_, &QTimer::timeout, this, [this] { renderTranscript(); });
    connect(open, &QPushButton::clicked, this, &Window::chooseProject);
    connect(homeButton_, &QPushButton::clicked, this, &Window::showHome);
    connect(sideNew, &QPushButton::clicked, this, &Window::createSession);
    connect(newButton_, &QPushButton::clicked, this, &Window::createSession);
    connect(home_, &Workbench::openProject, this, &Window::chooseProject);
    connect(home_, &Workbench::newSessionRequested, this, [this](const QString &id) {
        if (!id.isEmpty() && id == project_ && current_.isEmpty())
            createSession();
    });
    connect(home_, &Workbench::projectFolderDropped, this, &Window::openPath);
    connect(home_, &Workbench::threadSelected, this, [this](const QString &id) {
        selectThread(id);
        rebuildNavigation();
        // The activated row leaves the focus chain when the workbench hides.
        if (input_->isVisible() && input_->isEnabled() && !input_->isReadOnly())
            input_->setFocus(Qt::OtherFocusReason);
        else if (transcript_->isVisible())
            transcript_->setFocus(Qt::OtherFocusReason);
    });
    connect(home_, &Workbench::projectSelected, this, [this](const QString &id) {
        project_ = id;
        selectThread({});
        rebuildNavigation();
    });
    connect(moreButton_, &QPushButton::clicked, this, [this] {
        threadMenu(moreButton_->mapToGlobal(QPoint(0, moreButton_->height())), current_);
    });
    connect(reviewButton_, &QPushButton::toggled, this, &Window::displayReview);
    connect(review_, &ReviewPanel::dismissed, this, [this] { displayReview(false); });
    connect(review_, &ReviewPanel::reference, this, [this](const QString &path, int line) {
        auto location = path;
        if (line > 0)
            location += ":" + QString::number(line);
        if (input_->isEnabled()) {
            input_->moveCursor(QTextCursor::End);
            input_->insertPlainText((input_->toPlainText().isEmpty() ? QString() : QString("\n")) +
                                    QString("请查看“%1”：").arg(location));
            input_->setFocus();
        }
    });
    connect(settings, &QPushButton::clicked, this, &Window::showSettings);
    connect(extensions, &QPushButton::clicked, this, &Window::showExtension);
    connect(search_, &QLineEdit::textChanged, this, [this] {
        closeTranscriptFind(true);
        clearSearchHighlight();
        rebuildNavigation();
    });
    auto *openFind = new QShortcut(QKeySequence(QKeySequence::Find), this);
    connect(openFind, &QShortcut::activated, this, &Window::showTranscriptFind);
    connect(transcriptQuery_, &QLineEdit::textChanged, this, [this] { findInTranscript(0); });
    connect(transcriptQuery_, &QLineEdit::returnPressed, this, [this] { findInTranscript(-1); });
    auto *findNewer = new QShortcut(transcriptQuery_);
    findNewer->setKeys({QKeySequence(Qt::SHIFT | Qt::Key_Return), QKeySequence(Qt::SHIFT | Qt::Key_Enter)});
    findNewer->setContext(Qt::WidgetShortcut);
    connect(findNewer, &QShortcut::activated, this, [this] { findInTranscript(1); });
    connect(transcriptFindOlder_, &QPushButton::clicked, this, [this] { findInTranscript(-1); });
    connect(transcriptFindNewer_, &QPushButton::clicked, this, [this] { findInTranscript(1); });
    const auto leaveFind = [this] {
        const bool resumeDraft = transcriptFindFromComposer_;
        closeTranscriptFind(true);
        if (resumeDraft && input_->isVisible() && input_->isEnabled() && !input_->isReadOnly())
            input_->setFocus(Qt::ShortcutFocusReason);
        else
            transcript_->setFocus(Qt::ShortcutFocusReason);
    };
    connect(closeFind, &QPushButton::clicked, this, leaveFind);
    auto *escapeFind = new QShortcut(QKeySequence(Qt::Key_Escape), transcriptFind_);
    escapeFind->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escapeFind, &QShortcut::activated, this, leaveFind);
    auto *clearSearchMark = new QShortcut(QKeySequence(Qt::Key_Escape), transcript_);
    clearSearchMark->setContext(Qt::WidgetShortcut);
    connect(clearSearchMark, &QShortcut::activated, this, [this, leaveFind] {
        if (!transcriptFind_->isHidden())
            leaveFind();
        else
            clearSearchHighlight();
    });
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        if (search_->text().trimmed().isEmpty())
            return;
        QTreeWidgetItem *match = nullptr;
        for (int i = 0; i < nav_->topLevelItemCount(); ++i) {
            auto *project = nav_->topLevelItem(i);
            if (project->childCount() > 1 || (match && project->childCount() == 1)) {
                info("匹配到多个会话，请缩小搜索范围或在侧栏中选择。");
                return;
            }
            if (project->childCount() == 1)
                match = project->child(0);
        }
        if (!match) {
            info("没有匹配的会话。");
            return;
        }
        const auto id = match->data(0, Qt::UserRole + 1).toString();
        nav_->setCurrentItem(match);
        if (revealSearchHit(id))
            return;
        if (input_->isVisible() && input_->isEnabled())
            input_->setFocus(Qt::ShortcutFocusReason);
        else
            nav_->setFocus(Qt::ShortcutFocusReason);
    });
    connect(archiveFilter_, &QCheckBox::toggled, this, &Window::rebuildNavigation);
    connect(nav_, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *item) {
        if (!item->parent() && search_->text().trimmed().isEmpty())
            foldedProjects_.insert(item->data(0, Qt::UserRole).toString());
    });
    connect(nav_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        if (!item->parent() && search_->text().trimmed().isEmpty())
            foldedProjects_.remove(item->data(0, Qt::UserRole).toString());
    });
    connect(nav_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (item) {
            project_ = item->data(0, Qt::UserRole).toString();
            selectThread(item->data(0, Qt::UserRole + 1).toString());
        }
    });
    connect(nav_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item, int) {
        if (item)
            revealSearchHit(item->data(0, Qt::UserRole + 1).toString());
    });
    connect(nav_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &point) {
        auto *item = nav_->itemAt(point);
        if (item) {
            nav_->setCurrentItem(item);
            threadMenu(nav_->viewport()->mapToGlobal(point), item->data(0, Qt::UserRole + 1).toString());
        }
    });
    connect(input_, &QPlainTextEdit::textChanged, this, [this] {
        if (const auto *thread = controller_.thread(current_))
            controller_.setDraft(current_, {input_->toPlainText(), thread->draft.files});
    });
    connect(isolated_, &QPushButton::toggled, this, [this](bool enabled) { controller_.setIsolated(current_, enabled); });
    connect(connect_, &QPushButton::clicked, this, [this] {
        if (controller_.runtime(current_).phase == Phase::NeedAuth)
            controller_.authenticate(current_);
        else
            controller_.connectThread(current_);
    });
    connect(loginHelp_, &QPushButton::clicked, this, [this] {
        showTerminalLogin(controller_.runtime(current_).terminalLogin);
    });
    connect(send_, &QPushButton::clicked, this, [this] {
        if (controller_.runtime(current_).phase == Phase::Running)
            controller_.steer(current_);
        else
            controller_.send(current_);
    });
    connect(stop_, &QPushButton::clicked, this, [this] { controller_.stop(current_); });
    connect(queue_, &QPushButton::clicked, this, [this] { controller_.queueDraft(current_); });
    connect(runQueued_, &QPushButton::clicked, this, [this] { controller_.send(current_, SendSource::Queue); });
    connect(restoreQueued_, &QPushButton::clicked, this, [this] { action([this] { controller_.restoreQueue(current_); }); });
    auto *submit = new QShortcut(submitKey, input_);
    connect(submit, &QShortcut::activated, send_, &QPushButton::click);
    connect(modelMenu_, &QMenu::aboutToShow, this, &Window::buildModelMenu);
    connect(effortMenu_, &QMenu::aboutToShow, this, &Window::buildEffortMenu);
    connect(transcript_, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        const auto turn = transcriptId_ == current_ ? transcriptActivityLinks_.value(url.toString()) : 0;
        if (turn > 0) {
            if (review_->isHidden())
                displayReview(true);
            reviewReturnId_ = current_;
            review_->showActivity(turn);
            // Qt selects the link during keyboard traversal; release this selection
            // so streaming updates do not wait for the reader to leave the panel.
            auto cursor = transcript_->textCursor();
            if (cursor.hasSelection()) {
                cursor.clearSelection();
                transcript_->setTextCursor(cursor);
            }
            review_->focusActivity();
        } else if (url == QUrl("orbite:older") && transcriptId_ == current_ && transcriptFirst_ > 0) {
            renderTranscript(true);
        } else if (transcriptId_ == current_) {
            const auto batch = transcriptAttachmentLinks_.value(url.toString());
            if (batch.isEmpty())
                return;
            const auto directory = controller_.retainedAttachmentDirectory(current_, batch);
            if (directory.isEmpty()) {
                transcriptAttachmentAvailability_.insert(batch, false);
                info("此轮的附件副本目录已不可用，未打开原件。");
                scheduleTranscript();
            } else if (!QDesktopServices::openUrl(QUrl::fromLocalFile(directory))) {
                info("无法在文件管理器中打开附件副本目录。");
            }
        }
    });
    connect(static_cast<Transcript *>(transcript_)->latestButton(), &QPushButton::clicked,
            this, &Window::returnToLatest);
    connect(transcript_, &QTextBrowser::selectionChanged, this, [this] {
        if (!transcript_->textCursor().hasSelection() && transcriptDeferred_) {
            transcriptDeferred_ = false;
            scheduleTranscript();
        }
    });
    connect(commandMenu_, &QMenu::aboutToShow, this, &Window::buildCommandMenu);
    connect(approvalChoice_, &QComboBox::currentIndexChanged, this, &Window::syncApprovalDetail);
    connect(allow_, &QPushButton::clicked, this,
            [this] { controller_.decide(current_, approvalChoice_->currentData().toString(), true); });
    connect(reject_, &QPushButton::clicked, this,
            [this] { controller_.decide(current_, approvalChoice_->currentData().toString(), false); });

    connect(&controller_, &Controller::navigationChanged, this, &Window::rebuildNavigation);
    connect(&controller_, &Controller::autosaveStateChanged, this, [this](const QString &id) {
        if (id == current_)
            syncThread();
    }, Qt::QueuedConnection);
    connect(&controller_, &Controller::threadChanged, this, [this](const QString &id) {
        if (id == current_)
            syncThread();
    });
    connect(&controller_, &Controller::transcriptChanged, this, [this](const QString &id) {
        if (id == current_)
            scheduleTranscript();
    });
    connect(&controller_, &Controller::statusMessage, this, &Window::info);
    connect(&controller_, &Controller::remoteSessions, this, &Window::showRemote);
    connect(&controller_, &Controller::remoteFailed, this, &Window::info);
    connect(&controller_, &Controller::remoteTerminalLogin, this, [this](const QString &project, const QString &command) {
        if (isVisible())
            showTerminalLogin(command, project);
    }, Qt::QueuedConnection);
    connect(&controller_, &Controller::remoteAuthentication, this, [this](bool) {
        QMessageBox prompt(QMessageBox::Question, "连接 Antigravity", "读取会话历史需要 Google 登录。",
                           QMessageBox::Ok | QMessageBox::Cancel, this);
        prompt.setDefaultButton(QMessageBox::Cancel);
        if (prompt.exec() == QMessageBox::Ok)
            controller_.authenticateRemote();
        else
            controller_.cancelRemote();
    });
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        applyAppearance(controller_.setting("theme"));
    });

    const auto selected = controller_.setting("selected");
    if (const auto *thread = controller_.thread(selected)) {
        if (thread->archived)
            archiveFilter_->setChecked(true);
        selectThread(selected);
    } else {
        syncThread();
    }
    rebuildNavigation();
}

void Window::showTerminalLogin(const QString &command, const QString &historyProject)
{
    if (command.isEmpty())
        return;
    const bool history = !historyProject.isEmpty();
    const auto project = controller_.projects().value(historyProject);
    const auto targetId = current_;
    const auto targetView = sessionViewSerial_;
    const auto canReconnect = [this, targetId, targetView, command] {
        const auto *thread = controller_.thread(targetId);
        const auto run = controller_.runtime(targetId);
        return current_ == targetId && sessionViewSerial_ == targetView && thread && !thread->archived &&
               run.phase == Phase::Offline && run.recovery == ConnectionRecovery::TerminalLogin &&
               run.terminalLogin == command;
    };
    if ((history && project.root.isEmpty()) || (!history && !canReconnect()))
        return;
#ifdef Q_OS_WIN
    const QString shell = "PowerShell";
#else
    const QString shell = "终端";
#endif
    QDialog dialog(this);
    dialog.setObjectName("terminalLoginDialog");
    dialog.setWindowTitle("在终端登录 Antigravity");
    dialog.resize(510, 210);
    auto *layout = new QVBoxLayout(&dialog);
    const QString steps = history
        ? "在 %1 中运行下方命令。完成 Google 登录后，点击「重新读取会话」。不会自动导入。"
        : "在 %1 中运行下方命令。完成 Google 登录后，回到 Orbite 点击「重新连接」。草稿不会自动发送。";
    auto *instructions = label(steps.arg(shell), "status", &dialog);
    instructions->setWordWrap(true);
    layout->addWidget(instructions);
    if (history) {
        const auto path = QDir::toNativeSeparators(project.root);
        auto *destination = new ElidedLabel(path, &dialog);
        destination->setObjectName("terminalLoginHistoryPath");
        destination->setTextFormat(Qt::PlainText);
        destination->setAccessibleName("读取会话的原项目：" + path);
        destination->setToolTip(QString("<p>%1</p>").arg(path.toHtmlEscaped()));
        layout->addWidget(destination);
    } else {
        const auto target = controller_.thread(targetId)->title;
        auto *destination = new ElidedLabel("重新连接：" + target, &dialog);
        destination->setObjectName("terminalLoginSessionTarget");
        destination->setTextFormat(Qt::PlainText);
        destination->setAccessibleName("重新连接：" + target);
        layout->addWidget(destination);
    }
    auto *commandView = new QPlainTextEdit(command, &dialog);
    commandView->setObjectName("terminalLoginCommand");
    commandView->setAccessibleName("登录命令");
    commandView->setReadOnly(true);
    commandView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(commandView);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto *copy = buttons->addButton("复制登录命令", QDialogButtonBox::ActionRole);
    copy->setObjectName("copyTerminalLogin");
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(copy, &QPushButton::clicked, &dialog, [this, command, copy] {
        if (copyText_)
            copyText_(command);
        else
            QGuiApplication::clipboard()->setText(command);
        copy->setText("已复制");
    });
    auto *retry = buttons->addButton(history ? "重新读取会话" : "重新连接", QDialogButtonBox::ActionRole);
    retry->setObjectName(history ? "retryTerminalHistory" : "retryTerminalSession");
    retry->setAutoDefault(false);
    if (!history) {
        const auto refreshRetry = [retry, instructions, canReconnect, prompt = steps.arg(shell)] {
            const bool available = canReconnect();
            retry->setEnabled(available);
            instructions->setText(available ? prompt : QString("原会话已切换或不再需要此命令。请关闭后回到目标会话。"));
        };
        connect(this, &Window::sessionViewChanged, &dialog, refreshRetry);
        connect(&controller_, &Controller::threadChanged, &dialog, [targetId, refreshRetry](const QString &id) {
            if (id == targetId)
                refreshRetry();
        });
        refreshRetry();
    }
    connect(retry, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addWidget(buttons);
    commandView->setFocus(Qt::OtherFocusReason);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (history) {
        info("正在重新读取原项目的 Antigravity 会话…");
        controller_.listRemote(historyProject);
    } else if (canReconnect()) {
        controller_.connectThread(targetId);
    }
}

void Window::info(const QString &message)
{
    if (!message.isEmpty())
        statusBar()->showMessage(message, 12000);
}

void Window::action(const std::function<void()> &execute)
{
    try {
        execute();
    } catch (const Failure &error) {
        info(error.text);
    }
}

void Window::chooseProject()
{
    const auto suggested = controller_.projects().value(project_).root;
    const auto path = QFileDialog::getExistingDirectory(this, "打开项目目录", suggested);
    if (!path.isEmpty())
        openPath(path);
}

void Window::openPath(const QString &path)
{
    action([this, path] {
        project_ = controller_.openProject(path);
        const Thread *recent = nullptr;
        for (const auto &thread : controller_.threads()) {
            if (thread.project == project_ && !thread.archived && (!recent || thread.updated > recent->updated))
                recent = &thread;
        }
        if (recent) {
            selectThread(recent->id);
        } else {
            selectThread(controller_.newThread(project_));
            input_->setFocus();
        }
        rebuildNavigation();
    });
}

void Window::createSession()
{
    if (project_.isEmpty()) {
        chooseProject();
        return;
    }
    action([this] {
        archiveFilter_->setChecked(false);
        selectThread(controller_.newThread(project_));
        rebuildNavigation();
        input_->setFocus();
    });
}

void Window::showHome()
{
    project_.clear();
    selectThread({});
    rebuildNavigation();
}

void Window::switchSession()
{
    struct Entry {
        QString id;
        QString title;
        QString workspace;
        QString path;
        QDateTime updated;
    };
    QList<Entry> entries;
    const auto workspaceLabels = qualifiedProjectNames(orderedProjects(controller_.projects()));
    for (const auto &thread : controller_.threads()) {
        if (thread.archived)
            continue;
        const auto project = controller_.projects().value(thread.project);
        if (!project.root.isEmpty())
            entries.append({thread.id, thread.title, workspaceLabels.value(project.id, projectName(project)),
                            project.root, thread.updated});
    }
    std::sort(entries.begin(), entries.end(), [this](const Entry &a, const Entry &b) {
        // Offer another recent session first; the current one is still searchable.
        if ((a.id == current_) != (b.id == current_))
            return b.id == current_;
        return a.updated != b.updated ? a.updated > b.updated : a.id < b.id;
    });

    QDialog dialog(this);
    dialog.setObjectName("sessionSwitcher");
    dialog.setWindowTitle("快速切换会话");
    dialog.resize(520, 318);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 18, 18, 14);
    layout->setSpacing(10);
    auto *query = new QLineEdit(&dialog);
    query->setObjectName("sessionSwitchQuery");
    query->setAccessibleName("按会话名称或工作区搜索");
    query->setPlaceholderText("输入会话名或工作区…");
    query->setClearButtonEnabled(true);
    layout->addWidget(query);

    auto *results = new QTreeWidget(&dialog);
    results->setObjectName("sessionSwitchResults");
    results->setAccessibleName("匹配的会话");
    results->setHeaderLabels({"会话", "工作区", "状态"});
    results->setHeaderHidden(true);
    results->setRootIsDecorated(false);
    results->setUniformRowHeights(true);
    results->setTextElideMode(Qt::ElideRight);
    results->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    results->header()->setStretchLastSection(false);
    results->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    results->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    results->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    results->setColumnWidth(1, 122);
    results->setColumnWidth(2, 126);
    layout->addWidget(results, 1);
    auto *hint = label({}, "caption", &dialog);
    layout->addWidget(hint);
    const auto updateStatus = [&](QTreeWidgetItem *row) {
        const auto id = row->data(0, Qt::UserRole).toString();
        const auto *thread = controller_.thread(id);
        QStringList states;
        if (id == current_)
            states.append("当前");
        if (thread) {
            const auto status = sessionNavigationStatus(*thread, controller_.runtime(id)).text;
            if (!status.isEmpty())
                states.append(status);
        }
        const auto status = states.join(" · ");
        row->setText(2, status);
        row->setToolTip(2, status);
    };
    connect(&controller_, &Controller::threadChanged, &dialog, [&](const QString &id) {
        // Keep the active search and selected row in place while other
        // sessions stream, finish, or request approval.
        for (int i = 0; i < results->topLevelItemCount(); ++i) {
            auto *row = results->topLevelItem(i);
            if (row->data(0, Qt::UserRole).toString() == id) {
                updateStatus(row);
                break;
            }
        }
    });
    constexpr int maxRows = 80;
    const auto refresh = [&] {
        results->clear();
        const auto phrase = query->text().simplified();
        const auto tokens = phrase.split(' ', Qt::SkipEmptyParts);
        // Keep recency within each rank, but don't let dozens of path-only
        // matches hide an older session whose title is the exact query.
        std::array<QList<const Entry *>, 4> ranked;
        int matches = 0;
        for (const auto &entry : entries) {
            int rank = 0;
            if (!phrase.isEmpty()) {
                if (entry.title.compare(phrase, Qt::CaseInsensitive) == 0) {
                    rank = 0;
                } else if (entry.title.startsWith(phrase, Qt::CaseInsensitive)) {
                    rank = 1;
                } else {
                    bool matched = true;
                    bool allInTitle = true;
                    for (const auto &token : tokens) {
                        if (entry.title.contains(token, Qt::CaseInsensitive))
                            continue;
                        allInTitle = false;
                        if (!entry.path.contains(token, Qt::CaseInsensitive)) {
                            matched = false;
                            break;
                        }
                    }
                    if (!matched)
                        continue;
                    rank = allInTitle ? 2 : 3;
                }
            }
            if (matches <= maxRows)
                ++matches;
            if (ranked[rank].size() < maxRows)
                ranked[rank].append(&entry);
            if (phrase.isEmpty() && matches > maxRows)
                break;
        }
        int displayed = 0;
        for (const auto &group : ranked) {
            for (const auto *entry : group) {
                if (displayed >= maxRows)
                    break;
                auto *row = new QTreeWidgetItem(results, {entry->title, entry->workspace});
                row->setData(0, Qt::UserRole, entry->id);
                row->setToolTip(0, "<p>" + entry->title.toHtmlEscaped() + "</p>");
                row->setToolTip(1, "<p>" + QDir::toNativeSeparators(entry->path).toHtmlEscaped() + "</p>");
                updateStatus(row);
                ++displayed;
            }
        }
        results->setCurrentItem(results->topLevelItem(0));
        hint->setText(matches == 0 ? (entries.isEmpty() ? "暂无可切换的会话" : "没有匹配的会话") :
                      matches > maxRows ? "仅显示前 80 条匹配，请缩小搜索范围" :
                      "↑ ↓ 选择   ·   Enter 打开   ·   Esc 取消");
    };
    const auto openSelected = [&] {
        if (results->currentItem())
            dialog.accept();
    };
    connect(query, &QLineEdit::textChanged, &dialog, refresh);
    connect(query, &QLineEdit::returnPressed, &dialog, openSelected);
    connect(results, &QTreeWidget::itemActivated, &dialog, openSelected);
    for (const auto key : {Qt::Key_Up, Qt::Key_Down}) {
        auto *move = new QShortcut(QKeySequence(key), query);
        move->setContext(Qt::WidgetShortcut);
        connect(move, &QShortcut::activated, &dialog, [results, key] {
            const int count = results->topLevelItemCount();
            if (!count)
                return;
            const int row = results->indexOfTopLevelItem(results->currentItem());
            const int next = qBound(0, row + (key == Qt::Key_Up ? -1 : 1), count - 1);
            results->setCurrentItem(results->topLevelItem(next));
            results->scrollToItem(results->currentItem());
        });
    }
    refresh();
    query->setFocus();
    if (dialog.exec() != QDialog::Accepted || !results->currentItem())
        return;
    const auto id = results->currentItem()->data(0, Qt::UserRole).toString();
    const auto *selected = controller_.thread(id);
    if (!selected || selected->archived)
        return;
    archiveFilter_->setChecked(false);
    selectThread(id);
    rebuildNavigation();
    if (input_->isEnabled())
        input_->setFocus(Qt::ShortcutFocusReason);
}

static bool transcriptFitsFlipPreparation(const Thread *destination)
{
    if (!destination)
        return true;
    // A flip paints the destination before the normal deferred transcript
    // render. Avoid pulling large Markdown layouts or attachment lookups
    // into the navigation click just to make a snapshot.
    if (destination->messages.size() > 80)
        return false;
    qsizetype textBudget = 24 * 1024;
    qsizetype toolBudget = 64;
    for (const auto &message : destination->messages) {
        if (!message.attachmentBatch.isEmpty() || message.text.size() > textBudget ||
            message.tools.size() > toolBudget)
            return false;
        textBudget -= message.text.size();
        toolBudget -= message.tools.size();
    }
    return true;
}

void Window::selectThread(const QString &id)
{
    auto *stack = static_cast<PageStack *>(pages_);
    const auto *destination = controller_.thread(id);
    const int nextPage = destination ? 1 : 0;
    constexpr qint64 extraPaintBudgetMs = 24;
    QElapsedTimer capture;
    QPixmap previous;
    qint64 sourceMs = 0;
    if (id != current_ || stack->currentIndex() != nextPage)
        stack->cancelFlip();
    if (stack->wantsFlip(nextPage)) {
        if (controller_.setting("reduceMotion") == "true") {
            qCDebug(pageMotionLog) << "reduced motion";
        } else if (!transcriptFitsFlipPreparation(destination)) {
            qCDebug(pageMotionLog) << "destination transcript deferred without flip";
        } else {
            capture.start();
            previous = stack->captureSurface();
            sourceMs = capture.elapsed();
            qCDebug(pageMotionLog) << "source grab ms" << sourceMs << previous.size();
        }
    }
    if (id != current_) {
        ++sessionViewSerial_;
        attachmentTrayExpanded_ = false;
        showAttachmentNotice();
        closeTranscriptFind(false);
        clearSearchHighlight();
        searchHistoryEnd_ = 0;
        static_cast<Transcript *>(transcript_)->setHistorical(false);
    }
    const bool changedSession = current_ != id;
    current_ = id;
    if (changedSession) {
        // The next transcript can be deferred until the event loop, but the
        // old conversation must never be shown under the new session header.
        transcriptId_.clear();
        transcriptDeferred_ = false;
        transcript_->clear();
        emit sessionViewChanged();
    }
    if (const auto *thread = controller_.thread(id)) {
        project_ = thread->project;
        if (changedSession && foldedProjects_.remove(project_)) {
            const QSignalBlocker guard(nav_);
            for (auto index = 0; index < nav_->topLevelItemCount(); ++index) {
                auto *branch = nav_->topLevelItem(index);
                if (branch->data(0, Qt::UserRole).toString() == project_) {
                    branch->setExpanded(true);
                    break;
                }
            }
        }
    }
    action([this, id] { controller_.setSetting("selected", id); });
    syncThread();
    scheduleTranscript();
    if (!capture.isValid())
        return;

    // Switching and populating the live page is required even without motion.
    // Budget only the extra work for animation, not that unavoidable navigation.
    const auto navigationMs = capture.restart() - sourceMs;
    qCDebug(pageMotionLog) << "live navigation ms" << navigationMs << stack->currentIndex();
    if (previous.isNull() || sourceMs >= extraPaintBudgetMs || stack->currentIndex() != nextPage)
        return;
    if (nextPage == 1 && transcript_->isVisible()) {
        transcriptTimer_.stop();
        renderTranscript();
    }
    if (sourceMs + capture.elapsed() >= extraPaintBudgetMs) {
        qCDebug(pageMotionLog) << "animation budget exceeded before destination capture";
        return;
    }
    auto next = stack->captureSurface();
    const auto extraMs = sourceMs + capture.elapsed();
    qCDebug(pageMotionLog) << "total extra animation preparation ms" << extraMs << next.size();
    if (extraMs < extraPaintBudgetMs)
        stack->startFlip(std::move(previous), std::move(next), nextPage == 1);
}

void Window::rebuildNavigation()
{
    const QSignalBlocker guard(nav_);
    const auto query = search_->text().trimmed();
    const bool archived = archiveFilter_->isChecked();
    const auto *selectedBefore = nav_->currentItem();
    const bool selectedInTree = selectedBefore && selectedBefore->data(0, Qt::UserRole).toString() == project_ &&
                                selectedBefore->data(0, Qt::UserRole + 1).toString() == current_;
    const bool preservePosition = query == navigationQuery_ && archived == navigationArchived_ &&
                                  (selectedInTree || (project_ == navigationProject_ && current_ == navigationThread_));
    navigationQuery_ = query;
    navigationArchived_ = archived;
    navigationProject_ = project_;
    navigationThread_ = current_;

    QString anchorProject, anchorThread;
    int anchorTop = 0;
    auto *scroll = nav_->verticalScrollBar();
    const int previousOffset = scroll->value();
    if (preservePosition && previousOffset > 0) {
        const int firstColumnX = nav_->header()->sectionViewportPosition(0) + nav_->header()->sectionSize(0) / 2;
        if (auto *first = nav_->itemAt(firstColumnX, 0)) {
            anchorProject = first->data(0, Qt::UserRole).toString();
            anchorThread = first->data(0, Qt::UserRole + 1).toString();
            anchorTop = nav_->visualItemRect(first).top();
        }
    }

    nav_->clear();
    const auto ordered = orderedProjects(controller_.projects());
    const auto displayNames = qualifiedProjectNames(ordered);
    QTreeWidgetItem *selection = nullptr;
    QTreeWidgetItem *anchor = nullptr;
    for (const auto &project : ordered) {
        QList<const Thread *> threads;
        const auto name = projectName(project);
        const auto byProject = project.root.contains(query, Qt::CaseInsensitive);
        for (const auto &thread : controller_.threads()) {
            if (thread.project != project.id || thread.archived != archived)
                continue;
            bool match = byProject || thread.title.contains(query, Qt::CaseInsensitive);
            if (!match) {
                match = std::any_of(thread.messages.cbegin(), thread.messages.cend(), [&](const Message &message) {
                    return message.text.contains(query, Qt::CaseInsensitive);
                });
            }
            if (match)
                threads << &thread;
        }
        // A project with no archived match is not itself an archive result.
        if (threads.isEmpty() && (archived || !byProject))
            continue;
        std::sort(threads.begin(), threads.end(), [](const auto *a, const auto *b) {
            return a->pinned != b->pinned ? a->pinned : a->updated > b->updated;
        });
        auto *root = new QTreeWidgetItem(nav_, {displayNames.value(project.id, name)});
        root->setData(0, Qt::UserRole, project.id);
        root->setToolTip(0, "<p>" + QDir::toNativeSeparators(project.root).toHtmlEscaped() + "</p>");
        root->setIcon(0, lineIcon(Icon::Folder));
        auto font = root->font(0);
        font.setWeight(QFont::DemiBold);
        root->setFont(0, font);
        const bool expanded = !query.isEmpty() || !foldedProjects_.contains(project.id);
        if (!expanded && project.id == project_ && !current_.isEmpty())
            root->setForeground(0, colors().accent);
        if (project.id == project_ && current_.isEmpty())
            selection = root;
        if (project.id == anchorProject && anchorThread.isEmpty())
            anchor = root;
        for (const auto *thread : threads) {
            const auto text = (thread->pinned ? QString("★  ") : QString()) + thread->title;
            const auto status = sessionRowStatus(*thread, controller_.runtime(thread->id)).text;
            auto *item = new QTreeWidgetItem(root, {text, status});
            item->setForeground(1, colors().accent);
            item->setTextAlignment(1, Qt::AlignVCenter | Qt::AlignRight);
            item->setData(0, Qt::UserRole, project.id);
            item->setData(0, Qt::UserRole + 1, thread->id);
            item->setToolTip(0, text);
            // Selecting a hidden child can implicitly expand the branch in Qt.
            if (expanded && thread->id == current_)
                selection = item;
            if (expanded && project.id == anchorProject && thread->id == anchorThread)
                anchor = item;
        }
        root->setExpanded(expanded);
    }
    if (selection)
        nav_->setCurrentItem(selection);
    const bool emptyFilter = nav_->topLevelItemCount() == 0 && (archived || !query.isEmpty());
    if (emptyFilter) {
        navigationEmptyText_->setText(query.isEmpty() ? QString("还没有归档的会话。") :
            archived ? QString("没有匹配的归档会话。") : QString("没有匹配的项目或会话。"));
        resetNavigationFilter_->setText(query.isEmpty() ? QString("返回会话") : QString("清空搜索"));
    }
    navigationEmpty_->setVisible(emptyFilter);
    // Scanning old sessions should survive a background turn reordering the
    // list. Match by project and session identity, never by a duplicate title.
    if (preservePosition) {
        if (anchor) {
            nav_->scrollToItem(anchor, QAbstractItemView::PositionAtTop);
            const auto newTop = nav_->visualItemRect(anchor).top();
            scroll->setValue(scroll->value() + newTop - anchorTop);
        } else {
            scroll->setValue(previousOffset);
        }
    }
    if (current_.isEmpty())
        home_->rebuild(project_);
}

void Window::syncThread()
{
    const auto *thread = controller_.thread(current_);
    const auto project = controller_.projects().value(project_);
    const auto name = projectName(project);
    const auto run = controller_.runtime(current_);
    projectLabel_->setText(project_.isEmpty() ? "工作台" : name);
    workspaceContext_->setText(thread ? "工作区 · " + name : QString());
    workspaceContext_->setToolTip(project.root);
    projectLabel_->setToolTip(project.root);
    title_->setText(thread ? "›  " + thread->title : QString());
    title_->setToolTip(thread ? thread->title : QString());
    const bool approvals = run.client && !run.client->permissions().isEmpty();
    const bool needsAnswer = run.waitingForQuestion();
    syncQuestion(run, thread && !thread->archived);
    const bool missingCli = run.recovery == ConnectionRecovery::MissingCli;
    const bool driverUnavailable = run.recovery == ConnectionRecovery::DriverUnavailable;
    const bool failed = missingCli || driverUnavailable || run.recovery == ConnectionRecovery::Failed;
    const bool terminal = run.recovery == ConnectionRecovery::TerminalLogin;
    const bool importedProject = run.recovery == ConnectionRecovery::ImportedProject;
    const bool recoveryVisible = thread && !thread->archived && (failed || terminal || importedProject);
    const bool preparationVisible = thread && !thread->archived && !run.preparationError.isEmpty();
    const auto explanation = recoveryVisible ? (run.status.isEmpty() ? QString("未能连接。草稿已保留，可以重试。")
                                                                     : run.status) :
                             preparationVisible ? run.preparationError : QString();
    connectionNotice_->setText(explanation);
    connectionNotice_->setVisible(recoveryVisible || preparationVisible);
    connectionSettings_->setText(importedProject ? "确认原目录" :
                                 driverUnavailable ? "驱动诊断…" : "设置 CLI 路径…");
    connectionSettings_->setVisible(recoveryVisible &&
                                    (importedProject || driverUnavailable || missingCli ||
                                     (terminal && run.terminalLogin.isEmpty())));
    // Recovery is a separate action from sending the draft. Keep Retry
    // next to its explanation so it cannot crowd the main action row.
    if (recoveryVisible && composerActions_->indexOf(connect_) >= 0) {
        composerActions_->removeWidget(connect_);
        connectionActions_->insertWidget(1, connect_, 0, Qt::AlignVCenter);
    } else if (!recoveryVisible && connectionActions_->indexOf(connect_) >= 0) {
        connectionActions_->removeWidget(connect_);
        composerActions_->insertWidget(composerActions_->indexOf(queue_), connect_);
    }
    const auto status = thread ? thread->archived ? QString("已归档") :
                        approvals ? QString("待审批") :
                        needsAnswer ? QString("待回答") :
                        run.busy() || run.phase == Phase::NeedAuth ? run.status :
                        missingCli ? QString("缺少 CLI") : driverUnavailable ? QString("驱动未就绪") :
                        failed ? QString("连接失败") :
                        terminal ? QString("需终端登录") : importedProject ? QString("待确认目录") :
                        preparationVisible ? QString("附件准备失败") :
                        thread->interrupted ? QString("上轮未确认") :
                        run.phase == Phase::Ready ? run.status : QString("未连接") : QString();
    status_->setText(status.isEmpty() ? QString() : "•  " + status);
    status_->setVisible(!status.isEmpty());
    status_->setToolTip(needsAnswer && !approvals ? QString("Antigravity 等待你的回答") : run.status);
    const auto state = approvals || needsAnswer || recoveryVisible || preparationVisible ? QString("approval") :
                       run.busy() || run.phase == Phase::Ready ? QString("active") : QString();
    if (status_->property("state").toString() != state) {
        status_->setProperty("state", state);
        status_->style()->unpolish(status_);
        status_->style()->polish(status_);
    }
    // Give short status labels room before the workspace and title elide.
    // Long transient statuses still elide and keep their full tooltip.
    status_->setFixedWidth(status.isEmpty() ? 0 : qMin(128, status_->fontMetrics().horizontalAdvance(status_->text()) + 6));
    reviewButton_->setVisible(thread);
    newButton_->setVisible(!project_.isEmpty() && (!thread || !thread->messages.isEmpty()));
    moreButton_->setVisible(thread || !project_.isEmpty());
    homeButton_->setChecked(current_.isEmpty() && project_.isEmpty());

    if (removedAttachment_ &&
        (!thread || current_ != removedAttachment_->thread || thread->archived ||
         run.phase == Phase::Preparing || thread->draft.files != removedAttachment_->remaining ||
         thread->messages.size() != removedAttachment_->messageCount ||
         run.draftTransfer != removedAttachment_->draftTransfer))
        removedAttachment_.reset();
    undoAttachment_->setVisible(removedAttachment_.has_value());

    if (!thread) {
        static_cast<ComposerEdit *>(input_)->setWorkspace({}, {});
        pages_->setCurrentIndex(0);
        home_->rebuild(project_);
        displayReview(false);
        return;
    }
    pages_->setCurrentIndex(1);
    const bool fresh = thread->messages.isEmpty() && thread->remote.isEmpty() &&
                       !thread->archived && run.phase != Phase::Running;
    welcomeLead_->setVisible(fresh);
    welcome_->setVisible(fresh);
    welcomeSpace_->setVisible(fresh);
    transcript_->setVisible(!fresh);
    const bool changed = stageId_ != current_;
    stageId_ = current_;
    if (changed)
        transcriptLimit_ = transcriptPageSize_;
    if (input_->toPlainText() != thread->draft.text) {
        const QSignalBlocker guard(input_);
        input_->setPlainText(thread->draft.text);
        input_->moveCursor(QTextCursor::End);
    }
    const bool editable = !thread->archived && run.phase != Phase::Preparing;
    const bool selectedCua = !thread->archived && thread->useCua;
    cuaMode_->setVisible(selectedCua);
    disableCua_->setEnabled(selectedCua);
    if (selectedCua) {
        QString driverState;
        QString driverDetail;
        if (run.recovery == ConnectionRecovery::DriverUnavailable) {
            driverState = "驱动未就绪";
            driverDetail = "桌面控制未接入此会话。可打开诊断查看原因，再手动重连。";
        } else if (run.phase == Phase::NeedAuth) {
            driverState = "待登录";
            driverDetail = "完成 Antigravity 登录后才能配置桌面控制。";
        } else if (run.phase == Phase::Connecting) {
            driverState = "连接中";
            driverDetail = "正在检查驱动并连接此会话，尚未启用桌面控制。";
        } else if (run.client && run.client->ready()) {
            driverState = "已关联";
            driverDetail = "驱动已随本会话配置。系统权限和实际桌面操作仍需单独验证。";
        } else {
            driverState = "待连接";
            driverDetail = "仅在此会话选择了 Computer Use，尚未连接驱动。";
        }
        cuaMode_->setText("Computer Use · " + driverState);
        cuaMode_->setToolTip(driverDetail);
        cuaMode_->setAccessibleName("Computer Use：" + driverState + "。查看诊断或停用");
        cuaMode_->setAccessibleDescription(driverDetail);
    }
    disableCua_->setText(run.phase == Phase::Running ? "停止本轮并停用" :
                        run.phase == Phase::Connecting ? "取消连接并停用" :
                        run.phase == Phase::Preparing ? "取消准备并停用" : "在本会话停用");
    if (changed || !editable)
        static_cast<ComposerFrame *>(composer_)->showDropTarget(0);
    composer_->setAcceptDrops(editable);
    input_->setEnabled(editable);
    add_->setEnabled(editable);
    if (displayedFiles_ != thread->draft.files || changed ||
        (lastPhase_ == Phase::Preparing && run.phase != Phase::Preparing))
        renderFiles(thread->draft);
    files_->setEnabled(editable);
    clearAttachments_->setEnabled(editable && thread->draft.files.size() > 1);
    {
        const QSignalBlocker guard(isolated_);
        if (isolated_->isChecked() != thread->isolated) {
            isolated_->setChecked(thread->isolated);
            setLineIcon(isolated_, thread->isolated ? Icon::Branch : Icon::Folder);
        }
        isolated_->setText(thread->isolated ? "独立工作树" : "项目目录");
        isolated_->setEnabled(!thread->archived && thread->remote.isEmpty() && !run.busy() && !run.client);
    }
    const bool running = run.phase == Phase::Running;
    const bool waiting = run.phase == Phase::Connecting || run.phase == Phase::Preparing;
    connect_->setVisible(!thread->archived && !importedProject &&
                         (run.phase == Phase::Offline || run.phase == Phase::NeedAuth));
    loginHelp_->setVisible(recoveryVisible && terminal && run.phase == Phase::Offline && !run.terminalLogin.isEmpty());
    connect_->setText(run.phase == Phase::NeedAuth ? "Google 登录" :
                      terminal ? "重新连接" : failed ? "重试连接" :
                      thread->remote.isEmpty() ? "连接" : "恢复会话");
    connect_->setMinimumWidth(connect_->sizeHint().width() + 4);
    const bool awaitingGoogleLogin = run.phase == Phase::NeedAuth;
    const bool loginResumesSend = awaitingGoogleLogin && run.source != SendSource::None;
    const auto loginExplanation = !awaitingGoogleLogin ? QString() : loginResumesSend
        ? QString("登录后继续发送已确认且未改动的消息。有改动就需要重新发送。")
        : QString("只登录并连接，不发送草稿。");
    connect_->setToolTip(loginExplanation);
    connect_->setAccessibleDescription(loginExplanation);
    stop_->setVisible(!thread->archived && (run.busy() || run.phase == Phase::NeedAuth));
    stop_->setEnabled(!run.cancelPending && run.status != "正在停止…");
    const bool steeringPending = running && !run.steering.isEmpty();
    const bool canQueue = editable && running && !run.cancelPending && !steeringPending &&
                          !thread->draft.empty() && thread->queued.empty() && !run.queueInFlight;
    const bool canSteer = running && !run.cancelPending && run.client && run.client->canSteer() &&
                          thread->draft.files.isEmpty() && !thread->draft.text.trimmed().isEmpty();
    const bool canSend = editable && !waiting && !importedProject && run.phase != Phase::NeedAuth &&
                         !thread->draft.empty() && (!running || canSteer);
    queue_->setVisible(running);
    queue_->setEnabled(canQueue);
    send_->setText(running ? "补充" : "");
    send_->setAccessibleName(running ? "补充到当前轮" : "发送消息");
    send_->setIcon(lineIcon(Icon::Send, colors().text.lightness() > 160 ? QColor("#19243b") : QColor("#ffffff")));
    send_->setIconSize({17, 17});
    send_->setEnabled(canSend);
    QString hint;
    if (!thread->archived) {
        if (canSend)
            hint = submitKeyLabel_ + (running ? "  补充到当前轮" : "  发送");
        else if (running && run.cancelPending)
            hint = "正在停止，草稿不会发送";
        else if (steeringPending)
            hint = "正在确认补充，可继续编辑草稿";
        else if (canQueue)
            hint = "用「排队」发到下一轮";
        else if (awaitingGoogleLogin)
            hint = loginResumesSend ? "登录后继续发送未改动的消息" : "等待 Google 登录";
        else if (run.phase == Phase::Connecting)
            hint = "正在连接…";
        else if (run.phase == Phase::Preparing)
            hint = "正在准备任务…";
        else if (running && !thread->draft.empty() && !thread->queued.empty())
            hint = "已有下一轮消息，当前草稿未发送";
    }
    const bool saveFailed = !thread->archived && controller_.autosaveFailed(current_);
    const auto footer = saveFailed ? QString("会话尚未保存") : hint;
    composerHint_->setText(footer);
    retryAutosave_->setVisible(saveFailed);
    send_->setToolTip(canSend ? hint : QString());
    send_->setAccessibleDescription(canSend ? hint : QString());
    input_->setAccessibleDescription(footer);
    const auto options = run.client ? run.client->options() : QList<Config>{};
    QString modelLabel = "模型";
    QString effortLabel;
    bool modelMenu = false;
    for (const auto &option : options) {
        const auto selected = std::find_if(option.choices.cbegin(), option.choices.cend(),
                                          [&](const auto &choice) { return choice.first == option.value; });
        const auto name = selected == option.choices.cend() ? option.value : selected->second;
        if (option.category == "model" && !name.isEmpty())
            modelLabel = name;
        if (option.category == "thought_level")
            effortLabel = name.isEmpty() ? "思考" : name;
        else
            modelMenu = true;
    }
    model_->setText(model_->fontMetrics().elidedText(modelLabel, Qt::ElideRight, 90));
    model_->setToolTip(modelLabel);
    model_->setEnabled(run.client && run.client->ready() && modelMenu);
    effort_->setVisible(!effortLabel.isEmpty());
    effort_->setEnabled(run.phase == Phase::Ready);
    effort_->setText(effort_->fontMetrics().elidedText(effortLabel, Qt::ElideRight, 58));
    effort_->setToolTip("调整思考强度 · " + effortLabel);
    const auto commands = run.client && editable ? run.client->commands() : QList<QPair<QString, QString>>{};
    commands_->setEnabled(!commands.isEmpty());
    auto *editor = static_cast<ComposerEdit *>(input_);
    editor->setCommands(commands);
    editor->setWorkspace(current_, !editable ? QString() : thread->isolated ? run.scope.cwd : project.root);
    composer_->setVisible(!thread->archived);
    queuedCard_->setVisible(!thread->archived && !thread->queued.empty());
    QString queueStatus = run.autoRunQueued ? "下一轮" : "已暂停";
    if (run.source == SendSource::Queue) {
        switch (run.phase) {
        case Phase::Connecting: queueStatus = "连接中"; break;
        case Phase::NeedAuth: queueStatus = "待登录"; break;
        case Phase::Preparing: queueStatus = "准备中"; break;
        default: break;
        }
    }
    queueState_->setText(queueStatus);
    const auto queuedLabel = thread->queued.text.simplified();
    const auto files = thread->queued.files.size();
    const auto summary = queuedLabel.isEmpty() ? QString("附件消息") : queuedLabel;
    static_cast<QueuePreviewLabel *>(queuedText_)->setPreview(
        files ? QString("%1 项附件 · %2").arg(files).arg(summary) : summary);
    runQueued_->setEnabled(!run.busy() && run.phase != Phase::NeedAuth);
    restoreQueued_->setText(run.autoRunQueued && !thread->draft.empty() ? "暂停排队" : "取回草稿");
    restoreQueued_->setToolTip(thread->draft.empty() ? "把排队消息移回编辑框" :
                               "保留编辑框草稿和排队消息，不会自动发送");
    restoreQueued_->setEnabled(run.source != SendSource::Queue && !run.queueInFlight);
    paintApprovals(run);
    if (reviewId_ != current_) {
        reviewId_ = current_;
        review_->bind(current_);
    }
    review_->updateActions();
    const bool refresh = !changed && (lastPhase_ == Phase::Running || lastPhase_ == Phase::Connecting) &&
                         (run.phase == Phase::Ready || run.phase == Phase::Offline);
    lastPhase_ = run.phase;
    // A completed turn (or newly loaded history) can add matches. Avoid
    // rescanning the whole transcript on each streamed token.
    if (refresh && !transcriptFind_->isHidden() && !transcriptQuery_->text().trimmed().isEmpty())
        findInTranscript(0, true);
    if (refresh && review_->isVisible())
        review_->refresh();
    if (changed)
        scheduleTranscript();
}

bool Window::revealSearchHit(const QString &id)
{
    const auto query = search_->text().trimmed();
    const auto *thread = controller_.thread(id);
    if (query.isEmpty() || id != current_ || !thread)
        return false;
    closeTranscriptFind(true);
    const auto root = controller_.projects().value(thread->project).root;
    if (root.contains(query, Qt::CaseInsensitive) || thread->title.contains(query, Qt::CaseInsensitive)) {
        if (searchHistoryEnd_ > 0) {
            searchHistoryEnd_ = 0;
            transcriptLimit_ = transcriptPageSize_;
            renderTranscript(false, -1, true);
        }
        return false;
    }
    for (auto i = thread->messages.size(); i > 0; --i) {
        if (!thread->messages[i - 1].text.contains(query, Qt::CaseInsensitive))
            continue;
        revealTranscriptMatch(query, i - 1, thread->messages.size());
        transcript_->setFocus(Qt::ShortcutFocusReason);
        return true;
    }
    return false;
}

void Window::revealTranscriptMatch(const QString &query, qsizetype hit, qsizetype size)
{
    transcriptLimit_ = transcriptPageSize_;
    searchHighlightIndex_ = hit;
    searchHighlightQuery_ = query;
    // Keep a complete normal tail when it already includes the result.
    // Otherwise take a bounded slice ending shortly after the hit.
    searchHistoryEnd_ = hit < size - transcriptPageSize_ ?
                            qMin(size, hit + 1 + transcriptPageSize_ / 3) : 0;
    transcriptTimer_.stop();
    renderTranscript(false, hit);
}

void Window::showTranscriptFind()
{
    if (!transcript_->isVisible() || !controller_.thread(current_))
        return;
    if (transcriptFind_->isHidden()) {
        transcriptFindFromComposer_ = input_->hasFocus();
        transcriptFind_->show();
        clearSearchHighlight();
        findInTranscript(0);
    }
    transcriptQuery_->setFocus(Qt::ShortcutFocusReason);
    transcriptQuery_->selectAll();
}

void Window::findInTranscript(int direction, bool refreshOnly)
{
    const auto *thread = controller_.thread(current_);
    const auto query = transcriptQuery_->text().trimmed();
    QList<qsizetype> hits;
    if (thread && !query.isEmpty()) {
        for (qsizetype i = 0; i < thread->messages.size(); ++i) {
            if (thread->messages[i].text.contains(query, Qt::CaseInsensitive))
                hits.append(i);
        }
    }
    if (refreshOnly) {
        const auto selected = hits.indexOf(searchHighlightIndex_);
        const bool canStep = hits.size() > 1 || (selected < 0 && !hits.isEmpty());
        transcriptFindOlder_->setEnabled(canStep);
        transcriptFindNewer_->setEnabled(canStep);
        if (selected >= 0) {
            transcriptFindCount_->setText(QString("%1 / %2 条").arg(selected + 1).arg(hits.size()));
        } else {
            clearSearchHighlight();
            transcriptFindCount_->setText(hits.isEmpty() ? QString("无匹配") :
                                            QString("%1 条匹配").arg(hits.size()));
        }
        return;
    }
    transcriptFindOlder_->setEnabled(hits.size() > 1);
    transcriptFindNewer_->setEnabled(hits.size() > 1);
    if (hits.isEmpty()) {
        transcriptFindCount_->setText(query.isEmpty() ? QString() : QString("无匹配"));
        clearSearchHighlight();
        if (searchHistoryEnd_ > 0) {
            searchHistoryEnd_ = 0;
            transcriptLimit_ = transcriptPageSize_;
            renderTranscript(false, -1, true);
        }
        return;
    }
    const auto current = direction == 0 ? -1 : hits.indexOf(searchHighlightIndex_);
    const auto index = current < 0 ? hits.size() - 1 : (current + direction + hits.size()) % hits.size();
    transcriptFindCount_->setText(QString("%1 / %2 条").arg(index + 1).arg(hits.size()));
    revealTranscriptMatch(query, hits[index], thread->messages.size());
}

void Window::closeTranscriptFind(bool restoreLatest)
{
    if (transcriptFind_->isHidden())
        return;
    transcriptFindFromComposer_ = false;
    transcriptFind_->hide();
    const QSignalBlocker guard(transcriptQuery_);
    transcriptQuery_->clear();
    clearSearchHighlight();
    if (restoreLatest && searchHistoryEnd_ > 0) {
        searchHistoryEnd_ = 0;
        transcriptLimit_ = transcriptPageSize_;
        renderTranscript(false, -1, true);
    }
}

void Window::clearSearchHighlight()
{
    searchHighlightIndex_ = -1;
    searchHighlightQuery_.clear();
    transcript_->setExtraSelections({});
}

void Window::returnToLatest()
{
    closeTranscriptFind(false);
    clearSearchHighlight();
    transcript_->setFocus(Qt::OtherFocusReason);
    if (searchHistoryEnd_ > 0) {
        searchHistoryEnd_ = 0;
        transcriptLimit_ = transcriptPageSize_;
        renderTranscript(false, -1, true);
    } else {
        auto *range = transcript_->verticalScrollBar();
        range->setValue(range->maximum());
    }
}

QString Window::copyableTranscriptText(const QString &id, qsizetype index, bool reply) const
{
    const auto *thread = controller_.thread(id);
    if (current_ != id || !thread || index < 0 || index >= thread->messages.size())
        return {};
    const auto &message = thread->messages[index];
    if (!reply)
        return message.role == "user" || message.role == "steer" ? message.text : QString();
    const auto run = controller_.runtime(id);
    if ((run.phase == Phase::Running && index == run.replyIndex) || message.role != "assistant")
        return {};
    return message.text;
}

void Window::showTranscriptMenu(const QPoint &position)
{
    auto *menu = transcript_->createStandardContextMenu();
    if (menu->parentWidget() != transcript_)
        menu->setParent(transcript_, menu->windowFlags());
    menu->setObjectName("transcriptContextMenu");
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->addSeparator();
    auto *find = menu->addAction("在此会话中查找\t" +
        QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText));
    const auto viewSerial = sessionViewSerial_;
    connect(find, &QAction::triggered, this, [this, viewSerial] {
        if (viewSerial == sessionViewSerial_)
            showTranscriptFind();
    });
    const auto at = transcript_->cursorForPosition(position);
    const auto line = transcript_->cursorRect(at);
    if (transcriptId_ == current_ && qAbs(line.center().y() - position.y()) <= line.height()) {
        for (const auto &range : std::as_const(transcriptCopyRanges_)) {
            if (at.position() < range.begin || at.position() >= range.end)
                continue;
            const auto id = current_;
            const auto index = range.index;
            const bool reply = range.reply;
            const auto text = copyableTranscriptText(id, index, reply);
            if (text.trimmed().isEmpty())
                break;
            const auto addCopy = [&](const QString &label, const QString &name, bool plain) {
                auto *action = menu->addAction(label);
                action->setObjectName(name);
                connect(action, &QAction::triggered, this, [this, id, index, text, viewSerial, plain, reply] {
                    // Reject a stale native menu even if the user returns to the same session.
                    if (viewSerial != sessionViewSerial_ || copyableTranscriptText(id, index, reply) != text)
                        return;
                    const auto output = plain
                        ? QTextDocumentFragment::fromMarkdown(text, replyMarkdown).toPlainText() : text;
                    if (output.trimmed().isEmpty())
                        return;
                    if (copyText_)
                        copyText_(output);
                    else
                        QGuiApplication::clipboard()->setText(output);
                });
            };
            if (reply) {
                addCopy("复制回复 Markdown", "copyReplyMarkdown", false);
                addCopy("复制回复纯文本", "copyReplyPlainText", true);
            } else {
                addCopy("复制我的消息", "copyOwnTranscriptMessage", false);
            }
            break;
        }
    }
    menu->popup(transcript_->viewport()->mapToGlobal(position));
}

void Window::scheduleTranscript()
{
    if (!transcriptTimer_.isActive())
        transcriptTimer_.start();
}

void Window::renderTranscript(bool prepend, qsizetype reveal, bool forceLatest)
{
    const auto *thread = controller_.thread(current_);
    const auto range = transcript_->verticalScrollBar();
    const int previousPosition = range->value();
    const bool same = current_ == transcriptId_;
    if (!prepend && reveal < 0 && !forceLatest && same && transcript_->textCursor().hasSelection()) {
        transcriptDeferred_ = true;
        if (review_->isVisible())
            review_->updateActivity();
        return;
    }
    transcriptDeferred_ = false;
    auto *view = static_cast<Transcript *>(transcript_);
    view->setHistorical(searchHistoryEnd_ > 0);
    const bool atEnd = forceLatest || !same || (!prepend && view->following());
    const auto previousFirst = transcriptFirst_;
    const auto anchorMessage = same && prepend ? transcriptFirstMessage_ : -1;
    int anchorY = 0;
    if (anchorMessage >= 0) {
        QTextCursor anchor(transcript_->document());
        anchor.setPosition(transcriptFirstPosition_);
        anchorY = transcript_->cursorRect(anchor).top();
    }
    transcriptFirst_ = 0;
    transcriptFirstMessage_ = -1;
    transcriptFirstPosition_ = 0;
    transcriptId_ = current_;
    transcriptAttachmentLinks_.clear();
    if (!same)
        transcriptAttachmentAvailability_.clear();
    transcriptActivityLinks_.clear();
    transcriptCopyRanges_.clear();
    if (!thread) {
        transcript_->clear();
        return;
    }

    const auto c = colors();
    auto *document = transcript_->document();
    document->clear();
    QTextCursor cursor(document);
    cursor.beginEditBlock();
    // Match the prompt interior and reply text to one reading grid.
    constexpr int readingInset = 12;
    QTextCharFormat base;
    base.setForeground(c.text);
    base.setFontPointSize(12.4);
    QTextCharFormat labelStyle;
    labelStyle.setForeground(c.muted);
    labelStyle.setFontWeight(QFont::DemiBold);
    labelStyle.setFontPointSize(10.0);
    auto userLabel = labelStyle;
    userLabel.setForeground(c.accent);
    auto assistantLabel = labelStyle;
    assistantLabel.setForeground(c.text);

    QTextBlockFormat author;
    author.setTopMargin(16);
    author.setBottomMargin(3);
    author.setLeftMargin(readingInset);
    author.setRightMargin(readingInset);
    if (thread->messages.isEmpty()) {
        if (!thread->remote.isEmpty())
            cursor.insertHtml(QString("<span style='color:%1'>恢复会话以加载正文。</span>").arg(c.muted.name()));
    }

    const auto end = searchHistoryEnd_ > 0 ? qMin(searchHistoryEnd_, thread->messages.size()) : thread->messages.size();
    auto first = qMax<qsizetype>(0, end - transcriptLimit_);
    if (same && prepend) {
        first = qMax<qsizetype>(0, previousFirst - transcriptPageSize_);
        transcriptLimit_ = qMax(transcriptLimit_, end - first);
    } else if (same && !atEnd && reveal < 0) {
        // Retain the loaded prefix while reading. Appended turns must not
        // evict a message above the viewport and change what a pixel offset means.
        first = qMin(first, previousFirst);
    }
    transcriptFirst_ = first;
    int anchorPosition = -1;
    int matchStart = -1;
    int matchEnd = -1;
    const auto &query = searchHighlightQuery_;
    const auto markedIndex = searchHighlightIndex_ >= first && searchHighlightIndex_ < end &&
                             !query.isEmpty() &&
                             thread->messages[searchHighlightIndex_].text.contains(query, Qt::CaseInsensitive)
                                 ? searchHighlightIndex_ : -1;
    const auto markMessage = [&](qsizetype index, int position) {
        if (transcriptFirstMessage_ < 0) {
            transcriptFirstMessage_ = index;
            transcriptFirstPosition_ = position;
        }
        if (index == anchorMessage)
            anchorPosition = position;
        if (index == markedIndex)
            matchStart = position;
        else if (matchStart >= 0 && matchEnd < 0)
            matchEnd = position;
    };
    if (first > 0)
        cursor.insertHtml(QString("<a href='orbite:older' style='color:%1'>显示更早的消息</a>").arg(c.accent.name()));
    // Steering inserts non-assistant rows before the live response.
    qsizetype turn = std::count_if(thread->messages.cbegin(), thread->messages.cbegin() + first,
                                   [](const Message &message) { return message.role == "assistant"; });
    for (auto index = first; index < end; ++index) {
        const auto &message = thread->messages[index];
        if (message.role == "assistant")
            ++turn;
        if (message.role == "assistant" && message.text.isEmpty() && message.tools.isEmpty())
            continue;
        if (message.role == "user" || message.role == "steer") {
            const bool steering = message.role == "steer";
            auto promptAuthor = author;
            if (index == first || steering)
                promptAuthor.setTopMargin(steering ? 10 : 4);
            cursor.insertBlock(promptAuthor, userLabel);
            markMessage(index, cursor.position());
            cursor.insertText(steering ? "你 · 补充" : "你", userLabel);

            QTextBlockFormat body;
            body.setLeftMargin(readingInset);
            body.setRightMargin(readingInset);
            body.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
            cursor.insertBlock(body, base);
            const auto promptStart = cursor.position();
            cursor.insertText(message.text, base);
            if (!message.text.isEmpty())
                transcriptCopyRanges_.append({promptStart, cursor.position(), index, false});
            const int skipped = message.role == "user" ? message.skippedAttachmentEntries : 0;
            const int embedded = message.role == "user" ? message.embeddedAttachmentImages : 0;
            const int linked = message.role == "user" ? message.linkedAttachmentImages : 0;
            if (!message.attachments.isEmpty() || skipped > 0 || embedded > 0 || linked > 0) {
                auto receipt = body;
                receipt.setTopMargin(4);
                auto detail = labelStyle;
                detail.setFontWeight(QFont::Normal);
                detail.setFontPointSize(9.5);
                cursor.insertBlock(receipt, detail);
                if (!message.attachments.isEmpty())
                    cursor.insertText("附件  " + message.attachments.join(" · "), detail);
                if (message.role == "user" && !message.attachmentBatch.isEmpty()) {
                    // Check each batch once per visit, not on every streaming redraw.
                    // Activation still checks the current filesystem before handing off to the OS.
                    const auto &batch = message.attachmentBatch;
                    auto available = transcriptAttachmentAvailability_.constFind(batch);
                    if (available == transcriptAttachmentAvailability_.cend()) {
                        transcriptAttachmentAvailability_.insert(
                            batch, !controller_.retainedAttachmentDirectory(current_, batch).isEmpty());
                        available = transcriptAttachmentAvailability_.constFind(batch);
                    }
                    if (available.value()) {
                        // Only a link minted by this render can reach the desktop shell.
                        const auto link = "orbite:attachment-" + newId();
                        transcriptAttachmentLinks_.insert(link, batch);
                        cursor.insertHtml(QString("&nbsp; · &nbsp; <a href='%1' style='color:%2; font-size:10pt'>"
                                                  "查看本轮副本</a>").arg(link, c.accent.name()));
                    } else {
                        cursor.insertText("  ·  副本已不可用", detail);
                    }
                }
                if (embedded > 0)
                    cursor.insertHtml(QString("&nbsp; · &nbsp; <span style='color:%1; font-size:10pt'>"
                                              "%2 张图片随消息发送</span>").arg(c.muted.name()).arg(embedded));
                if (linked > 0)
                    cursor.insertHtml(QString("&nbsp; · &nbsp; <span style='color:%1; font-size:10pt'>"
                                              "%2 张图片仅附文件链接</span>").arg(c.muted.name()).arg(linked));
                if (skipped > 0)
                    cursor.insertHtml(QString("&nbsp; · &nbsp; <span style='color:%1; font-size:10pt'>"
                                              "已跳过 %2 个条目</span>").arg(c.muted.name()).arg(skipped));
            }
            continue;
        }

        const bool assistant = message.role == "assistant";
        auto heading = author;
        heading.setTopMargin(assistant ? 12 : 10);
        const auto headingStyle = assistant ? assistantLabel : labelStyle;
        cursor.insertBlock(heading, headingStyle);
        const auto replyStart = cursor.position();
        markMessage(index, replyStart);
        cursor.insertText(assistant ? "Antigravity" : "会话状态", headingStyle);
        if (message.role == "assistant" && !message.tools.isEmpty()) {
            // A compact, linked summary keeps live state in the reading flow
            // without expanding every tool call into its own transcript card.
            QTextBlockFormat toolRow;
            toolRow.setLeftMargin(readingInset);
            toolRow.setRightMargin(readingInset);
            toolRow.setBottomMargin(7);
            cursor.insertBlock(toolRow, labelStyle);
            qsizetype running = 0, failed = 0, pending = 0, done = 0;
            for (const auto &entry : message.tools) {
                const auto state = entry.toObject().value("status").toString();
                running += state == "in_progress";
                failed += state == "failed";
                pending += state == "pending";
                done += state == "completed";
            }
            QString states;
            const auto appendState = [&](qsizetype count, const QString &name, const QColor &color) {
                if (count)
                    states += QString(" · <span style='color:%1'>%2 %3</span>").arg(color.name(), name).arg(count);
            };
            appendState(failed, "失败", c.removed);
            appendState(running, "执行中", c.accent);
            appendState(pending, "等待", c.muted);
            if (!failed && !running && !pending && done == message.tools.size())
                appendState(done, "已完成", c.muted);
            const auto link = "orbite:activity-" + newId();
            transcriptActivityLinks_.insert(link, turn);
            cursor.insertHtml(QString("<a href='%1' style='color:%2; text-decoration:none; font-size:10pt'>"
                                      "›  %3 项工具操作%4</a>").arg(link, c.muted.name()).arg(message.tools.size()).arg(states));
            if (message.text.isEmpty())
                continue;
        }
        QTextBlockFormat paragraph;
        paragraph.setBottomMargin(5);
        paragraph.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
        cursor.insertBlock(paragraph, base);
        if (message.role == "assistant") {
            const auto firstReplyBlock = cursor.block();
            cursor.insertFragment(QTextDocumentFragment::fromMarkdown(message.text, replyMarkdown));
            const auto endPosition = cursor.position();
            for (auto block = firstReplyBlock; block.isValid() && block.position() <= endPosition;
                 block = block.next()) {
                auto format = block.blockFormat();
                format.setLeftMargin(format.leftMargin() + readingInset);
                format.setRightMargin(format.rightMargin() + readingInset);
                if (format.hasProperty(QTextFormat::BlockCodeLanguage)) {
                    // Keep Qt's fixed-pitch Markdown styling and use a quiet
                    // surface. Wrap visually without changing selectable text.
                    format.setBackground(c.codeSurface);
                    format.setNonBreakableLines(false);
                    format.setLeftMargin(format.leftMargin() + 10);
                    format.setLineHeight(118, QTextBlockFormat::ProportionalHeight);
                } else {
                    format.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
                }
                QTextCursor styleCursor(block);
                styleCursor.setBlockFormat(format);
            }
        } else {
            auto statusParagraph = paragraph;
            statusParagraph.setLeftMargin(readingInset);
            statusParagraph.setRightMargin(readingInset);
            cursor.setBlockFormat(statusParagraph);
            cursor.insertText(message.text, base);
        }
        if (message.role == "assistant" && !message.text.isEmpty())
            transcriptCopyRanges_.append({replyStart, cursor.position(), index, true});
    }
    const auto run = controller_.runtime(current_);
    if (matchStart >= 0 && matchEnd < 0)
        matchEnd = cursor.position();
    if (searchHistoryEnd_ == 0 && thread->interrupted && run.phase != Phase::Running) {
        cursor.insertBlock();
        cursor.insertHtml(QString("<span style='color:%1'>上轮运行中断。请在审阅中核对工作区改动。</span>").arg(c.muted.name()));
    } else if (searchHistoryEnd_ == 0 && run.phase == Phase::Running && !thread->messages.isEmpty() &&
               thread->messages.last().role == "assistant" && thread->messages.last().text.isEmpty() &&
               thread->messages.last().tools.isEmpty()) {
        cursor.insertBlock();
        const bool waiting = run.client && !run.client->permissions().isEmpty();
        QTextCharFormat hint;
        hint.setForeground(c.muted);
        cursor.insertText(waiting ? "等待你的审批…" : run.waitingForQuestion()
                          ? "Antigravity 等待你的回答…" : "Antigravity 正在处理…", hint);
    }
    cursor.endEditBlock();
    QList<QTextEdit::ExtraSelection> marks;
    QTextCursor hit(document);
    if (matchStart >= 0) {
        hit.setPosition(matchStart);
        QTextEdit::ExtraSelection mark;
        mark.cursor = document->find(query, hit);
        if (mark.cursor.isNull() || (matchEnd >= 0 && mark.cursor.selectionEnd() > matchEnd)) {
            // A match may appear only in raw Markdown (e.g. a link target).
            // Mark the reply heading, never an unrelated match in another message.
            mark.cursor = hit;
            mark.cursor.select(QTextCursor::LineUnderCursor);
        }
        mark.format.setBackground(c.searchMatch);
        mark.format.setForeground(c.text);
        hit.setPosition(mark.cursor.selectionStart());
        marks.append(mark);
    }
    transcript_->setExtraSelections(marks);
    if (reveal >= 0 && matchStart >= 0) {
        transcript_->setTextCursor(hit);
        // Prefer context above the matched message, even if a search lands
        // outside the normally rendered tail.
        range->setValue(range->value() + transcript_->cursorRect(hit).top() - 44);
    } else if (anchorPosition >= 0) {
        QTextCursor anchor(document);
        anchor.setPosition(anchorPosition);
        const int newY = transcript_->cursorRect(anchor).top();
        range->setValue(range->value() + newY - anchorY);
    } else {
        range->setValue(atEnd ? range->maximum() : previousPosition);
    }
    if (review_->isVisible())
        review_->updateActivity();
}

void Window::syncQuestion(const Runtime &run, bool eligible)
{
    const auto question = eligible && run.waitingForQuestion() ? run.client->question() : std::nullopt;
    questionCard_->setVisible(question.has_value());
    if (questionDialog_ && (!question || run.client.data() != reviewedQuestionClient_.data() ||
                            reviewedQuestionSerial_ != question->serial ||
                            reviewedQuestionView_ != sessionViewSerial_)) {
        auto *dialog = questionDialog_.data();
        questionDialog_.clear(); // Invalidate before reject emits finished.
        dialog->reject();
    }
}

void Window::showQuestion()
{
    if (questionDialog_) {
        questionDialog_->raise();
        questionDialog_->activateWindow();
        return;
    }
    const auto id = current_;
    const auto view = sessionViewSerial_;
    const auto *thread = controller_.thread(id);
    const auto run = controller_.runtime(id);
    const auto client = run.client;
    if (!thread || thread->archived || run.phase != Phase::Running || run.cancelPending || !client)
        return;
    const auto question = client->question();
    if (!question)
        return;
    const auto serial = question->serial;
    auto *dialog = new QuestionDialog(question->form, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    questionDialog_ = dialog;
    reviewedQuestionClient_ = client;
    reviewedQuestionSerial_ = serial;
    reviewedQuestionView_ = view;
    connect(dialog, &QDialog::finished, this, [this, dialog, client, id, view, serial] {
        if (questionDialog_.data() != dialog)
            return;
        questionDialog_.clear();
        if (!client || current_ != id || sessionViewSerial_ != view)
            return;
        using Answer = AcpClient::QuestionDecision;
        const auto decision = dialog->decision() == QuestionDialog::Decision::Submit ? Answer::Accept :
            dialog->decision() == QuestionDialog::Decision::Decline ? Answer::Decline : Answer::Cancel;
        controller_.answerQuestion(id, client.data(), serial, decision, dialog->answers());
    });
    dialog->show(); // Only after an explicit click; never interrupts a different session.
}

void Window::paintApprovals(const Runtime &run)
{
    const bool sameSession = renderedApprovalSession_ == current_;
    const auto current = sameSession ? approvalChoice_->currentData().toString() : QString();
    const bool wasWaiting = !shownPermissions_.isEmpty();
    shownPermissions_ = run.client ? run.client->permissions() : QMap<QString, Permission>{};
    const auto keys = shownPermissions_.keys();
    if (wasWaiting != !keys.isEmpty())
        scheduleTranscript();
    approvalCard_->setVisible(!keys.isEmpty());
    approvalTitle_->setVisible(keys.size() == 1);
    approvalChoice_->setVisible(keys.size() > 1);
    if (!sameSession || permissionKeys_ != keys || (approvalChoice_->count() &&
        approvalChoice_->itemText(0) != shownPermissions_.value(keys.value(0)).title)) {
        const QSignalBlocker guard(approvalChoice_);
        permissionKeys_ = keys;
        approvalChoice_->clear();
        for (const auto &approval : std::as_const(shownPermissions_))
            approvalChoice_->addItem(approval.title, approval.key);
        approvalChoice_->setCurrentIndex(qMax(0, approvalChoice_->findData(current)));
    }
    syncApprovalDetail();
}

void Window::syncApprovalDetail()
{
    const auto key = approvalChoice_->currentData().toString();
    const auto approval = shownPermissions_.value(key);
    if (approvalTitle_->text() != approval.title) {
        approvalTitle_->setText(approval.title);
        approvalTitle_->setToolTip(QString("<p>%1</p>").arg(approval.title.toHtmlEscaped()));
    }
    approvalChoice_->setToolTip(QString("<p>%1</p>").arg(approval.title.toHtmlEscaped()));
    const bool newRequest = renderedApprovalSession_ != current_ || renderedApprovalKey_ != key;
    renderedApprovalSession_ = current_;
    renderedApprovalKey_ = key;
    if (newRequest) {
        approvalDetailExpanded_ = false;
        approvalBody_->setFixedHeight(90);
    }
    if (newRequest || approvalBody_->toPlainText() != approval.detail)
        approvalBody_->setPlainText(approval.detail);
    updateApprovalDetailToggle();
    reject_->setEnabled(!key.isEmpty());
    allow_->setEnabled(!approval.allow.isEmpty());
}

void Window::updateApprovalDetailToggle()
{
    const auto *scroll = approvalBody_->verticalScrollBar();
    const bool visible = !renderedApprovalKey_.isEmpty() &&
                         (approvalDetailExpanded_ || scroll->maximum() > scroll->minimum());
    // Expanded text may fit completely, but the control must still allow collapse.
    approvalDetailToggle_->setText(approvalDetailExpanded_ ? "收起详情" : "展开详情");
    if (!visible && approvalDetailToggle_->hasFocus() && approvalBody_->isVisible())
        approvalBody_->setFocus(Qt::OtherFocusReason);
    approvalDetailToggle_->setVisible(visible);
}

void Window::showAttachmentNotice(const QString &message)
{
    attachmentNoticeText_->setText(message);
    attachmentNotice_->setVisible(!message.isEmpty());
}

static qint64 remainingAttachmentBytes(const QStringList &paths, const QString &excluding = {})
{
    // Folder contents are checked by staging, not by walking directories on
    // the UI thread. Only count the known regular-file portion of the budget.
    qint64 remainingBytes = AttachmentByteLimit;
    for (const auto &path : paths) {
        if (path == excluding)
            continue;
        // A regular file that grew past the limit still uses the whole
        // budget. The normal intake validator rejects oversized new files,
        // so using it here would mistakenly count such a file as zero bytes.
        const QFileInfo file(path);
        if (file.isFile() && !file.isSymLink() && file.canonicalFilePath() == path)
            remainingBytes -= qBound(qint64(0), file.size(), remainingBytes);
    }
    return remainingBytes;
}

void Window::appendFiles(const QStringList &paths, const QImage &image)
{
    const auto *thread = controller_.thread(current_);
    if (!thread || !input_->isEnabled())
        return;
    constexpr int maxAttachments = 16;
    Draft draft = thread->draft;
    const auto before = draft.files.size();
    const auto existing = draft.files;
    qint64 remainingBytes = remainingAttachmentBytes(existing);
    QSet<QString> alreadyAttached;
    QStringList rejected;
    bool skippedAtLimit = false;
    bool screenshotAtLimit = false;
    for (const auto &path : paths) {
        // Known paths are harmless even at capacity. Stop inspecting new
        // paths once the draft is full, regardless of the drop payload size.
        if (draft.files.contains(path)) {
            if (existing.contains(path))
                alreadyAttached.insert(path);
            continue;
        }
        if (draft.files.size() >= maxAttachments) {
            skippedAtLimit = true;
            break;
        }
        try {
            const auto file = describeAttachment(path);
            if (existing.contains(file.path)) {
                alreadyAttached.insert(file.path);
            } else if (!draft.files.contains(file.path)) {
                if (file.size > remainingBytes) {
                    rejected << QString("文件「%1」未添加：已选文件的总大小会超过 64 MiB。").arg(file.name);
                    continue;
                }
                draft.files << file.path;
                remainingBytes -= file.size;
            }
        } catch (const Failure &error) {
            rejected << error.text;
        }
    }
    if (!image.isNull() && draft.files.size() >= maxAttachments) {
        skippedAtLimit = screenshotAtLimit = true;
    } else if (!image.isNull()) {
        const auto dir = controller_.profileDirectory() + "/clipboard";
        const auto overBudget = QStringLiteral("截图未加入：草稿附件总大小会超过 64 MiB。可移除附件后重新粘贴。");
        if (qint64(image.width()) * image.height() > 32 * 1024 * 1024) {
            rejected << "剪贴板截图过大。";
        } else if (remainingBytes == 0) {
            rejected << overBudget;
        } else if (!QDir().mkpath(dir) || QFileInfo(dir).isSymLink()) {
            rejected << "无法创建剪贴板截图缓存。";
        } else {
            const auto path = dir + "/截图-" + newId().left(8) + ".png";
            QSaveFile output(path);
            if (!output.open(QIODevice::WriteOnly) ||
                !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
                !image.save(&output, "PNG")) {
                rejected << "无法保存剪贴板截图。";
            } else if (output.pos() > remainingBytes) {
                // Check the actual PNG bytes before exposing the cache file.
                output.cancelWriting();
                rejected << overBudget;
            } else if (!output.commit()) {
                rejected << "无法保存剪贴板截图。";
            } else {
                draft.files << path;
            }
        }
    }
    const auto added = draft.files.size() - before;
    QStringList feedback;
    if (added) {
        controller_.setDraft(current_, draft);
        feedback << QString("已添加 %1 项附件。").arg(added);
    }
    if (!alreadyAttached.isEmpty())
        feedback << QString("%1 项附件已在草稿中。").arg(alreadyAttached.size());
    if (skippedAtLimit) {
        feedback << QString("草稿最多容纳 %1 项附件。").arg(maxAttachments);
        feedback << (screenshotAtLimit ? QString("截图未加入，移除一项后可重新粘贴。")
                                       : QString("其余附件未加入，移除一项后可重试。"));
    }
    QStringList warning;
    if (skippedAtLimit)
        warning << feedback.last();
    QStringList rejection;
    if (!rejected.isEmpty())
        rejection << rejected.first().simplified();
    if (rejected.size() > 1)
        rejection << QString("另有 %1 项未添加。").arg(rejected.size() - 1);
    warning.append(rejection);
    if (!warning.isEmpty() && added)
        warning.prepend(QString("已添加 %1 项。").arg(added));
    showAttachmentNotice(warning.join(" "));
    feedback.append(rejection);
    info(feedback.join(" "));
}

void Window::previewQueue()
{
    const auto *thread = controller_.thread(current_);
    if (!thread || thread->archived || thread->queued.empty())
        return;
    const auto snapshot = thread->queued;
    auto *dialog = new QDialog(this);
    dialog->setObjectName("queuedDraftPreview");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("排队消息预览");
    dialog->resize(505, snapshot.files.isEmpty() ? 315 : 405);
    auto *layout = new QVBoxLayout(dialog);
    auto *note = label("这是打开时的内容。预览不会发送或暂停排队消息。", "caption", dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *body = new QPlainTextEdit(dialog);
    body->setObjectName("queuedPreviewBody");
    body->setAccessibleName("排队消息正文");
    body->setReadOnly(true);
    body->setPlaceholderText("这条消息只有附件。");
    body->setPlainText(snapshot.text);
    layout->addWidget(body, 1);
    if (!snapshot.files.isEmpty()) {
        layout->addWidget(label(QString("附件 · %1 项").arg(snapshot.files.size()), "caption", dialog));
        auto *files = new QListWidget(dialog);
        files->setObjectName("queuedPreviewFiles");
        files->setAccessibleName("排队消息附件");
        files->setTextElideMode(Qt::ElideMiddle);
        files->setMaximumHeight(125);
        QHash<QString, int> nameCounts;
        for (const auto &path : snapshot.files)
            ++nameCounts[QFileInfo(path).fileName().toCaseFolded()];
        const auto projectRoot = controller_.projects().value(thread->project).root;
        for (const auto &path : snapshot.files) {
            const auto name = QFileInfo(path).fileName();
            const auto fullPath = QDir::toNativeSeparators(path);
            auto display = name.isEmpty() ? fullPath : name;
            if (nameCounts.value(name.toCaseFolded()) > 1) {
                const auto relative = projectRoot.isEmpty() ? path : QDir(projectRoot).relativeFilePath(path);
                const bool outside = QDir::isAbsolutePath(relative) || relative == ".." || relative.startsWith("../");
                display = outside ? fullPath : QDir::toNativeSeparators(relative);
            }
            auto *item = new QListWidgetItem(display, files);
            item->setToolTip("<p>" + fullPath.toHtmlEscaped() + "</p>");
        }
        layout->addWidget(files);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog->open();
}

static bool raiseAttachmentPicker(QFileDialog *picker)
{
    if (!picker || !picker->isVisible())
        return false;
    picker->raise();
    picker->activateWindow();
    return true;
}

void Window::chooseAttachment(bool folder)
{
    const auto *thread = controller_.thread(current_);
    if (!thread || !add_->isVisible() || !input_->isEnabled())
        return;
    if (raiseAttachmentPicker(attachmentPicker_.data()))
        return;
    const auto id = thread->id;
    const auto project = thread->project;
    const auto viewSerial = sessionViewSerial_;
    const auto messageCount = thread->messages.size();
    const auto transfer = controller_.runtime(id).draftTransfer;
    auto start = attachmentPickerLocations_.value(project);
    if (start.isEmpty() || !QFileInfo(start).isDir())
        start = controller_.projects().value(project).root;
    auto *picker = new QFileDialog(this, folder ? "添加文件夹" : "添加文件", start);
    attachmentPicker_ = picker;
    picker->setObjectName("addAttachmentPicker");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(folder ? QFileDialog::Directory : QFileDialog::ExistingFiles);
    picker->setOption(QFileDialog::ShowDirsOnly, folder);
    connect(picker, &QFileDialog::accepted, this, [this, picker, id, project, viewSerial, messageCount, transfer] {
        // The original compose slot may have been sent or moved to/from the queue.
        // Normal edits within that same draft are fine.
        const auto *target = controller_.thread(id);
        if (current_ != id || sessionViewSerial_ != viewSerial || !target ||
            target->messages.size() != messageCount || controller_.runtime(id).draftTransfer != transfer ||
            !input_->isEnabled()) {
            info("草稿已切换或不再可编辑，未添加附件。请重新选择。");
            return;
        }
        const auto paths = picker->selectedFiles();
        appendFiles(paths, {});
        target = controller_.thread(id);
        if (!target)
            return;
        for (const auto &path : paths) {
            const QFileInfo source(path);
            const auto canonical = source.canonicalFilePath();
            if (!canonical.isEmpty() && target->draft.files.contains(canonical)) {
                // Keep only an in-memory hint, isolated per workspace.
                attachmentPickerLocations_.insert(project, QFileInfo(canonical).absolutePath());
                break;
            }
        }
    });
    picker->open();
}

void Window::replaceAttachment(const QString &id, const QString &path, bool folder)
{
    const auto *thread = controller_.thread(id);
    if (id != current_ || !thread || !input_->isEnabled() || !thread->draft.files.contains(path))
        return;
    if (raiseAttachmentPicker(attachmentPicker_.data()))
        return;
    const auto viewSerial = sessionViewSerial_;
    const auto messageCount = thread->messages.size();
    const auto transfer = controller_.runtime(id).draftTransfer;
    const auto parent = QFileInfo(path).absolutePath();
    const auto start = QFileInfo(parent).isDir() ? parent : controller_.projects().value(project_).root;
    auto *picker = new QFileDialog(this, folder ? "替换为文件夹" : "替换为文件", start);
    attachmentPicker_ = picker;
    picker->setObjectName("replaceAttachmentPicker");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(folder ? QFileDialog::Directory : QFileDialog::ExistingFile);
    picker->setOption(QFileDialog::ShowDirsOnly, folder);
    connect(picker, &QFileDialog::accepted, this, [this, picker, id, path, folder, viewSerial, messageCount, transfer] {
        const auto *thread = controller_.thread(id);
        if (id != current_ || sessionViewSerial_ != viewSerial || !thread ||
            thread->messages.size() != messageCount || controller_.runtime(id).draftTransfer != transfer ||
            !input_->isEnabled() || !thread->draft.files.contains(path)) {
            info("草稿或附件已变更，未替换附件。请重新选择。");
            return;
        }
        const auto selection = picker->selectedFiles();
        if (selection.size() != 1)
            return;
        action([&] {
            const auto replacement = describeAttachment(selection.first());
            if (replacement.directory != folder)
                throw Failure("请选择与所用菜单项一致的文件或文件夹。");
            auto draft = thread->draft;
            const auto index = draft.files.indexOf(path);
            if (replacement.path != path && draft.files.contains(replacement.path))
                throw Failure("草稿已包含这个来源。");
            if (replacement.path == path) {
                renderFiles(draft);
            } else {
                if (replacement.size > remainingAttachmentBytes(draft.files, path)) {
                    const auto message = QString("未替换附件：选中的文件会让草稿附件总大小超过 64 MiB。原附件已保留。");
                    showAttachmentNotice(message);
                    info(message);
                    input_->setFocus(Qt::OtherFocusReason);
                    return;
                }
                draft.files[index] = replacement.path;
                controller_.setDraft(id, draft);
                showAttachmentNotice();
            }
            input_->setFocus(Qt::OtherFocusReason);
        });
    });
    picker->open();
}

void Window::renderFiles(const Draft &draft)
{
    const auto traySerial = ++attachmentTraySerial_;
    const auto viewSerial = sessionViewSerial_;
    displayedFiles_ = draft.files;
    unavailableFiles_.clear();
    auto *layout = qobject_cast<QGridLayout *>(files_->layout());
    layout->removeWidget(attachmentTrayToggle_);
    while (auto *item = layout->takeAt(0)) {
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    const auto id = current_;
    QHash<QString, QStringList> groups;
    QHash<QString, int> occurrences;
    for (const auto &path : draft.files)
        groups[QFileInfo(path).fileName().toCaseFolded()] << path;
    int index = 0;
    for (const auto &path : draft.files) {
        const QFileInfo info(path);
        const auto name = info.fileName();
        const auto key = name.toCaseFolded();
        const auto paths = groups.value(key);
        const bool ambiguous = paths.size() > 1;
        const bool stale = info.isSymLink() || (!info.isDir() && !info.isFile());
        if (stale)
            unavailableFiles_.insert(path);
        const auto kind = stale ? QStringLiteral("失效附件") :
                          info.isDir() ? QStringLiteral("文件夹") : QStringLiteral("文件");
        auto *cell = new QWidget(files_);
        auto *parts = new QHBoxLayout(cell);
        parts->setContentsMargins(0, 0, 0, 0);
        parts->setSpacing(0);
        QString displayName = name;
        QString prefix = stale ? QStringLiteral("失效 · ") : QString();
        if (ambiguous) {
            // Keep same-name chips distinct even when parent labels are identical
            // or elided. The tooltip and accessible name carry the full source.
            const auto contextFor = [](const QString &file, qsizetype depth) {
                const auto parts = file.split('/', Qt::KeepEmptyParts);
                return parts.last(qMin(depth, parts.size())).join('/');
            };
            QString context = path;
            const auto depthLimit = path.count('/') + 1;
            for (qsizetype depth = 2; depth <= depthLimit; ++depth) {
                const auto tail = contextFor(path, depth);
                const bool unique = std::none_of(paths.cbegin(), paths.cend(), [&](const QString &other) {
                    return other != path && contextFor(other, depth).compare(tail, Qt::CaseInsensitive) == 0;
                });
                if (unique) {
                    context = tail;
                    break;
                }
            }
            prefix += QString::number(++occurrences[key]) + " · ";
            displayName = context;
        }
        auto *chip = new AttachmentChip(prefix, displayName, cell);
        chip->setObjectName("stagedAttachment");
        chip->setProperty("attachmentSourcePath", path);
        chip->setProperty("small", true);
        chip->setProperty("staleAttachment", stale);
        setLineIcon(chip, info.isDir() ? Icon::Folder : Icon::Attachment);
        chip->setIconSize({13, 13});
        const auto source = QDir::toNativeSeparators(path);
        const auto accessibleSource = ambiguous || stale ? source : name;
        chip->setAccessibleName(QStringLiteral("%1选项：%2").arg(kind, accessibleSource));
        const auto sourceTip = QStringLiteral("<p>%1：%2<br>点击文件名查看附件选项。%3</p>")
                                   .arg(kind, source.toHtmlEscaped(),
                                        stale ? QStringLiteral("<br>此来源已移动或不可用，可从菜单替换。")
                                              : QString());
        chip->setToolTip(sourceTip);
        parts->addWidget(chip, 1);
        auto *remove = button("×", cell);
        remove->setObjectName("removeStagedAttachment");
        remove->setProperty("small", true);
        remove->setFixedWidth(23);
        remove->setAccessibleName(QStringLiteral("移除%1：%2").arg(kind, accessibleSource));
        remove->setToolTip("从草稿移除，不删除原件");
        parts->addWidget(remove);
        cell->setMaximumWidth(qMin(chip->sizeHint().width(), chip->maximumWidth()) +
                              remove->width() + parts->spacing());
        chip->setContextMenuPolicy(Qt::CustomContextMenu);
        auto *sourceMenu = new QMenu(chip);
        sourceMenu->setObjectName("attachmentSourceMenu");
        // A rebuild retires the old controls immediately, even though Qt
        // can deliver queued actions before their deferred destruction.
        const auto isCurrentAttachment = [this, id, path, traySerial, viewSerial] {
            if (traySerial != attachmentTraySerial_ || viewSerial != sessionViewSerial_ || id != current_)
                return false;
            const auto *thread = controller_.thread(id);
            return thread && thread->draft.files.contains(path);
        };
        QAction *quickPreview = nullptr;
        const auto openPreview = [this, id, path](QDialog *dialog) {
            const auto serial = sessionViewSerial_;
            connect(dialog, &QDialog::finished, this, [this, id, serial, path] {
                QTimer::singleShot(0, this, [this, id, serial, path] {
                    if (id != current_ || serial != sessionViewSerial_)
                        return;
                    // Activation can rebuild the tray while the modal preview
                    // is open. Find the current chip by its exact source, not
                    // by a widget pointer or a possibly shared filename.
                    for (auto *chip : files_->findChildren<QPushButton *>("stagedAttachment")) {
                        if (chip->isVisible() && chip->isEnabled() &&
                            chip->property("attachmentSourcePath").toString() == path) {
                            chip->setFocus(Qt::OtherFocusReason);
                            return;
                        }
                    }
                    if (displayedFiles_.contains(path) && attachmentTrayToggle_->isVisible())
                        attachmentTrayToggle_->setFocus(Qt::OtherFocusReason);
                    else if (input_->isVisible())
                        input_->setFocus(Qt::OtherFocusReason);
                });
            });
            dialog->open();
        };
        static const QSet<QString> textSuffixes{
            "txt", "md", "log", "csv", "json", "yaml", "yml", "xml",
            "toml", "ini", "cpp", "h", "py", "js", "ts", "css", "html", "diff", "patch", "cmake",
            "c", "cc", "cxx", "hh", "hpp", "hxx", "qml", "swift", "m", "mm", "rs", "go",
            "java", "kt", "kts", "cs", "jsx", "tsx", "vue", "svelte", "sh", "ps1", "sql"
        };
        static const QSet<QString> buildFileNames{"cmakelists.txt", "makefile", "gnumakefile", "dockerfile"};
        if (!stale && info.isFile() && (textSuffixes.contains(info.suffix().toLower()) ||
                                        buildFileNames.contains(name.toCaseFolded()))) {
            quickPreview = sourceMenu->addAction("预览文本", this, [this, path, openPreview, isCurrentAttachment] {
                if (!isCurrentAttachment())
                    return;
                action([&] {
                    const auto source = describeAttachment(path);
                    if (source.directory || source.path != path)
                        throw Failure("附件来源已变更，无法预览。");
                    constexpr qint64 maxPreviewBytes = 128 * 1024;
                    QFile file(path);
                    if (!file.open(QIODevice::ReadOnly))
                        throw Failure("无法读取附件以预览。");
                    auto bytes = file.read(maxPreviewBytes + 1);
                    if (file.error() != QFileDevice::NoError)
                        throw Failure("无法读取附件以预览。");
                    if (bytes.size() > maxPreviewBytes)
                        throw Failure("文本超过 128 KB，未打开预览；附件仍可发送。");
                    if (bytes.startsWith("\xEF\xBB\xBF"))
                        bytes.remove(0, 3);
                    const auto contents = QString::fromUtf8(bytes);
                    if (bytes.contains('\0') || contents.toUtf8() != bytes)
                        throw Failure("预览仅支持 UTF-8 文本；附件仍可发送。");

                    auto *preview = new QDialog(this);
                    preview->setObjectName("attachmentTextPreviewDialog");
                    preview->setAttribute(Qt::WA_DeleteOnClose);
                    preview->setWindowTitle("附件预览 · " + source.name);
                    preview->resize(600, 410);
                    auto *layout = new QVBoxLayout(preview);
                    layout->setContentsMargins(16, 14, 16, 14);
                    layout->setSpacing(10);
                    auto *toolbar = new QHBoxLayout;
                    toolbar->addWidget(label("只读预览", "caption", preview));
                    toolbar->addStretch();
                    auto *wrap = new QCheckBox("自动换行", preview);
                    wrap->setObjectName("attachmentTextPreviewWrap");
                    wrap->setToolTip("只改变显示方式，不修改原文件");
                    toolbar->addWidget(wrap);
                    layout->addLayout(toolbar);
                    auto *editor = new QPlainTextEdit(preview);
                    editor->setObjectName("attachmentTextPreview");
                    editor->setAccessibleName("附件文本，只读");
                    editor->setReadOnly(true);
                    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
                    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
                    editor->setPlainText(contents);
                    connect(wrap, &QCheckBox::toggled, editor, [editor](bool enabled) {
                        editor->setLineWrapMode(enabled ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
                    });
                    layout->addWidget(editor, 1);
                    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, preview);
                    layout->addWidget(close);
                    connect(close, &QDialogButtonBox::rejected, preview, &QDialog::reject);
                    openPreview(preview);
                });
            });
            quickPreview->setObjectName("previewAttachmentText");
        }
        const auto suffix = info.suffix().toLower();
        if (!stale && info.isFile() && (suffix == "png" || suffix == "jpg" || suffix == "jpeg")) {
            const QByteArray format = suffix == "png" ? "png" : "jpeg";
            quickPreview = sourceMenu->addAction("预览图片", this, [this, path, format, openPreview, isCurrentAttachment] {
                if (!isCurrentAttachment())
                    return;
                action([&] {
                    const auto source = describeAttachment(path);
                    if (source.directory || source.path != path)
                        throw Failure("附件来源已变更，无法预览。");
                    constexpr qint64 maxPreviewBytes = 8 * 1024 * 1024;
                    QFile file(path);
                    if (!file.open(QIODevice::ReadOnly))
                        throw Failure("无法读取附件以预览。");
                    QBuffer bytes;
                    bytes.setData(file.read(maxPreviewBytes + 1));
                    if (file.error() != QFileDevice::NoError)
                        throw Failure("无法读取附件以预览。");
                    if (bytes.size() > maxPreviewBytes)
                        throw Failure("图片超过 8 MB，未打开预览；附件仍可发送。");
                    if (!bytes.open(QIODevice::ReadOnly))
                        throw Failure("无法读取附件以预览。");
                    QImageReader reader(&bytes, format);
                    reader.setAutoDetectImageFormat(false);
                    reader.setAutoTransform(true);
                    const auto size = reader.size();
                    if (size.isEmpty())
                        throw Failure("无法预览此 PNG 或 JPEG 图片；附件仍可发送。");
                    constexpr qint64 maxPixels = 8 * 1024 * 1024;
                    if (size.width() > 4096 || size.height() > 4096 ||
                        qint64(size.width()) * size.height() > maxPixels)
                        throw Failure("图片尺寸过大，未打开预览；附件仍可发送。");
                    auto image = reader.read();
                    if (image.isNull())
                        throw Failure("无法预览此 PNG 或 JPEG 图片；附件仍可发送。");

                    auto *preview = new QDialog(this);
                    preview->setObjectName("attachmentImagePreviewDialog");
                    preview->setAttribute(Qt::WA_DeleteOnClose);
                    preview->setWindowTitle("附件预览 · " + source.name);
                    const auto caption = QStringLiteral("%1 × %2 · 只读预览").arg(image.width()).arg(image.height());
                    preview->resize(640, 464);
                    preview->setMinimumSize(360, 280);
                    auto *layout = new QVBoxLayout(preview);
                    auto *toolbar = new QHBoxLayout;
                    toolbar->addWidget(label(caption, "caption", preview), 1);
                    auto *fit = button("适应窗口", preview);
                    fit->setObjectName("attachmentImageFit");
                    auto *actual = button("原始像素", preview);
                    actual->setObjectName("attachmentImageActual");
                    for (auto *mode : {fit, actual}) {
                        mode->setProperty("small", true);
                        mode->setCheckable(true);
                        mode->setAutoExclusive(true);
                        mode->setAutoDefault(false);
                        toolbar->addWidget(mode);
                    }
                    fit->setChecked(true);
                    layout->addLayout(toolbar);

                    auto *scroll = new QScrollArea(preview);
                    scroll->setObjectName("attachmentImageScroll");
                    scroll->setAccessibleName("图片预览，可用方向键滚动");
                    scroll->setFocusPolicy(Qt::StrongFocus);
                    scroll->setFrameShape(QFrame::NoFrame);
                    scroll->setAlignment(Qt::AlignCenter);
                    scroll->setWidgetResizable(true);
                    auto *surface = new AttachmentImageCanvas(std::move(image), scroll);
                    surface->setObjectName("attachmentImagePreview");
                    surface->setAccessibleName("附件图片，只读：" + source.name);
                    scroll->setWidget(surface);
                    layout->addWidget(scroll, 1);
                    connect(fit, &QPushButton::clicked, scroll, [scroll, surface] {
                        surface->setActualSize(false);
                        scroll->setWidgetResizable(true);
                    });
                    connect(actual, &QPushButton::clicked, scroll, [scroll, surface] {
                        scroll->setWidgetResizable(false);
                        surface->setActualSize(true);
                    });
                    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, preview);
                    layout->addWidget(close);
                    connect(close, &QDialogButtonBox::rejected, preview, &QDialog::reject);
                    openPreview(preview);
                });
            });
            quickPreview->setObjectName("previewAttachmentImage");
        }
        if (quickPreview) {
            const auto help = QStringLiteral("回车预览，空格打开附件菜单。");
            chip->setAccessibleDescription(help);
            chip->setToolTip(sourceTip + QStringLiteral("<p>%1</p>").arg(help.toHtmlEscaped()));
            auto *shortcut = new QShortcut(chip);
            shortcut->setKeys({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
            shortcut->setContext(Qt::WidgetShortcut);
            shortcut->setAutoRepeat(false);
            connect(shortcut, &QShortcut::activated, quickPreview, &QAction::trigger);
        }
        const bool openFolder = !stale && info.isDir();
        auto *reveal = sourceMenu->addAction(openFolder ? "打开此文件夹" : "打开来源目录", this,
                                            [this, path, openFolder, isCurrentAttachment] {
            if (!isCurrentAttachment())
                return;
            const auto destination = openFolder ? path : QFileInfo(path).absolutePath();
            const QFileInfo target(destination);
            // Never launch a file. Recheck the folder chip in case its source
            // was moved or replaced while the attachment menu was open.
            if (!target.isDir() || (openFolder && (target.isSymLink() || target.canonicalFilePath() != path))) {
                this->info(openFolder ? "附件文件夹已移动或变化。请重新选择来源。"
                                      : "附件的来源目录已不存在。");
                return;
            }
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(destination)))
                this->info("无法打开附件的来源目录。");
        });
        reveal->setObjectName("openAttachmentSource");
        auto *copyPath = sourceMenu->addAction("复制原始路径", this, [this, chip, path, isCurrentAttachment] {
            if (!isCurrentAttachment() || !chip->isVisible())
                return;
            const auto source = QDir::toNativeSeparators(path);
            if (copyText_)
                copyText_(source);
            else
                QGuiApplication::clipboard()->setText(source);
            this->info("已复制附件的原始路径。");
        });
        copyPath->setObjectName("copyAttachmentSourcePath");
        sourceMenu->addSeparator();
        auto *replaceFile = sourceMenu->addAction("替换为文件…", this,
                                                  [this, id, path, isCurrentAttachment] {
            if (isCurrentAttachment())
                replaceAttachment(id, path, false);
        });
        replaceFile->setObjectName("replaceAttachmentFile");
        sourceMenu->addAction("替换为文件夹…", this, [this, id, path, isCurrentAttachment] {
            if (isCurrentAttachment())
                replaceAttachment(id, path, true);
        })
            ->setObjectName("replaceAttachmentFolder");
        sourceMenu->addSeparator();
        sourceMenu->addAction("从草稿移除", remove, &QPushButton::click);
        connect(chip, &QWidget::customContextMenuRequested, this,
                [chip, sourceMenu, isCurrentAttachment](const QPoint &point) {
            if (isCurrentAttachment())
                sourceMenu->popup(chip->mapToGlobal(point));
        });
        connect(chip, &QPushButton::clicked, sourceMenu, [chip, sourceMenu, isCurrentAttachment] {
            if (isCurrentAttachment())
                sourceMenu->popup(chip->mapToGlobal(QPoint(0, chip->height())));
        });
        layout->addWidget(cell, index / 4, index % 4);
        ++index;
        connect(remove, &QPushButton::clicked, this, [this, id, path, isCurrentAttachment] {
            if (isCurrentAttachment())
                removeDraftAttachments(id, path);
        });
    }
    layout->addWidget(attachmentTrayToggle_, 0, 4, Qt::AlignRight);
    syncAttachmentTray();
    files_->setVisible(!draft.files.isEmpty());
}

void Window::syncAttachmentTray()
{
    constexpr int firstRowCount = 4;
    const auto total = displayedFiles_.size();
    const auto remaining = total - firstRowCount;
    const bool hasMore = remaining > 0;
    if (!hasMore)
        attachmentTrayExpanded_ = false;
    auto *layout = qobject_cast<QGridLayout *>(files_->layout());
    // In the four-column tray, a long name in one column must not take
    // all the room the other three need to show their filenames.
    for (int column = 0; column < firstRowCount; ++column)
        layout->setColumnStretch(column, hasMore ? 1 : 0);
    layout->setColumnStretch(firstRowCount, hasMore ? 0 : 1);
    for (int i = 0; i < layout->count(); ++i) {
        auto *cell = layout->itemAt(i)->widget();
        if (cell == attachmentTrayToggle_)
            continue;
        int row, column, rowSpan, columnSpan;
        layout->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
        cell->setVisible(attachmentTrayExpanded_ || row == 0);
    }
    const auto stale = unavailableFiles_.size();
    const auto suffix = stale ? QString(" · %1 项失效").arg(stale) : QString();
    attachmentTrayToggle_->setText((attachmentTrayExpanded_ ? QString("收起 ▴")
                                                              : QString("+%1 ▾").arg(remaining)) + suffix);
    attachmentTrayToggle_->setAccessibleName((attachmentTrayExpanded_ ? QString("收起附件")
                                                                        : QString("展开其余 %1 项附件").arg(remaining)) + suffix);
    const auto description = QString("草稿共 %1 项附件").arg(total) + suffix +
        (attachmentTrayExpanded_ ? QStringLiteral("。在附件区按 Esc 收起。") : QString());
    attachmentTrayToggle_->setAccessibleDescription(description);
    attachmentTrayToggle_->setToolTip(description);
    attachmentTrayToggle_->setVisible(hasMore);
    if (auto *collapse = files_->findChild<QShortcut *>("collapseAttachmentTrayShortcut", Qt::FindDirectChildrenOnly))
        collapse->setEnabled(attachmentTrayExpanded_);
}

void Window::removeDraftAttachments(const QString &id, const QString &path)
{
    const auto *thread = controller_.thread(id);
    if (id != current_ || !thread || thread->archived || !input_->isEnabled())
        return;
    auto draft = thread->draft;
    const auto original = draft.files;
    QStringList removed;
    if (path.isEmpty()) {
        if (draft.files.size() < 2)
            return;
        removed = std::exchange(draft.files, {});
    } else {
        const auto index = draft.files.indexOf(path);
        if (index < 0)
            return;
        draft.files.removeAt(index);
        removed << path;
    }
    removedAttachment_ = RemovedAttachment{id, original, removed, draft.files, thread->messages.size(),
                                           controller_.runtime(id).draftTransfer};
    if (removed.size() == 1) {
        const auto name = QFileInfo(path).fileName();
        const auto shortName = undoAttachment_->fontMetrics().elidedText(name, Qt::ElideMiddle, 180);
        undoAttachment_->setText(QStringLiteral("撤销移除 · %1").arg(shortName));
        undoAttachment_->setAccessibleName(QStringLiteral("撤销移除附件：%1").arg(QDir::toNativeSeparators(path)));
        undoAttachment_->setToolTip(QDir::toNativeSeparators(path));
    } else {
        const auto caption = QString("撤销移除 · %1 项附件").arg(removed.size());
        undoAttachment_->setText(caption);
        undoAttachment_->setAccessibleName(caption);
        undoAttachment_->setToolTip("恢复这批附件到当前草稿，不改动原件。");
    }
    controller_.setDraft(id, draft);
    input_->setFocus(Qt::OtherFocusReason);
}

void Window::restoreRemovedAttachment()
{
    if (!removedAttachment_ || !undoAttachment_->isVisible() || !input_->isEnabled())
        return;
    const auto &removed = *removedAttachment_;
    const auto *thread = controller_.thread(current_);
    if (!thread || current_ != removed.thread || thread->archived ||
        thread->draft.files != removed.remaining || thread->messages.size() != removed.messageCount ||
        controller_.runtime(current_).draftTransfer != removed.draftTransfer) {
        removedAttachment_.reset();
        undoAttachment_->hide();
        return;
    }
    // Validate the entire batch before consuming Undo so a moved source can be put back.
    for (const auto &path : removed.removed) {
        try {
            if (describeAttachment(path).path != path)
                throw Failure("附件来源已变更：" + QFileInfo(path).fileName());
        } catch (const Failure &error) {
            info(error.text + "。请将附件放回原位后重试撤销。");
            return;
        }
    }
    auto draft = thread->draft;
    draft.files = removed.original;
    removedAttachment_.reset();
    undoAttachment_->hide();
    controller_.setDraft(current_, draft);
    info("已恢复草稿附件。");
    input_->setFocus(Qt::OtherFocusReason);
}

void Window::buildModelMenu()
{
    modelMenu_->clear();
    const auto run = controller_.runtime(current_);
    if (!run.client)
        return;
    const auto id = current_;
    for (const auto &option : run.client->options()) {
        if (option.category == "thought_level")
            continue;
        auto *group = modelMenu_->addMenu(option.label);
        group->setEnabled(run.phase == Phase::Ready);
        for (const auto &[value, label] : option.choices) {
            auto *action = group->addAction(label);
            action->setCheckable(true);
            action->setChecked(option.value == value);
            connect(action, &QAction::triggered, this, [this, id, key = option.id, value] {
                controller_.configure(id, key, value);
            });
        }
    }
}

void Window::buildEffortMenu()
{
    effortMenu_->clear();
    const auto id = current_;
    const auto run = controller_.runtime(id);
    if (!run.client || run.phase != Phase::Ready)
        return;
    for (const auto &option : run.client->options()) {
        if (option.category != "thought_level")
            continue;
        auto *pane = new QWidget(effortMenu_);
        pane->setMinimumWidth(214);
        auto *layout = new QVBoxLayout(pane);
        layout->setContentsMargins(10, 9, 10, 9);
        layout->addWidget(label("思考强度", "caption", pane));
        auto *level = label("", "sectionTitle", pane);
        layout->addWidget(level);
        auto *slider = new QSlider(Qt::Horizontal, pane);
        slider->setRange(0, option.choices.size() - 1);
        slider->setTickPosition(QSlider::TicksBelow);
        const auto current = std::find_if(option.choices.cbegin(), option.choices.cend(),
                                         [&](const auto &entry) { return entry.first == option.value; });
        slider->setValue(current == option.choices.cend() ? 0 : std::distance(option.choices.cbegin(), current));
        level->setText(option.choices[slider->value()].second);
        connect(slider, &QSlider::valueChanged, pane, [level, choices = option.choices](int index) {
            level->setText(choices[index].second);
        });
        layout->addWidget(slider);
        auto *apply = button("应用", pane, true);
        layout->addWidget(apply, 0, Qt::AlignRight);
        connect(apply, &QPushButton::clicked, this, [this, id, slider, option] {
            controller_.configure(id, option.id, option.choices[slider->value()].first);
            effortMenu_->close();
        });
        auto *embedded = new QWidgetAction(effortMenu_);
        embedded->setDefaultWidget(pane);
        effortMenu_->addAction(embedded);
        return;
    }
}

void Window::buildCommandMenu()
{
    commandMenu_->clear();
    const auto run = controller_.runtime(current_);
    if (!run.client)
        return;
    const auto id = current_;
    const auto serial = sessionViewSerial_;
    const auto draft = input_->toPlainText();
    static const QRegularExpression barePrefix(R"(^/[A-Za-z0-9_-]*\z)");
    const bool completing = barePrefix.match(draft).hasMatch();
    const auto filter = completing ? draft.mid(1) : QString();
    for (const auto &[name, detail] : run.client->commands()) {
        if (!name.startsWith(filter, Qt::CaseInsensitive))
            continue;
        auto *item = commandMenu_->addAction("/" + name);
        item->setToolTip(detail);
        connect(item, &QAction::triggered, this, [this, id, serial, draft, completing, name] {
            if (id != current_ || serial != sessionViewSerial_ || !input_->isEnabled() ||
                input_->toPlainText() != draft)
                return;
            // Only replace an unfinished slash token. Ordinary text and
            // multiline drafts become arguments without losing their contents.
            auto cursor = input_->textCursor();
            cursor.movePosition(QTextCursor::Start);
            if (completing)
                cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
            cursor.insertText("/" + name + " ");
            input_->setTextCursor(cursor);
            input_->setFocus();
        });
    }
    commandMenu_->setToolTipsVisible(true);
    if (commandMenu_->isEmpty())
        commandMenu_->addAction("没有匹配的命令")->setEnabled(false);
}

void Window::exportConversation(const QString &id)
{
    if (auto *existing = findChild<QFileDialog *>("exportConversationPicker"); existing && existing->isVisible()) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    const auto *thread = controller_.thread(id);
    if (!thread)
        return;
    if (controller_.runtime(id).busy()) {
        info("请等本轮结束再导出会话。");
        return;
    }

    // Keep only the text and role labels, and freeze the snapshot before the
    // save dialog opens. No attachments, drafts, engine IDs or tool output.
    QList<QPair<QString, QString>> turns;
    for (const auto &message : thread->messages) {
        const bool hasText = !message.text.trimmed().isEmpty();
        const bool attachmentOnly = !hasText && message.role == "user" && !message.attachments.isEmpty();
        if (!hasText && !attachmentOnly)
            continue;
        QString heading;
        if (message.role == "user")
            heading = QStringLiteral("用户");
        else if (message.role == "steer")
            heading = QStringLiteral("用户 · 补充");
        else if (message.role == "assistant")
            heading = QStringLiteral("助手");
        else
            continue;
        turns.append({heading, attachmentOnly ? QStringLiteral("（本轮附件未包含在正文导出中。）") : message.text});
    }
    if (turns.isEmpty()) {
        info("此会话没有可以导出的对话正文。");
        return;
    }

    auto *picker = new QFileDialog(this, "导出会话正文（不含草稿和附件）",
                                  QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    picker->setObjectName("exportConversationPicker");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setFileMode(QFileDialog::AnyFile);
    const auto markdownFilter = QStringLiteral("Markdown (*.md)");
    const auto plainFilter = QStringLiteral("文本文件 (*.txt)");
    picker->setNameFilters({markdownFilter, plainFilter});
    picker->selectNameFilter(markdownFilter);
    picker->setDefaultSuffix("md");
    picker->selectFile("Orbite-会话");
    connect(picker, &QFileDialog::filterSelected, this, [picker, plainFilter](const QString &filter) {
        picker->setDefaultSuffix(filter == plainFilter ? "txt" : "md");
    });
    connect(picker, &QFileDialog::accepted, this,
            [this, picker, turns = std::move(turns), interrupted = thread->interrupted] {
        const auto path = picker->selectedFiles().value(0);
        const QFileInfo target(path);
        const bool markdown = target.suffix().compare("md", Qt::CaseInsensitive) == 0;
        const bool plain = target.suffix().compare("txt", Qt::CaseInsensitive) == 0;
        if (!target.isAbsolute() || (!markdown && !plain) || target.isSymLink() ||
            (target.exists() && !target.isFile())) {
            info("未导出。请选择一个普通的 .md 或 .txt 文件。");
            return;
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            info("未能保存会话正文，请检查目标目录后重试。");
            return;
        }
        const auto write = [&file](const QString &text) {
            const auto bytes = text.toUtf8();
            return file.write(bytes) == bytes.size();
        };
        bool ok = write(markdown ? "# Orbite 会话\n\n" : "Orbite 会话\n\n");
        if (ok && interrupted)
            ok = write(markdown ? "> 最近一轮未确认，正文可能不完整。\n\n"
                                : "最近一轮未确认，正文可能不完整。\n\n");
        for (const auto &turn : turns) {
            if (!ok)
                break;
            const auto heading = markdown ? "## " + turn.first : turn.first + "：";
            ok = write(heading + "\n\n") && write(turn.second) && write("\n\n");
        }
        if (!ok || !file.commit()) {
            info("未能保存会话正文，请检查目标目录后重试。");
            return;
        }
        info("已导出会话正文（不含草稿和附件）。");
    });
    picker->open();
}

void Window::threadMenu(const QPoint &position, const QString &id)
{
    QMenu menu(this);
    const auto *thread = controller_.thread(id);
    if (thread) {
        const auto run = controller_.runtime(id);
        menu.addAction("重命名…", this, [this, id, title = thread->title] {
            bool ok = false;
            const auto name = QInputDialog::getText(this, "重命名会话", "会话名称", QLineEdit::Normal, title, &ok);
            if (ok)
                controller_.rename(id, name);
        });
        menu.addAction(thread->pinned ? "取消置顶" : "置顶", this, [this, id, pinned = thread->pinned] {
            controller_.setPinned(id, !pinned);
        });
        menu.addAction(thread->archived ? "取消归档" : "归档", this, [this, id, archived = thread->archived] {
            controller_.setArchived(id, !archived);
            if (!archived)
                selectThread({});
            else
                archiveFilter_->setChecked(false);
            rebuildNavigation();
        })->setEnabled(!run.busy());
        menu.addAction("导出会话正文…", this, [this, id] { exportConversation(id); })
            ->setEnabled(!run.busy() && !thread->messages.isEmpty());
        if (!thread->archived) {
            auto *cua = menu.addAction("为此会话启用 Computer Use");
            cua->setCheckable(true);
            cua->setChecked(thread->useCua);
            cua->setEnabled(!run.busy() || thread->useCua);
            connect(cua, &QAction::triggered, this, [this, id](bool checked) {
                action([&] { controller_.setCua(id, checked); });
            });
        }
        menu.addSeparator();
    }
    if (!project_.isEmpty()) {
        const auto project = controller_.projects().value(project_);
        menu.addAction("在文件管理器中打开项目", this, [project] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(project.root));
        });
        menu.addAction("导入该项目的 CLI 会话…", this, [this, project] {
            info("正在读取该项目的 Antigravity 会话…");
            controller_.listRemote(project.id);
        });
    }
    menu.addAction("新会话", this, &Window::createSession);
    menu.exec(position);
}

void Window::showSettings()
{
    action([this] {
        QDialog dialog(this);
        dialog.setObjectName("orbiteSettings");
        dialog.setWindowTitle("Orbite 设置");
        dialog.setMinimumWidth(520);
        auto *layout = new QVBoxLayout(&dialog);
        auto askPath = [&dialog](QLineEdit *input) {
            const auto path = QFileDialog::getOpenFileName(&dialog, "选择可执行文件", input->text());
            if (!path.isEmpty())
                input->setText(path);
        };
        auto *cli = new QLineEdit(controller_.setting("agy"), &dialog);
        cli->setObjectName("antigravityCliPath");
        cli->setAccessibleName("Antigravity CLI 路径");
        auto *driver = new QLineEdit(controller_.setting("driver"), &dialog);
        driver->setObjectName("cuaDriverPath");
        driver->setAccessibleName("Cua Driver 路径");
        auto addPath = [&](const QString &title, QLineEdit *input, const QString &detected) {
            layout->addWidget(label(title, "caption", &dialog));
            auto *row = new QHBoxLayout;
            input->setPlaceholderText(detected.isEmpty() ? "自动查找未发现可执行文件" : detected);
            row->addWidget(input, 1);
            auto *choose = button("选择…", &dialog);
            row->addWidget(choose);
            connect(choose, &QPushButton::clicked, &dialog, [=] { askPath(input); });
            layout->addLayout(row);
        };
        addPath("Antigravity CLI", cli, controller_.executable());
        addPath("Cua Driver", driver, controller_.driver());
        layout->addWidget(label("界面外观", "caption", &dialog));
        auto *appearance = new QComboBox(&dialog);
        appearance->addItem("跟随系统", "system");
        appearance->addItem("浅色", "light");
        appearance->addItem("深色 · 夜蓝", "dark");
        appearance->setCurrentIndex(qMax(0, appearance->findData(controller_.setting("theme"))));
        layout->addWidget(appearance);
        auto *install = button("查看 Antigravity CLI 安装说明", &dialog);
        layout->addWidget(install);
        connect(install, &QPushButton::clicked, &dialog, [] {
            QDesktopServices::openUrl(QUrl("https://antigravity.google/docs/cli-install"));
        });
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        cli->setFocus(Qt::OtherFocusReason);
        if (dialog.exec() != QDialog::Accepted)
            return;
        const auto cliPath = cli->text().trimmed();
        const auto cuaPath = driver->text().trimmed();
        if ((!cliPath.isEmpty() && findTool("agy", cliPath).isEmpty()) ||
            (!cuaPath.isEmpty() && findTool("cua-driver", cuaPath).isEmpty()))
            throw Failure("设置未保存。请填写有效的可执行文件绝对路径。");
        controller_.setSetting("agy", cliPath);
        controller_.setSetting("driver", cuaPath);
        controller_.setSetting("theme", appearance->currentData().toString());
        applyAppearance(appearance->currentData().toString());
        info("设置已保存，程序路径会在下次连接时使用。");
    });
}

void Window::showExtension()
{
    action([this] {
        if (driverDiagnostics_ && driverDiagnostics_->isVisible()) {
            if (driverDiagnosticsView_ == sessionViewSerial_) {
                driverDiagnostics_->raise();
                driverDiagnostics_->activateWindow();
                return;
            }
            // The older dialog is scoped to another view and may still be
            // waiting for a probe. Its weak result targets expire with it.
            driverDiagnostics_->close();
        }
        auto *dialog = new QDialog(this);
        driverDiagnostics_ = dialog;
        driverDiagnosticsView_ = sessionViewSerial_;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setObjectName("computerUseDiagnostics");
        dialog->setWindowTitle("Computer Use");
        dialog->setMinimumWidth(500);
        auto *layout = new QVBoxLayout(dialog);
        auto *text = new QPlainTextEdit(dialog);
        text->setReadOnly(true);
        text->setMinimumHeight(170);
        const auto recovery = controller_.runtime(current_);
        const QString lastFailure = recovery.recovery == ConnectionRecovery::DriverUnavailable
            ? recovery.status + "\n\n" : QString();
        text->setPlainText(lastFailure + "检测本机已安装的驱动、MCP 工具和系统权限。\n"
                          "在会话菜单中单独启用；启用后，也可以从输入框下方的入口诊断或停用。");
        layout->addWidget(text);
        auto *row = new QHBoxLayout;
        text->setObjectName("computerUseDiagnosticText");
        auto *probe = button("检测本机", dialog, true);
        probe->setObjectName("computerUseProbe");
        probe->setToolTip("只读取驱动状态，不会打开系统授权流程。");
        auto *grant = button("打开授权流程", dialog);
        grant->setObjectName("computerUseAuthorize");
        auto *test = button("运行官方自测", dialog);
        test->setObjectName("computerUseSelfTest");
        auto *docs = button("安装说明", dialog);
        docs->setObjectName("computerUseDocs");
        row->addWidget(probe);
#ifdef Q_OS_MACOS
        row->addWidget(grant);
        row->addWidget(test);
#else
        grant->hide();
        test->hide();
#endif
        row->addWidget(docs);
        layout->addLayout(row);
        auto *busyNotice = label({}, "computerUseBusyNotice", dialog);
        busyNotice->setWordWrap(true);
        layout->addWidget(busyNotice);
        const auto refreshControls = [this, probe, grant, test, busyNotice] {
            const bool available = controller_.driverCheckAllowed();
            for (auto *operation : {probe, grant, test})
                operation->setEnabled(available);
            busyNotice->setText(available ? QString() :
                controller_.driverTesting() ? QString("正在执行驱动操作。完成后可再次检测。") :
                                              QString("某个会话正在使用桌面驱动。请等这一轮结束再检测。"));
            busyNotice->setVisible(!available);
        };
        connect(&controller_, &Controller::driverTestingChanged, dialog, refreshControls);
        connect(&controller_, &Controller::threadChanged, dialog, refreshControls);
        refreshControls();
        const auto targetId = current_;
        const auto targetView = sessionViewSerial_;
        auto *composeContext = label({}, "computerUseComposeContext", dialog);
        composeContext->setWordWrap(true);
        layout->addWidget(composeContext);
        auto *readOnly = button("填入只读联调指令", dialog);
        readOnly->setObjectName("computerUseComposeReadOnly");
        auto *bottom = new QHBoxLayout;
        bottom->addWidget(readOnly);
        bottom->addStretch();
        auto *settings = button("驱动路径设置…", dialog);
        settings->setObjectName("computerUseDriverSettings");
        settings->setToolTip("打开设置。保存驱动路径后，回到这里重新检测。");
        settings->setAutoDefault(false);
        bottom->addWidget(settings);
        layout->addLayout(bottom);
        connect(settings, &QPushButton::clicked, this, &Window::showSettings);
        const auto composeIssue = [this, targetId, targetView]() -> QString {
            if (targetId.isEmpty())
                return "如需填入指令，请在目标会话中重新打开诊断。";
            if (current_ != targetId || sessionViewSerial_ != targetView)
                return "已切换会话。请在目标会话中重新打开诊断。";
            const auto *thread = controller_.thread(targetId);
            if (!thread || !thread->useCua || thread->archived || controller_.runtime(targetId).busy())
                return "仅空闲、未归档且已启用 Computer Use 的会话可以填入指令。";
            if (!thread->draft.empty())
                return "目标会话已有草稿，不会覆盖。";
            if (!controller_.driverCheckAllowed())
                return "桌面驱动正忙。请等当前操作结束后，再填入指令。";
            return {};
        };
        const auto refreshCompose = [this, targetId, composeIssue, composeContext, readOnly] {
            const auto *thread = controller_.thread(targetId);
            const QString name = thread ? thread->title : QString();
            const auto issue = composeIssue();
            const bool compatible = readOnly->property("driverCompatible").toBool();
            const auto detail = !issue.isEmpty() ? issue :
                compatible ? QString("仅填入草稿，不会发送。") :
                             QString("请先点「检测本机」，确认驱动支持只读联调。");
            composeContext->setText(name.isEmpty() ? detail : QString("目标会话：%1\n%2").arg(name, detail));
            readOnly->setEnabled(issue.isEmpty() && compatible);
        };
        connect(this, &Window::sessionViewChanged, dialog, refreshCompose);
        connect(&controller_, &Controller::driverTestingChanged, dialog, refreshCompose);
        // A different session can acquire the driver while this dialog is open.
        connect(&controller_, &Controller::threadChanged, dialog, refreshCompose);
        refreshCompose();
        connect(&controller_, &Controller::driverConfigurationChanged, dialog, [text, readOnly, refreshCompose] {
            readOnly->setProperty("driverCompatible", false);
            refreshCompose();
            text->setPlainText("驱动路径已更改。请重新检测本机，再填入只读联调指令。");
        });
        connect(readOnly, &QPushButton::clicked, dialog, [this, dialog, readOnly, targetId, composeIssue, refreshCompose] {
            if (!composeIssue().isEmpty() || !readOnly->property("driverCompatible").toBool()) {
                refreshCompose();
                return;
            }
            controller_.setDraft(targetId, {R"(仅调用 Cua Driver 的 check_permissions，参数为 {"prompt": false}。只报告返回的权限状态。不要截屏、执行桌面动作或请求权限。)", {}});
            dialog->close();
            input_->setFocus();
        });
        const auto allow = [this, text]() {
            if (!controller_.driverCheckAllowed())
                return QString();
            const auto driver = controller_.driver();
            if (driver.isEmpty()) {
                text->setPlainText("找不到 cua-driver。请查看安装说明，或点「驱动路径设置」选择已安装的驱动。");
                return QString();
            }
            controller_.setDriverTesting(true);
            text->setPlainText("等待驱动返回结果…");
            return driver;
        };
        connect(probe, &QPushButton::clicked, dialog, [this, text, readOnly, allow, refreshCompose] {
            readOnly->setProperty("driverCompatible", false);
            refreshCompose();
            const auto driver = allow();
            if (driver.isEmpty())
                return;
            const auto driverRevision = controller_.driverConfigurationRevision();
            runJob(this, [driver] { return inspectDriver(driver); },
                   [this, output = QPointer<QPlainTextEdit>(text), driverRevision,
                    compose = QPointer<QPushButton>(readOnly), refreshCompose](const JobResult<DriverReport> &result) {
                controller_.setDriverTesting(false);
                if (!output || driverRevision != controller_.driverConfigurationRevision())
                    return;
                if (!result.value) {
                    output->setPlainText(result.error);
                    return;
                }
                const auto &report = *result.value;
                const bool reachable = report.daemon == DriverDaemon::Reachable;
                const QString daemon = reachable ? "可连接" :
                    report.daemon == DriverDaemon::Stopped ? "未运行" : "未确认";
                QStringList lines{QString("驱动版本  %1").arg(report.version), "桌面服务  " + daemon};
                lines << (!reachable ? QString("MCP  未探测，未启动驱动") :
                          report.protocol.isEmpty() ? QString("MCP  握手未完成") :
                          !report.toolListComplete ? QString("MCP  握手成功，未完整读取工具列表") :
                          QString("MCP  %1 · %2 项工具").arg(report.protocol).arg(report.toolCount));
#ifdef Q_OS_MACOS
                if (reachable) {
                    const auto state = [&](const QString &key) {
                        const auto value = report.permissions.value(key);
                        return !value.isBool() ? QString("未确认") : value.toBool() ? QString("已授权") : QString("未授权");
                    };
                    lines << ("辅助功能  " + state("accessibility")) << ("屏幕录制  " + state("screen_recording"));
                }
#endif
                if (reachable)
                    lines << (!report.toolListComplete ? "只读联调  尚未验证工具列表，请重新检测" :
                              report.readOnlyPermissionCheck ? "只读联调  可从会话发起，连接效果待验证" :
                              "只读联调  驱动未报告兼容的接口");
                if (compose) {
                    compose->setProperty("driverCompatible", reachable && report.toolListComplete &&
                                                              report.readOnlyPermissionCheck);
                    refreshCompose();
                }
                if (!report.permissionSource.isEmpty())
                    lines << "权限归属  " + report.permissionSource;
                if (!report.missingTools.isEmpty())
                    lines << "缺少工具  " + report.missingTools.join("、");
                lines += report.issues;
                output->setPlainText(lines.join('\n'));
            });
        });
        const auto invoke = [this, text, readOnly, allow, refreshCompose](bool selfTest) {
            const auto driver = allow();
            if (driver.isEmpty())
                return;
            readOnly->setProperty("driverCompatible", false);
            refreshCompose();
            const auto driverRevision = controller_.driverConfigurationRevision();
            runJob(this, [driver, selfTest] {
                if (selfTest)
                    driverSelfTest(driver);
                else
                    driverAuthorize(driver);
                return true;
            }, [this, output = QPointer<QPlainTextEdit>(text), driverRevision, selfTest](const JobResult<bool> &result) {
                controller_.setDriverTesting(false);
                if (output && driverRevision == controller_.driverConfigurationRevision())
                    output->setPlainText(result.value ? selfTest ? "驱动官方自测通过。" : "授权流程已完成，请重新检测权限。" : result.error);
            });
        };
        connect(grant, &QPushButton::clicked, dialog, [invoke] { invoke(false); });
        connect(test, &QPushButton::clicked, dialog, [invoke] { invoke(true); });
        connect(docs, &QPushButton::clicked, dialog, [] {
            QDesktopServices::openUrl(QUrl("https://cua.ai/docs/cua-driver/quickstart"));
        });
        dialog->show();
    });
}

void Window::showRemote(const QString &project, const QList<RemoteThread> &rows)
{
    const auto destination = controller_.projects().value(project);
    if (destination.root.isEmpty())
        return;
    const auto name = projectName(destination);
    QSet<QString> imported;
    for (const auto &thread : controller_.threads()) {
        if (thread.project == project)
            imported.insert(thread.remote);
    }
    QList<RemoteThread> available;
    for (const auto &session : rows) {
        if (session.id.isEmpty() || session.root != destination.root || imported.contains(session.id))
            continue;
        imported.insert(session.id);
        available << session;
    }
    if (available.isEmpty()) {
        info(QString("项目「%1」没有尚未导入的 Antigravity 会话。").arg(name));
        return;
    }

    QDialog dialog(this);
    dialog.setObjectName("remoteImportDialog");
    dialog.setWindowTitle("导入 Antigravity 会话");
    dialog.resize(560, 400);
    auto *layout = new QVBoxLayout(&dialog);
    auto *target = new ElidedLabel(QString("导入到：%1").arg(name), &dialog);
    target->setObjectName("remoteImportDestination");
    layout->addWidget(target);
    const auto fullPath = QDir::toNativeSeparators(destination.root);
    auto *path = new ElidedLabel(fullPath, &dialog);
    path->setObjectName("remoteImportPath");
    path->setAccessibleName(fullPath);
    path->setToolTip(fullPath);
    layout->addWidget(path);
    layout->addWidget(label("选择要导入的会话。连接该会话前不会读取正文。", "caption", &dialog));

    auto *sessions = new QListWidget(&dialog);
    sessions->setObjectName("remoteImportSessions");
    sessions->setAccessibleName("可导入的会话");
    sessions->setSelectionMode(QAbstractItemView::ExtendedSelection);
    for (qsizetype i = 0; i < available.size(); ++i) {
        const auto &session = available.at(i);
        const auto title = session.title.trimmed().isEmpty() ? QString("未命名会话") : session.title;
        const auto date = session.updated.isValid()
            ? QString("  ·  %1").arg(session.updated.toLocalTime().toString("yyyy-MM-dd HH:mm")) : QString();
        auto *item = new QListWidgetItem(title + date, sessions);
        item->setData(Qt::UserRole, i);
    }
    layout->addWidget(sessions, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *commit = buttons->button(QDialogButtonBox::Ok);
    commit->setObjectName("remoteImportConfirm");
    const auto updateCount = [sessions, commit] {
        const auto count = sessions->selectedItems().size();
        commit->setEnabled(count > 0);
        commit->setText(count ? QString("导入 %1 项").arg(count) : QString("导入"));
    };
    connect(sessions, &QListWidget::itemSelectionChanged, &dialog, updateCount);
    updateCount();
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QList<RemoteThread> selected;
    for (const auto *item : sessions->selectedItems())
        selected << available.at(item->data(Qt::UserRole).toLongLong());
    if (selected.isEmpty())
        return;
    action([&] {
        const auto count = controller_.importRemote(project, selected);
        info(QString("已导入 %1 个会话到「%2」。").arg(count).arg(name));
    });
}

void Window::importLegacy()
{
    const auto path = QFileDialog::getOpenFileName(this, "导入 Orbite 0.7 的 JSON 资料", {}, "JSON (*.json)");
    if (path.isEmpty())
        return;
    action([&] {
        QFile source(path);
        if (!source.open(QIODevice::ReadOnly) || source.size() > 128 * 1024 * 1024)
            throw Failure("无法读取迁移资料。");
        const auto count = controller_.importLegacy(source.readAll());
        if (project_.isEmpty() && !controller_.projects().isEmpty()) {
            project_ = controller_.projects().firstKey();
            selectThread({});
        }
        rebuildNavigation();
        info(QString("已导入 %1 个会话。首次使用旧项目时，请打开导入前的原目录；打开其他目录不会迁移会话。").arg(count));
    });
}

void Window::applyAppearance(const QString &choice)
{
    applyTheme(choice);
    refreshLineIcons(this);
    syncThread();
    review_->updateTheme();
    rebuildNavigation();
    scheduleTranscript();
}

void Window::displayReview(bool open)
{
    const QSignalBlocker blocked(reviewButton_);
    const bool show = open && !current_.isEmpty();
    reviewButton_->setChecked(show);
    const bool opening = show && review_->isHidden();
    const auto *focus = QApplication::focusWidget();
    const bool returnFocus = !show && !current_.isEmpty() && reviewReturnId_ == current_ &&
                             focus && (focus == review_ || review_->isAncestorOf(focus));
    if (!show)
        reviewReturnId_.clear();
    if (show)
        updateSidebarForReview(true, width());
    review_->setVisible(show);
    if (!show)
        updateSidebarForReview(false, width());
    if (returnFocus)
        transcript_->setFocus(Qt::OtherFocusReason);
    if (opening) {
        auto *split = qobject_cast<QSplitter *>(review_->parentWidget());
        auto sizes = split->sizes();
        const int handles = (sizes[0] > 0 ? 2 : 1) * split->handleWidth();
        const int remaining = split->contentsRect().width() - sizes[0] - handles;
        const int chatMin = split->widget(1)->minimumWidth();
        sizes[2] = qBound(review_->minimumWidth(), reviewWidth_,
                          qMax(review_->minimumWidth(), remaining - chatMin));
        sizes[1] = qMax(chatMin, remaining - sizes[2]);
        split->setSizes(sizes);
    }
    if (show) {
        if (reviewId_ != current_) {
            reviewId_ = current_;
            review_->bind(current_);
        } else {
            review_->refresh();
        }
    }
}

void Window::saveReviewWidth()
{
    reviewWidthTimer_.stop();
    try {
        controller_.setSetting("reviewPaneWidth", QString::number(reviewWidth_));
    } catch (const Failure &) {
        // Keep the chosen width for this window without making a settings
        // write failure block closing or interfere with conversation autosave.
    }
}

void Window::updateSidebarForReview(bool reviewing, int availableWidth)
{
    if (!sidebarAction_ || !review_)
        return;
    const auto *split = qobject_cast<QSplitter *>(centralWidget());
    if (!split)
        return;
    const int threePanes = split->widget(0)->minimumWidth() + split->widget(1)->minimumWidth() +
                           review_->minimumWidth() + 2 * split->handleWidth();
    if (reviewing && availableWidth < threePanes && sidebarAction_->isChecked()) {
        sidebarSuppressedForReview_ = true;
        sidebarAction_->setChecked(false);
    } else if (sidebarSuppressedForReview_ && (!reviewing || availableWidth >= threePanes)) {
        sidebarSuppressedForReview_ = false;
        sidebarAction_->setChecked(true);
    }
}

void Window::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (review_ && !review_->isHidden())
        updateSidebarForReview(true, event->size().width());
    if (approvalDetailExpanded_)
        approvalBody_->setFixedHeight(qBound(90, event->size().height() / 3, 300));
}

bool Window::event(QEvent *event)
{
    const auto result = QMainWindow::event(event);
    if (event->type() != QEvent::WindowActivate || !files_ || displayedFiles_.isEmpty())
        return result;
    const auto *thread = controller_.thread(current_);
    if (!thread || thread->draft.files != displayedFiles_)
        return result;

    // Recheck local sources when the user returns from the file manager.
    // Never change or restage the draft just because a source has moved.
    QSet<QString> unavailable;
    for (const auto &path : displayedFiles_) {
        const QFileInfo source(path);
        if (source.isSymLink() || (!source.isDir() && !source.isFile()))
            unavailable.insert(path);
    }
    if (unavailable != unavailableFiles_)
        renderFiles(thread->draft);
    return result;
}

void Window::closeEvent(QCloseEvent *event)
{
    if (controller_.applying()) {
        info("正在应用补丁，完成后可以关闭窗口。");
        event->ignore();
        return;
    }
    if (controller_.busy() &&
        QMessageBox::question(this, "退出 Orbite", "仍有会话或操作在运行。退出会终止会话，是否继续？",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        event->ignore();
        return;
    }
    // An unsuccessful autosave must not turn a normal close into data loss.
    // Try writing again without stopping the engine or changing the draft.
    if (!controller_.flush()) {
        info("还有会话内容未保存，窗口保持打开。请检查存储空间或写入权限，然后重试。");
        event->ignore();
        return;
    }
    if (reviewWidthTimer_.isActive())
        saveReviewWidth();
    controller_.stopAll();
    event->accept();
}

}

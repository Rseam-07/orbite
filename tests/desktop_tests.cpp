#include <QCheckBox>
#include "attachments.h"
#include "theme.h"
#include "window.h"
#include "workbench.h"

#include <QAbstractItemView>
#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QTabWidget>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSplitter>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStatusBar>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTextFrame>
#include <QTextFragment>
#include <QTextTable>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTextBrowser>
#include <QTextBlock>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QUrl>
#include <QUuid>
#include <QVariantAnimation>
#include <QtTest>
#include <algorithm>

using namespace orbite;

class FlipPaintProbe : public QObject {
public:
    QElapsedTimer clock;
    QList<qint64> paints;
    qint64 dispatchReturnMs = -1;

    void reset()
    {
        paints.clear();
        dispatchReturnMs = -1;
        clock.start();
    }

    void markDispatchReturned()
    {
        dispatchReturnMs = clock.elapsed();
    }

    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Paint && clock.isValid())
            paints.append(clock.elapsed());
        return false;
    }

    void report(const char *direction) const
    {
        QList<qint64> gaps;
        for (qsizetype i = 1; i < paints.size(); ++i)
            gaps.append(paints.at(i) - paints.at(i - 1));
        std::sort(gaps.begin(), gaps.end());
        if (!gaps.isEmpty()) {
            qInfo().nospace() << "Qt X11 flip " << direction << ": "
                              << paints.size() << " paint events, first at "
                              << paints.first() << " ms from dispatch start, median gap "
                              << gaps.at(gaps.size() / 2) << " ms, max gap "
                              << gaps.last() << " ms";
        }
        // A synchronous paint can occur during dispatch. Do not report a
        // negative queue delay or assume this timestamp is display scan-out.
        if (dispatchReturnMs >= 0 && !paints.isEmpty()) {
            const bool beforeReturn = paints.first() < dispatchReturnMs;
            qInfo().nospace() << "Qt X11 flip dispatch " << direction << ": call "
                              << dispatchReturnMs << " ms, first paint "
                              << (beforeReturn ? "during call" : "at/after call return")
                              << ", post-return wait " << qMax(qint64(0), paints.first() - dispatchReturnMs)
                              << " ms";
        }
    }
};

class AttachmentSourceProbe : public QObject {
    Q_OBJECT
public:
    QList<QUrl> opened;

public slots:
    void record(const QUrl &url) { opened << url; }
};

class DesktopTests : public QObject {
    Q_OBJECT

    QFile timing_;
    QElapsedTimer suiteClock_;
    QElapsedTimer caseClock_;

    bool recordTiming(const QByteArray &phase, qint64 caseMs)
    {
        // Only QtTest case identifiers and elapsed times. Flush before the
        // fixture runs so a killed process still leaves its last start marker.
        const QByteArray row = phase + '\t' + QByteArray::number(suiteClock_.elapsed()) + '\t' +
            QByteArray::number(caseMs) + '\t' + QTest::currentTestFunction() + '\t' +
            QByteArray(QTest::currentDataTag()) + '\n';
        return timing_.write(row) == row.size() && timing_.flush();
    }

private slots:
    void initTestCase()
    {
        qApp->setStyle("Fusion");
        if (qEnvironmentVariableIntValue("ORBITE_RECORD_DESKTOP_TIMING") == 1) {
            timing_.setFileName("orbite-desktop-timing.tsv");
            QVERIFY2(timing_.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(timing_.errorString()));
            suiteClock_.start();
        }
    }

    void init()
    {
        if (!timing_.isOpen())
            return;
        QVERIFY2(recordTiming("start", 0), qPrintable(timing_.errorString()));
        caseClock_.start();
    }

    void cleanup()
    {
        if (!timing_.isOpen() || !caseClock_.isValid())
            return;
        const auto elapsed = caseClock_.elapsed();
        caseClock_.invalidate();
        QVERIFY2(recordTiming("end", elapsed), qPrintable(timing_.errorString()));
    }

    void aboutShowsSelectableBuildIdentity()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Profile profile(temp.path());
        Controller controller(profile);
        Window window(controller);
        window.show();
        auto *about = window.findChild<QAction *>("aboutOrbite");
        QVERIFY(about);
        about->trigger();
        auto *dialog = window.findChild<QDialog *>("aboutOrbiteDialog");
        QVERIFY(dialog);
        QVERIFY(dialog->isVisible());
        auto *identity = dialog->findChild<QLineEdit *>("aboutBuildIdentity");
        QVERIFY(identity);
        QVERIFY(identity->isReadOnly());
        QCOMPARE(identity->text(), buildIdentity());
        QVERIFY(!identity->text().contains(temp.path()));
        identity->selectAll();
        QCOMPARE(identity->selectedText(), buildIdentity());
        about->trigger();
        QCOMPARE(window.findChildren<QDialog *>("aboutOrbiteDialog").size(), 1);
        dialog->reject();
        QTRY_VERIFY(!window.findChild<QDialog *>("aboutOrbiteDialog"));
    }

    void projectToApprovalToDelivery()
    {
        QTemporaryDir temp;
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Atlas";
        QVERIFY(QDir().mkdir(workspace));
        const auto git = [&](const QStringList &args) {
            const auto result = runCommand(findTool("git"), args, workspace, 10000, 1024 * 1024);
            if (result.code)
                throw Failure(QString::fromUtf8(result.error));
        };
        git({"init", "-q"});
        QFile readme(workspace + "/README.md");
        QVERIFY(readme.open(QIODevice::WriteOnly));
        readme.write("# Atlas\n");
        readme.close();
        git({"add", "."});
        git({"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test", "commit", "-qm", "base"});
        Profile profile(root + "/profile");
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        const auto capture = qEnvironmentVariable("ORBITE_SCREENSHOT");
        if (!capture.isEmpty()) {
            const auto notes = root + "/NotesKit";
            QVERIFY(QDir().mkdir(notes));
            profile.save(Project{"preview-notes", notes});
            Thread review;
            review.id = "preview-interrupted";
            review.project = "preview-notes";
            review.title = "查看导出流程";
            review.interrupted = true;
            review.updated = QDateTime::currentDateTime().addSecs(-3600);
            profile.save(review);
            Thread recent;
            recent.id = "preview-draft";
            recent.project = "preview-notes";
            recent.title = "整理发布清单";
            recent.draft.text = "待续草稿";
            recent.updated = QDateTime::currentDateTime().addSecs(-7200);
            profile.save(recent);
        }
        Controller controller(profile, fixture);
        applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        const auto captureView = [&](Window &window, const QString &view) {
            if (capture.isEmpty())
                return true;
            const QFileInfo info(capture);
            const auto *flip = window.findChild<QWidget *>("pageFlip");
            QElapsedTimer settle;
            settle.start();
            while (flip && flip->isVisible() && settle.elapsed() < 1200)
                QTest::qWait(20);
            QTest::qWait(40);
            return (!flip || !flip->isVisible()) &&
                   window.grab().save(info.dir().filePath(info.completeBaseName() + view + ".png"));
        };
        Window window(controller);
        window.resize(1350, 820);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setIsolated(id, true);
        auto *header = window.findChild<QWidget *>("projectHeader");
        auto *crumb = window.findChild<QLabel *>("workspaceCrumb");
        auto *title = window.findChild<QLabel *>("threadTitle");
        auto *start = window.findChild<QPushButton *>("workspaceNewSession");
        auto *extensions = window.findChild<QPushButton *>("workspaceExtensions");
        auto *context = window.findChild<QLabel *>("sessionWorkspaceContext");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        QVERIFY(header && crumb && title && start && home && extensions && context);
        QVERIFY(!start->isCheckable() && home->isCheckable() && !home->isChecked());
        QCOMPARE(crumb->text(), "Atlas");
        QCOMPARE(crumb->parentWidget(), title->parentWidget());
        QTRY_VERIFY(qAbs(crumb->geometry().center().y() - title->geometry().center().y()) <= 4);
        QVERIFY(header->height() <= 55);
        QCOMPARE(start->parentWidget(), extensions->parentWidget());
        QVERIFY(start->geometry().top() < extensions->geometry().top());
        QVERIFY(context->isVisible());
        QCOMPARE(context->text(), "工作区 · Atlas");
        QVERIFY(captureView(window, "-new-session"));
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(input);
        input->setPlainText("为 Atlas 增加一份审阅笔记，方便随工作树补丁交付。");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        QVERIFY(send && send->isEnabled());
        QTest::mouseClick(send, Qt::LeftButton);
        auto *allow = window.findChild<QPushButton *>("allowOnce");
        QVERIFY(allow);
        QTRY_VERIFY_WITH_TIMEOUT(allow->isVisible() && allow->isEnabled(), 10000);
        auto *approvalTitle = window.findChild<QLabel *>("singleApprovalTitle");
        auto *approvalChoice = window.findChild<QComboBox *>("pendingApprovalChoice");
        QVERIFY(approvalTitle && approvalChoice);
        QVERIFY(approvalTitle->isVisible() && !approvalChoice->isVisible());
        QCOMPARE(approvalTitle->text(), "写入 review-notes.txt");
        auto *pendingTranscript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(pendingTranscript);
        QTRY_VERIFY(pendingTranscript->toPlainText().contains("等待你的审批…"));
        QVERIFY(captureView(window, "-approval"));
        QTest::mouseClick(allow, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("已写入"), 5000);
        auto *effort = window.findChild<QToolButton *>("effortControl");
        QVERIFY(effort && effort->isVisible());
        QCOMPARE(effort->text(), "中等");
        controller.configure(id, "effort", "high");
        QTRY_COMPARE_WITH_TIMEOUT(effort->text(), "高", 3000);
        input->setFocus();
        QTest::keyClicks(input, "/pl");
        auto *suggestions = input->findChild<QCompleter *>();
        QVERIFY(suggestions);
        QTRY_VERIFY_WITH_TIMEOUT(suggestions->popup()->isVisible(), 3000);
        QTest::keyClick(suggestions->popup(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(input->toPlainText(), "/plan ", 2000);
        QToolButton *commandButton = nullptr;
        for (auto *button : window.findChildren<QToolButton *>()) {
            if (button->accessibleName() == "斜杠命令") {
                commandButton = button;
                break;
            }
        }
        QVERIFY(commandButton && commandButton->menu());
        auto *commands = commandButton->menu();
        const auto draftWithLines = QStringLiteral("保留首行\n以及第二行");
        input->setPlainText(draftWithLines);
        QVERIFY(QMetaObject::invokeMethod(commands, "aboutToShow", Qt::DirectConnection));
        QCOMPARE(commands->actions().size(), 1);
        QCOMPARE(commands->actions().first()->text(), "/plan");
        commands->actions().first()->trigger();
        QCOMPARE(input->toPlainText(), "/plan " + draftWithLines);
        input->undo();
        QCOMPARE(input->toPlainText(), draftWithLines);
        input->setPlainText("/pl");
        QVERIFY(QMetaObject::invokeMethod(commands, "aboutToShow", Qt::DirectConnection));
        QCOMPARE(commands->actions().size(), 1);
        commands->actions().first()->trigger();
        QCOMPARE(input->toPlainText(), "/plan ");
        input->clear();

        QVERIFY(!QFileInfo::exists(workspace + "/review-notes.txt"));
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        QVERIFY(review);
        QTest::mouseClick(review, Qt::LeftButton);
        auto *patchView = window.findChild<QPlainTextEdit *>("gitPatch");
        QTRY_VERIFY_WITH_TIMEOUT(patchView->toPlainText().contains("Qt 工作树验收"), 5000);
        const auto *panel = window.findChild<QWidget *>("reviewPanel");
        QVERIFY(panel && panel->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(panel->width() >= 340, 3000);
        const auto *list = window.findChild<QListWidget *>("changedFiles");
        QVERIFY(list);
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 1, 5000);
        auto *filter = window.findChild<QLineEdit *>("workspaceFilter");
        auto *workspaceMatches = window.findChild<QLabel *>("workspaceReviewMatches");
        QVERIFY(filter && workspaceMatches);
        QVERIFY(!workspaceMatches->isVisible());
        QCOMPARE(list->textElideMode(), Qt::ElideMiddle);
        filter->setText("different.txt");
        QCOMPARE(list->currentRow(), -1);
        QVERIFY(patchView->toPlainText().isEmpty());
        QVERIFY(workspaceMatches->isVisible());
        QCOMPARE(workspaceMatches->text(), "0 / 1");
        filter->setText("REVIEW");
        QTRY_VERIFY_WITH_TIMEOUT(patchView->toPlainText().contains("Qt 工作树验收"), 5000);
        QCOMPARE(workspaceMatches->text(), "1 / 1");
        QCOMPARE(workspaceMatches->accessibleName(), "匹配 1 项，共 1 项文件");
        QVERIFY(captureView(window, "-review-filter"));
        filter->clear();
        QVERIFY(!workspaceMatches->isVisible());
        auto *tabs = panel->findChild<QTabWidget *>();
        QVERIFY(tabs);
        tabs->setCurrentIndex(1);
        auto *sessionFilter = window.findChild<QLineEdit *>("sessionFilter");
        auto *sessionDiff = window.findChild<QPlainTextEdit *>("sessionDiff");
        auto *sessionMatches = window.findChild<QLabel *>("sessionReviewMatches");
        auto *viewMode = window.findChild<QComboBox *>("sessionDiffViewMode");
        QVERIFY(sessionFilter && sessionDiff && sessionMatches && viewMode);
        QTRY_VERIFY_WITH_TIMEOUT(sessionDiff->toPlainText().contains("Qt 工作树验收"), 5000);
        QVERIFY(sessionDiff->isReadOnly() && viewMode->isEnabled());
        QCOMPARE(viewMode->currentData().toString(), "both");
        const auto both = sessionDiff->toPlainText();
        QVERIFY(both.contains("变更前\n") && both.contains("变更后\n"));
        viewMode->setCurrentIndex(viewMode->findData("before"));
        QVERIFY(sessionDiff->toPlainText().isEmpty());
        QCOMPARE(sessionDiff->placeholderText(), "这项变更没有变更前文本。");
        viewMode->setCurrentIndex(viewMode->findData("after"));
        QCOMPARE(sessionDiff->toPlainText(), "Qt 工作树验收\n");
        QVERIFY(captureView(window, "-session-after"));
        QVERIFY(!sessionMatches->isVisible());
        sessionFilter->setText("missing.txt");
        QVERIFY(sessionDiff->toPlainText().isEmpty());
        QVERIFY(!viewMode->isEnabled());
        QVERIFY(sessionMatches->isVisible());
        QCOMPARE(sessionMatches->text(), "0 / 1");
        QApplication::setActiveWindow(&window);
        sessionFilter->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(sessionFilter));
        QTest::keyClick(sessionFilter, Qt::Key_Return);
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(sessionFilter));
        sessionFilter->setText("REVIEW");
        QTRY_COMPARE(sessionDiff->toPlainText(), "Qt 工作树验收\n");
        QVERIFY(viewMode->isEnabled());
        viewMode->setCurrentIndex(viewMode->findData("both"));
        QCOMPARE(sessionDiff->toPlainText(), both);
        QTest::keyClick(sessionFilter, Qt::Key_Enter, Qt::KeypadModifier);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(sessionDiff));
        QVERIFY(input->toPlainText().isEmpty());
        tabs->setCurrentIndex(0);
        QVERIFY(filter->text().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(list->isVisible() &&
            window.findChild<QLabel *>("reviewSummary")->text().contains("1 个变更"), 3000);
        QTest::qWait(200);
        QVERIFY(captureView(window, ""));
        if (!capture.isEmpty()) {
            // Synthetic desktop capture; no personal data or real clipboard access.
            QImage screenshot(3840, 2160, QImage::Format_RGB32);
            screenshot.fill(QColor("#e9edf3"));
            QPainter painter(&screenshot);
            painter.fillRect(0, 0, 3840, 240, QColor("#162b47"));
            painter.fillRect(72, 320, 900, 1750, QColor("#d4dee9"));
            painter.fillRect(1040, 320, 2728, 1750, QColor("#fcfcfd"));
            painter.setFont(QFont("sans-serif", 84, QFont::DemiBold));
            painter.setPen(Qt::white);
            painter.drawText(96, 160, "Atlas / Export inspector");
            painter.setPen(QColor("#162b47"));
            painter.setFont(QFont("sans-serif", 48));
            painter.drawText(1130, 508, "Release notes");
            painter.setFont(QFont("sans-serif", 24));
            for (int i = 0; i < 12; ++i)
                painter.drawText(1130, 630 + i * 86, QString("Record %1   ·   Export check complete").arg(i + 1));
            painter.fillRect(3700, 2020, 96, 96, QColor("#36ac91"));
            painter.end();
            const auto imagePath = root + "/Atlas screenshot.png";
            QVERIFY(screenshot.save(imagePath, "PNG"));
            controller.setDraft(id, {"Check the export screenshot before sending.", {imagePath}});
            auto *imageAction = window.findChild<QAction *>("previewAttachmentImage");
            QVERIFY(imageAction);
            imageAction->trigger();
            auto *imageDialog = window.findChild<QDialog *>("attachmentImagePreviewDialog");
            QVERIFY(imageDialog && imageDialog->isVisible());
            const QFileInfo target(capture);
            const auto output = [&](const QString &suffix) {
                return target.dir().filePath(target.completeBaseName() + suffix + ".png");
            };
            QTest::qWait(70);
            QVERIFY(imageDialog->grab().save(output("-image-preview")));
            imageDialog->resize(imageDialog->minimumSize());
            QTest::qWait(70);
            QVERIFY(imageDialog->grab().save(output("-image-compact")));
            imageDialog->reject();
            controller.setDraft(id, {});
        }
        QTest::mouseClick(home, Qt::LeftButton);
        QVERIFY(window.currentId().isEmpty());
        QVERIFY(home->isChecked() && !start->isChecked());
        QVERIFY(window.findChild<QWidget *>("workbench")->isVisible());
        const auto visibleTile = [&] {
            const auto rows = window.findChildren<QPushButton *>();
            return std::any_of(rows.begin(), rows.end(), [](const auto *row) {
                return row->property("workspaceRow").toBool() && row->isVisible() && row->height() >= 48;
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(visibleTile(), 3000);
        QVERIFY(captureView(window, "-workbench"));
        const auto patch = buildPatch(controller.scopeFor(id));
        controller.deliver(id, patch);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.applying(), 5000);
        QVERIFY(QFileInfo::exists(workspace + "/review-notes.txt"));
        window.close();
        QVERIFY(profile.threads().value(id).messages.last().text.contains("已写入"));
    }

    void reviewLabelsUnmergedGitPathsBeforeOrdinaryChanges()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/conflict";
        QVERIFY(QDir().mkdir(workspace));
        const auto git = [&](const QStringList &args, int expected = 0) {
            const auto result = runCommand(findTool("git"), args, workspace, 10000, 1024 * 1024);
            if (result.code != expected)
                throw Failure(QString::fromUtf8(result.error + result.output));
            return result.output;
        };
        const auto write = [&](const QString &name, const QByteArray &contents) {
            QFile file(workspace + "/" + name);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                   file.write(contents) == contents.size();
        };
        git({"init", "-qb", "baseline"});
        git({"config", "user.name", "Orbite QA"});
        git({"config", "user.email", "orbite@example.test"});
        git({"config", "commit.gpgSign", "false"});
        git({"config", "rerere.enabled", "false"});
        QVERIFY(write("changed-on-one-side.txt", "original\n"));
        QVERIFY(write("ordinary-delete.txt", "tracked\n"));
        git({"add", "."});
        git({"commit", "-qm", "base"});
        git({"checkout", "-qb", "other"});
        QVERIFY(write("both-add.txt", "other version\n"));
        git({"add", "both-add.txt"});
        git({"rm", "-q", "changed-on-one-side.txt"});
        git({"commit", "-qm", "other edits"});
        git({"checkout", "-q", "baseline"});
        QVERIFY(write("both-add.txt", "baseline version\n"));
        QVERIFY(write("changed-on-one-side.txt", "baseline modified\n"));
        git({"add", "."});
        git({"commit", "-qm", "baseline edits"});
        git({"merge", "--no-edit", "other"}, 1);
        QVERIFY(write("ordinary-new.txt", "new\n"));
        QVERIFY(QFile::remove(workspace + "/ordinary-delete.txt"));
        const auto original = git({"status", "--porcelain=v1"});
        QVERIFY(original.contains("AA both-add.txt"));
        QVERIFY(original.contains("UD changed-on-one-side.txt"));
        QVERIFY(original.contains(" D ordinary-delete.txt"));
        QVERIFY(original.contains("?? ordinary-new.txt"));

        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"keep this draft", {}});
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        auto *files = window.findChild<QListWidget *>("changedFiles");
        QVERIFY(review && files);
        review->click();
        QTRY_COMPARE_WITH_TIMEOUT(files->count(), 4, 6000);
        QHash<QString, QString> labels;
        for (int i = 0; i < files->count(); ++i)
            labels.insert(files->item(i)->data(Qt::UserRole).toString(), files->item(i)->text());
        QCOMPARE(labels.value("both-add.txt"), "冲突  both-add.txt");
        QCOMPARE(labels.value("changed-on-one-side.txt"), "冲突  changed-on-one-side.txt");
        QCOMPARE(labels.value("ordinary-delete.txt"), "删除  ordinary-delete.txt");
        QCOMPARE(labels.value("ordinary-new.txt"), "新增  ordinary-new.txt");
        QCOMPARE(git({"status", "--porcelain=v1"}), original);
        QCOMPARE(controller.thread(id)->draft.text, "keep this draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void approvalSelectorOnlyAppearsForMultiplePendingRequests()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto capture = qEnvironmentVariable("ORBITE_APPROVAL_DETAIL_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        const auto workspace = root + "/approval fixture";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        Window window(controller);
        window.resize(850, 630);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *title = window.findChild<QLabel *>("singleApprovalTitle");
        auto *selector = window.findChild<QComboBox *>("pendingApprovalChoice");
        auto *body = window.findChild<QPlainTextEdit *>("permissionBody");
        auto *details = window.findChild<QPushButton *>("approvalDetailToggle");
        auto *allow = window.findChild<QPushButton *>("allowOnce");
        auto *reject = window.findChild<QPushButton *>("rejectApproval");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(title && selector && body && details && allow && reject && transcript);
        controller.setDraft(id, {"two synthetic approvals", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(selector->isVisible() && selector->count() == 2, 6000);
        QTRY_VERIFY(transcript->toPlainText().contains("等待你的审批…"));
        QVERIFY(!transcript->toPlainText().contains("Antigravity 正在处理…"));
        QVERIFY(!title->isVisible() && reject->isEnabled() && !allow->isEnabled());
        const int first = selector->findText("alpha fixture request");
        const int second = selector->findText("beta fixture request");
        QVERIFY(first >= 0 && second >= 0);
        selector->setCurrentIndex(first);
        QTRY_VERIFY(!details->isVisible());
        selector->setCurrentIndex(second);
        QVERIFY(body->toPlainText().contains("beta details"));
        QVERIFY(body->isReadOnly());
        QTRY_VERIFY(details->isVisible());
        QCOMPARE(body->height(), 90);
        details->setFocus();
        QTest::keyClick(details, Qt::Key_Space);
        QTRY_VERIFY(body->height() > 90 && body->height() <= 300);
        QCOMPARE(details->text(), QString("收起详情"));
        QCOMPARE(selector->currentIndex(), second);
        QCOMPARE(selector->count(), 2);
        QVERIFY(!allow->isEnabled() && reject->isEnabled());
        if (!capture.isEmpty()) {
            const auto *flip = window.findChild<QWidget *>("pageFlip");
            QTRY_VERIFY_WITH_TIMEOUT(!flip || !flip->isVisible(), 1200);
            QTest::qWait(40);
            QVERIFY(details->isVisible());
            QVERIFY(window.grab().save(capture));
        }
        QTest::keyClick(details, Qt::Key_Space);
        QTRY_COMPARE(body->height(), 90);
        details->click();
        QTRY_VERIFY(body->height() > 90);
        selector->setCurrentIndex(first);
        QTRY_VERIFY(!details->isVisible());
        QCOMPARE(body->height(), 90);
        selector->setCurrentIndex(second);
        QTRY_VERIFY(details->isVisible());
        QCOMPARE(details->text(), QString("展开详情"));
        QCOMPARE(body->height(), 90);
        reject->click();
        QTRY_VERIFY(title->isVisible() && !selector->isVisible());
        QCOMPARE(title->text(), "alpha fixture request");
        QVERIFY(body->toPlainText().contains("alpha details"));
        QVERIFY(transcript->toPlainText().contains("等待你的审批…"));
        reject->click();
        QTRY_VERIFY(transcript->toPlainText().contains("Antigravity 正在处理…"));
        QVERIFY(!transcript->toPlainText().contains("等待你的审批…"));
        QCOMPARE(controller.runtime(id).phase, Phase::Running);
        QVERIFY(!transcript->toPlainText().contains("decline-beta"));
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QTRY_VERIFY(transcript->toPlainText().contains("decline-beta"));
        QVERIFY(transcript->toPlainText().contains("decline-alpha"));
        QVERIFY(!title->isVisible() && !selector->isVisible());
        QVERIFY(controller.thread(id)->draft.empty());
    }

    void navigatesRealGitHunksWithoutEditingThePatchOrDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Hunk QA";
        QVERIFY(QDir().mkdir(workspace));
        const auto git = [&](const QStringList &args) {
            const auto result = runCommand(findTool("git"), args, workspace, 10000, 1024 * 1024);
            if (result.code)
                throw Failure(QString::fromUtf8(result.error));
        };
        const auto change = [&](bool edited) {
            QFile file(workspace + "/LINES.txt");
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            for (int i = 0; i < 60; ++i)
                file.write((edited && (i == 4 || i == 48)) ?
                    "replacement " + QByteArray::number(i) + "\n" :
                    "line " + QByteArray::number(i) + "\n");
            return file.flush();
        };
        git({"init", "-q"});
        QVERIFY(change(false));
        const auto writeBytes = [&](const QString &name, const QByteArray &contents) {
            QFile file(workspace + "/" + name);
            return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                   file.write(contents) == contents.size();
        };
        QVERIFY(writeBytes("Z-DELETED.txt", "first\nobsolete\nlast\n"));
        QVERIFY(writeBytes("Z-OPAQUE.bin", QByteArray("one\0", 4)));
        git({"add", "."});
        git({"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test", "commit", "-qm", "base"});
        QVERIFY(change(true));
        QVERIFY(writeBytes("Z-DELETED.txt", "first\nlast\n"));
        QVERIFY(writeBytes("Z-OPAQUE.bin", QByteArray("two\0", 4)));
        const auto longBranch = QString("review/") + QString("navigation-").repeated(12) + "final";
        git({"checkout", "-qb", longBranch});
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *composer = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        auto *patch = window.findChild<QPlainTextEdit *>("gitPatch");
        auto *counter = window.findChild<QLabel *>("hunkCounter");
        auto *previous = window.findChild<QPushButton *>("previousHunk");
        auto *next = window.findChild<QPushButton *>("nextHunk");
        auto *reference = window.findChild<QPushButton *>("insertReviewReference");
        auto *files = window.findChild<QListWidget *>("changedFiles");
        QVERIFY(composer && review && patch && counter && previous && next && reference && files);
        composer->setPlainText("keep this draft");
        review->click();
        QTRY_VERIFY_WITH_TIMEOUT(counter->isVisible() && counter->text() == "共 2 个差异块", 6000);
        QCOMPARE(counter->accessibleName(), "共 2 个差异块");
        QCOMPARE(patch->accessibleName(), "Git 工作区差异");
        QCOMPARE(files->accessibleName(), "Git 工作区变更文件");
        const auto *summary = window.findChild<QLabel *>("reviewSummary");
        QVERIFY(summary && summary->isVisible());
        QCOMPARE(summary->text(), longBranch + "  ·  3 个变更");
        QCOMPARE(summary->toolTip(), summary->text());
        QVERIFY(summary->fontMetrics().horizontalAdvance(summary->text()) > summary->width());
        QVERIFY(summary->height() < 2 * summary->fontMetrics().height());
        const auto originalPatch = patch->toPlainText();
        QVERIFY(!previous->isEnabled() && next->isEnabled());
        next->click();
        QCOMPARE(counter->text(), "差异块 1 / 2");
        QCOMPARE(counter->accessibleName(), "第 1 个差异块，共 2 个");
        QVERIFY(patch->textCursor().block().text().startsWith("@@ -"));
        const int first = patch->textCursor().blockNumber();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(patch));
        QTest::keyClick(patch, Qt::Key_Down, Qt::AltModifier);
        QTRY_COMPARE(counter->text(), "差异块 2 / 2");
        QVERIFY(patch->textCursor().blockNumber() > first);
        QVERIFY(!next->isEnabled() && previous->isEnabled());
        QTest::keyClick(patch, Qt::Key_Up, Qt::AltModifier);
        QTRY_COMPARE(patch->textCursor().blockNumber(), first);
        QVERIFY(!previous->isEnabled());
        QCOMPARE(patch->toPlainText(), originalPatch);
        QCOMPARE(controller.thread(id)->draft.text, "keep this draft");
        next->click();
        QCOMPARE(counter->text(), "差异块 2 / 2");
        reference->click();
        QCOMPARE(composer->toPlainText(), "keep this draft\n请查看“LINES.txt:49”：");
        QCOMPARE(patch->toPlainText(), originalPatch);

        // Context lines do have new-file coordinates; deletions and binary metadata do not.
        auto context = patch->textCursor();
        QVERIFY(context.movePosition(QTextCursor::NextBlock));
        QVERIFY(context.block().text().startsWith(' '));
        patch->setTextCursor(context);
        const int contextBlock = context.blockNumber();
        reference->click();
        QVERIFY(composer->toPlainText().endsWith("请查看“LINES.txt:46”："));

        const auto selectPath = [&](const QString &path) {
            for (int i = 0; i < files->count(); ++i) {
                if (files->item(i)->data(Qt::UserRole).toString() == path) {
                    files->setCurrentRow(i);
                    return true;
                }
            }
            return false;
        };
        auto *refreshReview = window.findChild<QPushButton *>("refreshReview");
        QVERIFY(refreshReview && reference->isEnabled());
        const auto unchanged = composer->toPlainText();
        refreshReview->click();
        QVERIFY(!reference->isEnabled());
        reference->click();
        QCOMPARE(composer->toPlainText(), unchanged);
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled(), 5000);
        QCOMPARE(patch->toPlainText(), originalPatch);
        QCOMPARE(patch->textCursor().blockNumber(), contextBlock);

        QVERIFY(selectPath("Z-DELETED.txt"));
        QVERIFY(!reference->isEnabled());
        reference->click();
        QCOMPARE(composer->toPlainText(), unchanged);
        QTRY_VERIFY_WITH_TIMEOUT(patch->toPlainText().contains("-obsolete") && reference->isEnabled(), 5000);
        next->click();
        QVERIFY(patch->textCursor().block().text().startsWith("@@ -"));
        reference->click();
        QVERIFY(composer->toPlainText().endsWith("请查看“Z-DELETED.txt”："));

        QVERIFY(selectPath("Z-OPAQUE.bin"));
        QVERIFY(!reference->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(patch->toPlainText().contains("Z-OPAQUE.bin") && reference->isEnabled(), 5000);
        QVERIFY(!next->isVisible());
        reference->click();
        QVERIFY(composer->toPlainText().endsWith("请查看“Z-OPAQUE.bin”："));

        QVERIFY(selectPath("LINES.txt"));
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled() && patch->toPlainText() == originalPatch, 6000);
        QCOMPARE(patch->textCursor().blockNumber(), contextBlock);
        QCOMPARE(counter->text(), "差异块 2 / 2");
        auto *filter = window.findChild<QLineEdit *>("workspaceFilter");
        QVERIFY(filter);
        filter->setText("does-not-exist.fixture");
        QTRY_VERIFY(patch->toPlainText().isEmpty());
        filter->setText("LINES");
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled() && patch->toPlainText() == originalPatch, 6000);
        QCOMPARE(patch->textCursor().blockNumber(), contextBlock);

        // Filtered keyboard review skips hidden rows and does not edit or send the draft.
        filter->setText("Z-");
        auto *matches = window.findChild<QLabel *>("workspaceReviewMatches");
        QVERIFY(matches && matches->isVisible());
        QCOMPARE(matches->text(), "2 / 3");
        filter->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(filter));
        const auto currentFile = [&] { return files->currentItem() ?
            files->currentItem()->data(Qt::UserRole).toString() : QString(); };
        QCOMPARE(currentFile(), "Z-DELETED.txt");
        const auto draftBeforeKeys = composer->toPlainText();
        QTest::keyClick(filter, Qt::Key_Down);
        QCOMPARE(currentFile(), "Z-OPAQUE.bin");
        QTest::keyClick(filter, Qt::Key_Down);
        QCOMPARE(currentFile(), "Z-OPAQUE.bin");
        QTest::keyClick(filter, Qt::Key_Up);
        QCOMPARE(currentFile(), "Z-DELETED.txt");
        QTest::keyClick(filter, Qt::Key_Up);
        QCOMPARE(currentFile(), "Z-DELETED.txt");
        QTest::keyClick(filter, Qt::Key_Return);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(patch));
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled() && patch->toPlainText().contains("-obsolete"), 6000);
        QCOMPARE(composer->toPlainText(), draftBeforeKeys);
        QCOMPARE(controller.thread(id)->draft.text, draftBeforeKeys);

        // A fresh diff of the same path must not inherit stale coordinates.
        filter->clear();
        QVERIFY(selectPath("Z-DELETED.txt"));
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled() && patch->toPlainText().contains("-obsolete"), 6000);
        QFile updated(workspace + "/LINES.txt");
        QVERIFY(updated.open(QIODevice::Append));
        QCOMPARE(updated.write("a new line after reviewing\n"), qint64(27));
        updated.close();
        QVERIFY(selectPath("LINES.txt"));
        QTRY_VERIFY_WITH_TIMEOUT(reference->isEnabled() &&
                                 patch->toPlainText().contains("+a new line after reviewing"), 6000);
        QCOMPARE(patch->textCursor().blockNumber(), 0);
        QCOMPARE(controller.thread(id)->draft.text, composer->toPlainText());
        QVERIFY(controller.thread(id)->messages.isEmpty());

        // A removed or moved project must not leave stale paths that look reviewable.
        filter->setText("LINES");
        QVERIFY(matches->isVisible());
        const auto beforeMove = composer->toPlainText();
        QVERIFY(QDir(root).rename("Hunk QA", "Hunk QA moved"));
        refreshReview->click();
        QCOMPARE(files->count(), 0);
        QVERIFY(patch->toPlainText().isEmpty() && !reference->isEnabled() && !matches->isVisible());
        QCOMPARE(summary->text(), "项目目录不可用，请重新选择。");
        const auto unavailableHint = patch->placeholderText();
        QVERIFY(unavailableHint.contains("无法查看差异"));
        filter->setText("DELETED");
        QCOMPARE(patch->placeholderText(), unavailableHint);
        QVERIFY(!matches->isVisible());
        filter->setText("LINES");
        QCOMPARE(patch->placeholderText(), unavailableHint);
        QCOMPARE(composer->toPlainText(), beforeMove);
        QCOMPARE(controller.thread(id)->draft.text, beforeMove);
        QVERIFY(QDir(root).rename("Hunk QA moved", "Hunk QA"));
        refreshReview->click();
        QTRY_VERIFY_WITH_TIMEOUT(matches->isVisible() && reference->isEnabled() &&
                                 patch->toPlainText().contains("+a new line after reviewing"), 6000);
        QCOMPARE(filter->text(), "LINES");
        QCOMPARE(composer->toPlainText(), beforeMove);
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void queueAndDirectoryLockSurviveInterruption()
    {
        QTemporaryDir temp;
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Project";
        QVERIFY(QDir().mkdir(workspace));
        Profile profile(root + "/profile");
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Controller controller(profile, fixture);
        const auto project = controller.openProject(workspace);
        const auto first = controller.newThread(project);
        const auto second = controller.newThread(project);
        controller.setDraft(first, {"wait", {}});
        controller.send(first);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(first).phase, Phase::Running, 5000);
        controller.setDraft(second, {"第二个任务", {}});
        controller.send(second);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(second).status.contains("另一会话"), 5000);
        QCOMPARE(controller.thread(second)->draft.text, "第二个任务");

        controller.setDraft(first, {"下一次再发", {}});
        controller.queueDraft(first);
        QCOMPARE(controller.thread(first)->queued.text, "下一次再发");
        controller.stop(first);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(first).phase, Phase::Ready, 5000);
        QCOMPARE(controller.thread(first)->queued.text, "下一次再发");
        controller.send(second);
        QTRY_COMPARE_WITH_TIMEOUT(controller.thread(second)->messages.size(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(controller.thread(second)->messages.last().text.contains("完成"), 5000);
        // A streamed reply can arrive before the turn ends and unlocks the project.
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(second).phase, Phase::Ready, 5000);

        controller.setDraft(first, {"disconnect", {}});
        controller.send(first);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(first).status.contains("连接中断"), 5000);
        QCOMPARE(controller.thread(first)->messages.last().text, "部分结果");
        const auto saved = profile.threads().value(first);
        QVERIFY(saved.interrupted);
        QCOMPARE(saved.queued.text, "下一次再发");
    }

#ifdef Q_OS_WIN
    void connectsWithDefaultWindowsCliOutsidePath()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto localData = root + "/Local App Data";
        const auto userBin = localData + "/agy/bin";
        const auto pathBin = root + "/Path bin";
        const auto workspace = root + "/Project";
        QVERIFY(QDir().mkpath(userBin));
        QVERIFY(QDir().mkpath(pathBin));
        QVERIFY(QDir().mkpath(workspace));
        const auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture.exe";
        const auto cli = userBin + "/agy.exe";
        QVERIFY(QFile::copy(fixture, cli));

        const auto oldPath = qgetenv("PATH");
        const auto oldLocalAppData = qgetenv("LOCALAPPDATA");
        const auto restore = qScopeGuard([&] {
            if (oldPath.isNull())
                qunsetenv("PATH");
            else
                qputenv("PATH", oldPath);
            if (oldLocalAppData.isNull())
                qunsetenv("LOCALAPPDATA");
            else
                qputenv("LOCALAPPDATA", oldLocalAppData);
        });
        // Retain build Qt DLL resolution (needed by the synthetic fixture)
        // without inheriting any agy.exe from the runner.
        const auto executableDirectory = QCoreApplication::applicationDirPath();
        const auto qtBin = QDir(qEnvironmentVariable("QT_ROOT_DIR")).filePath("bin");
        const auto fixturePath = executableDirectory + QDir::listSeparator() + qtBin +
                                 QDir::listSeparator() + pathBin;
        QVERIFY(qputenv("PATH", QFile::encodeName(fixturePath)));
        QVERIFY(qputenv("LOCALAPPDATA", QFile::encodeName(localData)));

        Profile profile(root + "/profile");
        Controller controller(profile);
        QCOMPARE(controller.executable(), QFileInfo(cli).canonicalFilePath());
        controller.setSetting("agy", userBin + "/nonexistent.exe");
        QVERIFY(controller.executable().isEmpty());
        controller.setSetting("agy", {});

        const auto id = controller.newThread(controller.openProject(workspace));
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 10000);

        const auto onPath = pathBin + "/agy.exe";
        QVERIFY(QFile::copy(fixture, onPath));
        QCOMPARE(QFileInfo(controller.executable()).canonicalFilePath(), QFileInfo(onPath).canonicalFilePath());
    }
#endif

    void workbenchShowsUnfinishedStatesWithoutExposingDraftText()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"fixture", root});
        const auto add = [&](const QString &id, bool interrupted, bool queued, bool draft, bool pinned = false) {
            Thread thread;
            thread.id = id;
            thread.project = "fixture";
            thread.title = id;
            thread.interrupted = interrupted;
            thread.pinned = pinned;
            if (queued)
                thread.queued.text = "private queued fixture";
            if (draft)
                thread.draft.text = "private draft fixture";
            thread.updated = QDateTime::fromString("2001-01-02T12:00:00", Qt::ISODate)
                                 .addDays(interrupted ? -100 : 0);
            profile.save(thread);
        };
        add("Interrupted", true, true, true);
        add("Queued", false, true, true);
        add("Draft", false, false, true);
        add("Idle", false, false, false);
        add("Pinned", false, false, false, true);
        for (int i = 0; i < 4; ++i)
            add(QString("Idle %1").arg(i), false, false, false);

        Controller controller(profile);
        Workbench view(controller, nullptr);
        view.resize(600, 500);
        view.rebuild({});
        view.show();
        QApplication::setActiveWindow(&view);
        auto rows = view.findChildren<QPushButton *>("workbenchRecentRow");
        QCOMPARE(rows.size(), 7);
        const auto attention = view.findChildren<QPushButton *>("workbenchAttentionRow");
        QCOMPARE(attention.size(), 1);
        QCOMPARE(attention.first()->property("workbenchThreadId").toString(), QString("Interrupted"));
        auto *open = view.findChild<QPushButton *>("workbenchOpenProject");
        auto *pin = view.findChild<QPushButton *>("workbenchPinnedRow");
        QPushButton *project = nullptr;
        for (auto *candidate : view.findChildren<QPushButton *>()) {
            if (candidate->property("workbenchProjectId").toString() == "fixture")
                project = candidate;
        }
        QVERIFY(open && pin && project);
        const auto y = [&](QWidget *row) { return row->mapTo(&view, QPoint()).y(); };
        QTRY_VERIFY(y(attention.first()) < y(pin) && y(pin) < y(project) && y(project) < y(rows.first()));
        const auto sections = view.findChildren<QLabel *>("sectionTitle");
        QVERIFY(std::any_of(sections.cbegin(), sections.cend(), [](const QLabel *title) {
            return title->isVisible() && title->text() == "需要处理 · 1";
        }));
        open->setFocus();
        QTest::keyClick(open, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(attention.first()));
        QTest::keyClick(attention.first(), Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(pin));
        QTest::keyClick(pin, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(project));
        rows.append(attention);
        const QHash<QString, QString> expected{
            {"Interrupted", "已中断"}, {"Queued", "队列已暂停"}, {"Draft", "有草稿"}, {"Idle", "1月2日"}
        };
        for (auto *row : rows) {
            const auto *title = row->findChild<QLabel *>("homeRecentName");
            const auto *state = row->findChild<QLabel *>("homeRecentState");
            QVERIFY(title && state);
            QCOMPARE(state->text(), expected.value(title->text(), "1月2日"));
            QVERIFY(row->accessibleName().startsWith(title->text()));
            QVERIFY(!row->toolTip().contains("private queued fixture"));
            QVERIFY(!row->toolTip().contains("private draft fixture"));
            if (expected.contains(title->text()) && title->text() != "Idle")
                QVERIFY(row->accessibleName().contains(state->text()));
        }
        QCOMPARE(profile.threads().value("Draft").draft.text, "private draft fixture");
        QCOMPARE(profile.threads().value("Queued").queued.text, "private queued fixture");
    }

    void workbenchKeepsOlderPinnedSessionsSeparateFromRecents()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto release = root + "/工作区甲/Orbite";
        const auto design = root + "/工作区乙/Orbite";
        QVERIFY(QDir().mkpath(release) && QDir().mkpath(design));
        Profile profile(root + "/profile");
        profile.save(Project{"release", release});
        profile.save(Project{"design", design});
        const auto add = [&](const QString &id, const QString &title, const QString &project,
                             int age, bool pinned = false, bool archived = false) {
            Thread thread;
            thread.id = id;
            thread.title = title;
            thread.project = project;
            thread.updated = QDateTime::fromString("2026-11-29T12:00:00Z", Qt::ISODate).addDays(-age);
            thread.pinned = pinned;
            thread.archived = archived;
            if (id == "other" || archived)
                thread.interrupted = true;
            if (id == "kept")
                thread.draft.text = "This draft is private";
            profile.save(thread);
        };
        add("kept", "跨平台发布验收", "release", 60, true);
        add("other", "整理工作台配色", "design", 40, true);
        add("archived", "已经归档的会话", "release", 65, true, true);
        const QStringList titles{"检查 Windows 安装包", "补 Linux 启动说明", "梳理预览边距", "检查附件错误反馈",
                                 "确认历史导入", "整理回归测试", "验证图片预览", "早期笔记", "旧草稿"};
        for (int i = 0; i < titles.size(); ++i)
            add(QString("recent-%1").arg(i), titles[i], "release", i);
        const auto capture = qEnvironmentVariable("ORBITE_WORKBENCH_PINNED_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Controller controller(profile);
        Workbench view(controller, nullptr);
        view.resize(760, 650);
        view.rebuild({});
        view.show();
        QApplication::setActiveWindow(&view);
        const auto rowFor = [&](const QString &kind, const QString &id) -> QPushButton * {
            for (auto *row : view.findChildren<QPushButton *>(kind)) {
                if (row->property("workbenchThreadId").toString() == id)
                    return row;
            }
            return nullptr;
        };
        QCOMPARE(view.findChildren<QPushButton *>("workbenchPinnedRow").size(), 2);
        QCOMPARE(view.findChildren<QPushButton *>("workbenchRecentRow").size(), 7);
        QVERIFY(!rowFor("workbenchRecentRow", "kept"));
        QVERIFY(!rowFor("workbenchPinnedRow", "archived"));
        QVERIFY(view.findChildren<QPushButton *>("workbenchAttentionRow").isEmpty());
        QVERIFY(rowFor("workbenchPinnedRow", "other")->accessibleName().contains("已中断"));
        auto *pin = rowFor("workbenchPinnedRow", "kept");
        QVERIFY(pin && rowFor("workbenchPinnedRow", "other"));
        QVERIFY(pin->accessibleName().contains("有草稿"));
        QVERIFY(!pin->toolTip().contains("This draft is private"));
        const auto *otherPin = rowFor("workbenchPinnedRow", "other");
        const auto *firstContext = pin->findChild<QLabel *>("homeRecentProject");
        const auto *secondContext = otherPin->findChild<QLabel *>("homeRecentProject");
        const auto *time = pin->findChild<QLabel *>("homeRecentTime");
        const auto *title = pin->findChild<QLabel *>("homeRecentName");
        QVERIFY(firstContext && secondContext && time && title);
        QCOMPARE(firstContext->text(), QString("工作区甲/Orbite"));
        QCOMPARE(secondContext->text(), QString("工作区乙/Orbite"));
        QVERIFY(pin->accessibleDescription().contains(release));
        QVERIFY(otherPin->accessibleDescription().contains(design));
        view.resize(490, 650);
        QTRY_VERIFY(title->geometry().bottom() < firstContext->geometry().top());
        QTRY_VERIFY(firstContext->geometry().right() < time->geometry().left());
        QVERIFY(time->geometry().right() < pin->width());
        view.resize(760, 650);
        QApplication::processEvents();
        if (!capture.isEmpty())
            QVERIFY(view.grab().save(capture));
        auto *open = view.findChild<QPushButton *>("workbenchOpenProject");
        QVERIFY(open);
        open->setFocus();
        QTest::keyClick(open, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rowFor("workbenchPinnedRow", "other")));
        pin->setFocus();
        view.rebuild("release");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(view.findChildren<QPushButton *>("workbenchPinnedRow").size(), 1);
        QVERIFY(!rowFor("workbenchPinnedRow", "other"));
        pin = rowFor("workbenchPinnedRow", "kept");
        QVERIFY(pin);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(pin));
        QVERIFY(!pin->findChild<QLabel *>("homeRecentProject"));
        QVERIFY(pin->findChild<QLabel *>("homeRecentTime"));
        QSignalSpy selected(&view, &Workbench::threadSelected);
        QTest::keyClick(pin, Qt::Key_Space);
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected.first().first().toString(), QString("kept"));
        controller.setPinned("kept", false);
        view.rebuild("release");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(view.findChildren<QPushButton *>("workbenchPinnedRow").isEmpty());
        QCOMPARE(view.findChildren<QPushButton *>("workbenchRecentRow").size(), 7);
        QCOMPARE(profile.threads().value("kept").draft.text, "This draft is private");
    }

    void workbenchRevealsEarlierSessionsWithoutChangingScope()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir(root).mkdir("alpha") && QDir(root).mkdir("beta"));
        Profile profile(root + "/profile");
        profile.save(Project{"alpha", root + "/alpha"});
        profile.save(Project{"beta", root + "/beta"});
        const auto add = [&](const QString &id, const QString &project, int age, bool archived = false) {
            Thread thread;
            thread.id = id;
            thread.title = "重复的会话名称";
            thread.project = project;
            thread.updated = QDateTime::fromString("2026-11-29T12:00:00Z", Qt::ISODate).addDays(-age);
            thread.archived = archived;
            profile.save(thread);
        };
        for (int i = 0; i < 23; ++i)
            add(QString("earlier-%1").arg(i), "alpha", i);
        add("elsewhere", "beta", 25);
        add("archived", "alpha", 29, true);
        Controller controller(profile);
        Workbench view(controller, nullptr);
        view.resize(510, 510);
        view.rebuild("alpha");
        view.show();
        QApplication::setActiveWindow(&view);
        const auto rows = [&]() {
            QList<QPushButton *> visible;
            for (auto *row : view.findChildren<QPushButton *>("workbenchRecentRow")) {
                if (row->isVisibleTo(&view))
                    visible.append(row);
            }
            return visible;
        };
        const auto id = [](const QPushButton *row) { return row->property("workbenchThreadId").toString(); };
        auto *more = view.findChild<QPushButton *>("workbenchMoreRecent");
        auto *less = view.findChild<QPushButton *>("workbenchLessRecent");
        QVERIFY(more && more->isVisible());
        QVERIFY(less && !less->isVisible());
        QCOMPARE(more->text(), "显示更早的会话（还剩 16 个）");
        QCOMPARE(rows().size(), 7);
        auto *lastVisible = rows().last();
        QCOMPARE(id(lastVisible), "earlier-6");
        lastVisible->setFocus();
        QTest::keyClick(lastVisible, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(more));
        QSignalSpy selected(&view, &Workbench::threadSelected);
        QTest::keyClick(more, Qt::Key_Space);
        QTRY_COMPARE(rows().size(), 19);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rows()[7]));
        QCOMPARE(id(rows()[7]), "earlier-7");
        QCOMPARE(selected.size(), 0);
        QCOMPARE(more->text(), "显示更早的会话（还剩 4 个）");

        view.rebuild("alpha"); // The regular background refresh must not collapse the page.
        // A rebuild defers showing new row containers until processing layout events.
        QTRY_COMPARE(rows().size(), 19);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rows()[7]));
        more->click();
        QTRY_COMPARE(rows().size(), 23);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rows()[19]));
        QVERIFY(!more->isVisible());
        QVERIFY(less->isVisible());
        QCOMPARE(less->text(), "只看最近 7 个");
        QCOMPARE(id(rows().last()), "earlier-22");
        QCOMPARE(selected.size(), 0);
        QTest::keyClick(rows().last(), Qt::Key_Space);
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.first().first().toString(), "earlier-22");

        rows().last()->setFocus();
        QTest::keyClick(rows().last(), Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(less));
        QTest::keyClick(less, Qt::Key_Space);
        QTRY_COMPARE(rows().size(), 7);
        QVERIFY(!less->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(more));
        QCOMPARE(selected.size(), 1);
        QCOMPARE(id(rows().last()), "earlier-6");
        QCOMPARE(more->text(), "显示更早的会话（还剩 16 个）");
        more->click();
        QTRY_COMPARE(rows().size(), 19);
        QVERIFY(less->isVisible());

        view.rebuild("beta");
        QTRY_COMPARE(rows().size(), 1);
        QCOMPARE(id(rows().first()), "elsewhere");
        QVERIFY(!more->isVisible() && !less->isVisible());
        view.rebuild("alpha");
        QTRY_COMPARE(rows().size(), 7);
        QCOMPARE(more->text(), "显示更早的会话（还剩 16 个）");
    }

    void projectWorkbenchCreatesAnEmptySessionInTheSelectedFolder()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto one = root + "/测试甲/Orbite";
        const auto two = root + "/测试乙/Orbite";
        QVERIFY(QDir().mkpath(one) && QDir().mkpath(two));
        Profile profile(root + "/profile");
        profile.save(Project{"one", one});
        profile.save(Project{"two", two});
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        const auto preview = qEnvironmentVariable("ORBITE_PROJECT_WORKBENCH_SCREENSHOT");
        if (!preview.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(850, 630);
        window.show();
        QApplication::setActiveWindow(&window);
        auto *workbench = window.findChild<Workbench *>();
        QVERIFY(workbench);
        auto *heading = workbench->findChild<QLabel *>("homeTitle");
        auto *path = workbench->findChild<QLabel *>("workbenchProjectPath");
        auto *primary = workbench->findChild<QPushButton *>("workbenchOpenProject");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        auto *empty = workbench->findChild<QLabel *>("workbenchEmptyProject");
        auto *hint = workbench->findChild<QLabel *>("workbenchEmptyProjectHint");
        QVERIFY(heading && path && primary && home && empty && hint);
        QVERIFY(!empty->isVisible() && !hint->isVisible());
        QCOMPARE(primary->text(), "打开项目");
        QVERIFY(!path->isVisible());
        auto *nav = window.findChild<QTreeWidget *>("navigation");
        QVERIFY(nav);
        QTRY_COMPARE(nav->topLevelItemCount(), 2);
        for (int i = 0; i < nav->topLevelItemCount(); ++i) {
            auto *row = nav->topLevelItem(i);
            const auto id = row->data(0, Qt::UserRole).toString();
            QVERIFY(id == "one" || id == "two");
            QCOMPARE(row->text(0), id == "one" ? "测试甲 · Orbite" : "测试乙 · Orbite");
            QVERIFY(row->toolTip(0).contains(QDir::toNativeSeparators(id == "one" ? one : two).toHtmlEscaped()));
        }
        const auto projectButton = [&](const QString &id) -> QPushButton * {
            for (auto *button : workbench->findChildren<QPushButton *>()) {
                if (button->isVisible() && button->property("workbenchProjectId").toString() == id)
                    return button;
            }
            return nullptr;
        };
        auto *target = projectButton("two");
        QVERIFY(target);
        target->click();
        QTRY_VERIFY(path->isVisible() && empty->isVisible() && empty->width() > 0);
        QCOMPARE(empty->text(), "此项目还没有会话。");
        QCOMPARE(heading->text(), "Orbite");
        QCOMPARE(path->accessibleName(), two);
        QVERIFY(path->toolTip().contains(QDir::toNativeSeparators(two).toHtmlEscaped()));
        QVERIFY(hint->isVisible() && hint->wordWrap() && hint->text().contains("不会连接"));
        QCOMPARE(primary->text(), "新建会话");
        QVERIFY(window.currentId().isEmpty());
        QVERIFY(controller.threads().isEmpty());
        if (!preview.isEmpty())
            QVERIFY(window.grab().save(preview));
        primary->setFocus();
        QTest::keyClick(primary, Qt::Key_Space);
        QTRY_VERIFY(!window.currentId().isEmpty());
        const auto *session = controller.thread(window.currentId());
        QVERIFY(session);
        QCOMPARE(session->project, "two");
        QVERIFY(session->messages.isEmpty());
        QVERIFY(!controller.runtime(session->id).client);
        QCOMPARE(controller.threads().size(), 1);
        home->click();
        QTRY_VERIFY(workbench->isVisible() && !path->isVisible());
        QVERIFY(path->toolTip().isEmpty() && !hint->isVisible());
        QCOMPARE(primary->text(), "打开项目");
        QCOMPARE(heading->text(), "工作台");
    }

    void migratedSessionCanConfirmOnlyItsOriginalDirectoryWithoutConnecting()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto original = root + "/旧项目";
        const auto moved = root + "/另一个目录";
        QVERIFY(QDir().mkdir(moved));
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        const auto thread = [&](const QString &id) {
            return QJsonObject{{"id", id}, {"folder", original}, {"title", "已导入的会话"},
                               {"remote", "fixture-remote"}, {"messages", QJsonArray{
                                    QJsonObject{{"role", "assistant"}, {"text", "old fixture transcript"}}}}};
        };
        const QJsonObject legacy{{"projects", QJsonArray{QJsonObject{{"path", original}}}},
                                 {"threads", QJsonArray{thread("legacy-1"), thread("legacy-2")}}};
        QCOMPARE(controller.importLegacy(QJsonDocument(legacy).toJson()), 2);
        const auto project = controller.thread("legacy-1")->project;
        const auto flag = "unconfirmedProject/" + project;
        const auto newProject = controller.openProject(moved);
        QVERIFY(newProject != project);
        QCOMPARE(controller.setting(flag), "yes");
        QCOMPARE(controller.projects().value(project).root, original);
        Window window(controller);
        window.resize(950, 660);
        window.show();
        auto *nav = window.findChild<QTreeWidget *>("navigation");
        auto *confirm = window.findChild<QPushButton *>("connectionSettings");
        auto *connect = window.findChild<QPushButton *>("connectAntigravity");
        auto *notice = window.findChild<QLabel *>("connectionNotice");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(nav && confirm && connect && notice && send && transcript);
        QTreeWidgetItem *row = nullptr;
        for (QTreeWidgetItemIterator it(nav); *it; ++it)
            if ((*it)->data(0, Qt::UserRole + 1).toString() == "legacy-1")
                row = *it;
        QVERIFY(row);
        nav->setCurrentItem(row);
        QCOMPARE(window.currentId(), "legacy-1");
        QTRY_VERIFY(transcript->toPlainText().contains("old fixture transcript"));
        controller.setDraft("legacy-1", {"keep this draft", {}});
        connect->click();
        controller.connectThread("legacy-2");
        QCOMPARE(controller.runtime("legacy-1").recovery, ConnectionRecovery::ImportedProject);
        QCOMPARE(controller.runtime("legacy-2").recovery, ConnectionRecovery::ImportedProject);
        QVERIFY(confirm->isVisible() && notice->isVisible());
        QCOMPARE(confirm->text(), "确认原目录");
        QVERIFY(notice->text().contains(QDir::toNativeSeparators(original)));
        QVERIFY(!send->isEnabled());
        confirm->click();
        QCOMPARE(controller.setting(flag), "yes");
        QVERIFY(window.statusBar()->currentMessage().contains("原项目目录仍不可用"));
        QVERIFY(!controller.runtime("legacy-1").client);
        QVERIFY(QDir().mkdir(original));
        confirm->click();
        QVERIFY(controller.setting(flag).isEmpty());
        QCOMPARE(controller.runtime("legacy-1").phase, Phase::Offline);
        QCOMPARE(controller.runtime("legacy-1").recovery, ConnectionRecovery::None);
        QCOMPARE(controller.runtime("legacy-2").recovery, ConnectionRecovery::None);
        QVERIFY(!controller.runtime("legacy-1").client && !controller.runtime("legacy-2").client);
        QVERIFY(!confirm->isVisible() && !notice->isVisible() && connect->isVisible());
        QCOMPARE(controller.thread("legacy-1")->project, project);
        QCOMPARE(controller.thread("legacy-1")->remote, "fixture-remote");
        QCOMPARE(controller.thread("legacy-1")->draft.text, "keep this draft");
        QCOMPARE(controller.thread("legacy-1")->messages.size(), 1);
        QCOMPARE(controller.projects().value(project).root, original);
        QCOMPARE(controller.openProject(original), project);
        QCOMPARE(controller.projects().size(), 2);
    }

    void workbenchShowsLoginForTheCorrectSessionAndClearsItOnReady()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/auth";
        QVERIFY(QDir().mkdir(workspace));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        profile.save(Project{"auth-project", workspace});
        for (const QString id : {"login", "other"}) {
            Thread draft;
            draft.id = id;
            draft.project = "auth-project";
            draft.title = "检查导出流程";
            draft.draft.text = id + " private draft";
            draft.updated = QDateTime::fromString("2001-01-02T12:00:00", Qt::ISODate);
            profile.save(draft);
        }
        Controller controller(profile, fixture);
        applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(850, 630);
        window.show();
        QApplication::setActiveWindow(&window);
        const auto row = [&](const QString &id) -> QPushButton * {
            for (const auto *kind : {"workbenchAttentionRow", "workbenchRecentRow"}) {
                for (auto *button : window.findChildren<QPushButton *>(kind)) {
                    if (button->isVisible() && button->property("workbenchThreadId").toString() == id)
                        return button;
                }
            }
            return nullptr;
        };
        const auto textFor = [&](const QString &id) -> QString {
            const auto *button = row(id);
            const auto *state = button ? button->findChild<QLabel *>("homeRecentState") : nullptr;
            return state ? state->text() : QString();
        };
        QTRY_COMPARE(textFor("login"), "有草稿");
        QTRY_COMPARE(textFor("other"), "有草稿");
        const auto preview = qEnvironmentVariable("ORBITE_WORKBENCH_TRIAGE_SCREENSHOT");
        if (!preview.isEmpty()) {
            QCOMPARE(window.size(), QSize(850, 630));
            const QFileInfo info(preview);
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + "-before.png")));
        }
        QVERIFY(row("login"));
        row("login")->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(row("login")));
        controller.connectThread("login");
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime("login").phase, Phase::NeedAuth, 6000);
        QTRY_COMPARE(textFor("login"), "待登录");
        // The focused row is shown immediately on refresh; its unfocused
        // sibling can still be awaiting its deferred layout/show event.
        QTRY_COMPARE(textFor("other"), "有草稿");
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(row("login")));
        QCOMPARE(row("login")->objectName(), QString("workbenchAttentionRow"));
        QCOMPARE(row("other")->objectName(), QString("workbenchRecentRow"));
        QVERIFY(row("login")->accessibleName().contains("待登录"));
        QVERIFY(row("login")->accessibleDescription().contains("2001年1月2日 12:00"));
        QVERIFY(row("login")->toolTip().contains("2001年1月2日 12:00"));
        QVERIFY(!row("login")->toolTip().contains("login private draft"));
        if (!preview.isEmpty())
            QVERIFY(window.grab().save(preview));

        // The child fixture returns an immediate synthetic authentication response.
        controller.authenticate("login");
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime("login").phase, Phase::Ready, 6000);
        QTRY_COMPARE(textFor("login"), "有草稿");
        QCOMPARE(row("login")->objectName(), QString("workbenchRecentRow"));
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(row("login")));
        QTest::keyClick(row("login"), Qt::Key_Space);
        QCOMPARE(window.currentId(), "login");
        QCOMPARE(controller.thread("login")->draft.text, "login private draft");
        QCOMPARE(controller.thread("other")->draft.text, "other private draft");
        QVERIFY(controller.thread("login")->messages.isEmpty());
    }

    void remoteImportRollsBackTheBatchWhenTheSecondWriteFails()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/target";
        const auto elsewhere = root + "/elsewhere";
        QVERIFY(QDir().mkdir(workspace));
        QVERIFY(QDir().mkdir(elsewhere));
        Profile profile(root + "/profile");
        profile.save(Project{"target", workspace});
        profile.save(Project{"elsewhere", elsewhere});
        Thread existing;
        existing.id = "retained";
        existing.project = "target";
        existing.remote = "already";
        existing.draft.text = "keep the existing draft";
        profile.save(existing);
        Thread other;
        other.id = "elsewhere-draft";
        other.project = "elsewhere";
        other.draft.text = "leave the other project alone";
        profile.save(other);

        Controller controller(profile);
        const QString name = "import-failure-fixture-" + QUuid::createUuid().toString();
        const auto remove = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        const auto block = "CREATE TRIGGER test_remote_import BEFORE INSERT ON threads "
                           "WHEN NEW.project = 'target' AND "
                           "(SELECT count(*) FROM threads WHERE project = NEW.project) = 2 "
                           "BEGIN SELECT RAISE(FAIL, 'fixture rejects second new row'); END";
        QVERIFY2(sql.exec(block), qPrintable(sql.lastError().text()));

        const QList<RemoteThread> selected{
            {"already", workspace, "existing remote", {}},
            {"first", workspace, "first import", {}},
            {"foreign", elsewhere, "different project", {}},
            {"first", workspace, "duplicate", {}},
            {"second", workspace, "second import", {}},
        };
        QSignalSpy navigation(&controller, &Controller::navigationChanged);
        QString failure;
        try {
            controller.importRemote("target", selected);
        } catch (const Failure &error) {
            failure = error.text;
        }
        QVERIFY(failure.contains("fixture rejects second new row"));
        QCOMPARE(navigation.size(), 0);
        QCOMPARE(controller.threads().size(), 2);
        const auto afterFailure = profile.threads();
        QCOMPARE(afterFailure.size(), 2);
        QCOMPARE(afterFailure.value(existing.id).draft.text, existing.draft.text);
        QCOMPARE(afterFailure.value(other.id).draft.text, other.draft.text);

        QVERIFY2(sql.exec("DROP TRIGGER test_remote_import"), qPrintable(sql.lastError().text()));
        QCOMPARE(controller.importRemote("target", selected), 2);
        QCOMPARE(navigation.size(), 1);
        QCOMPARE(controller.threads().size(), 4);
        const auto persisted = profile.threads();
        QCOMPARE(persisted.size(), 4);
        QSet<QString> newRemoteIds;
        for (const auto &thread : persisted) {
            if (thread.id == existing.id || thread.id == other.id)
                continue;
            QCOMPARE(thread.project, QString("target"));
            QVERIFY(thread.draft.empty() && thread.messages.isEmpty());
            QVERIFY(!newRemoteIds.contains(thread.remote));
            newRemoteIds.insert(thread.remote);
            QCOMPARE(controller.runtime(thread.id).phase, Phase::Offline);
        }
        QCOMPARE(newRemoteIds, (QSet<QString>{"first", "second"}));
        QCOMPARE(persisted.value(existing.id).draft.text, existing.draft.text);
        QCOMPARE(persisted.value(other.id).draft.text, other.draft.text);
        QCOMPARE(controller.importRemote("target", selected), 0);
        QCOMPARE(navigation.size(), 1);
    }

    void terminalHistoryLoginUsesTheConfiguredExecutableAndOriginalProject()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto a = root + "/first/history-terminal-login";
        const auto b = root + "/second/history-terminal-login";
        QVERIFY(QDir().mkpath(a) && QDir().mkpath(b));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
        auto program = root + "/Test CLI's path";
#ifdef Q_OS_WIN
        fixture += ".exe";
        program += ".exe";
#endif
        QVERIFY(QFile::copy(fixture, program));
        Profile profile(root + "/profile");
        profile.setSetting("reduceMotion", "true");
        profile.setSetting("agy", program);
        Controller controller(profile);
        QCOMPARE(QFileInfo(controller.executable()).canonicalFilePath(), QFileInfo(program).canonicalFilePath());
        QStringList copied;
        Window window(controller, [&](const QString &text) { copied << text; });
        window.show();
        window.openPath(a);
        const auto idA = window.currentId();
        auto *load = window.findChild<QAction *>("importAntigravitySessions");
        QVERIFY(load);
        QSignalSpy listed(&controller, &Controller::remoteSessions);
        const auto expect =
#ifdef Q_OS_WIN
            QString("& '%1\\Test CLI''s path.exe' acp --login").arg(QDir::toNativeSeparators(root));
#else
            QString("'%1/Test CLI'\\''s path' acp --login").arg(root);
#endif
        bool instructed = false;
        bool examined = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("terminalLoginDialog");
            if (dialog && dialog->isVisible()) {
                const auto rejectIfOpen = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
                auto *cmd = dialog->findChild<QPlainTextEdit *>("terminalLoginCommand");
                auto *copy = dialog->findChild<QPushButton *>("copyTerminalLogin");
                auto *retry = dialog->findChild<QPushButton *>("retryTerminalHistory");
                auto *path = dialog->findChild<QLabel *>("terminalLoginHistoryPath");
                QVERIFY(cmd && copy && retry && path && cmd->isReadOnly());
                QCOMPARE(path->text(), QDir::toNativeSeparators(a));
                QCOMPARE(cmd->toPlainText(), expect);
                copy->click();
                QCOMPARE(copied, QStringList{expect});
                QVERIFY(listed.isEmpty());
                QFile marker(a + "/fixture-signed-in");
                QVERIFY(marker.open(QIODevice::WriteOnly));
                marker.close();
                instructed = true;
                retry->click();
                return;
            }
            auto *picker = window.findChild<QDialog *>("remoteImportDialog");
            if (!picker || !picker->isVisible())
                return;
            const auto rejectIfOpen = qScopeGuard([&] { if (picker->isVisible()) picker->reject(); });
            auto *path = picker->findChild<QLabel *>("remoteImportPath");
            auto *list = picker->findChild<QListWidget *>("remoteImportSessions");
            QVERIFY(path && list);
            QCOMPARE(path->text(), QDir::toNativeSeparators(a));
            QVERIFY(list->selectedItems().isEmpty());
            QCOMPARE(list->count(), 2);
            examined = true;
        });
        poll.start(15);
        load->trigger();
        window.openPath(b);
        const auto idB = window.currentId();
        QVERIFY(idA != idB);
        controller.setDraft(idB, {"unsent in the other project", {}});
        QTRY_VERIFY_WITH_TIMEOUT(instructed && examined, 6500);
        QCOMPARE(window.currentId(), idB);
        QCOMPARE(controller.thread(idB)->draft.text, "unsent in the other project");
        QCOMPARE(controller.threads().size(), 2);
        QVERIFY(controller.thread(idA)->messages.isEmpty());
        QVERIFY(controller.thread(idB)->messages.isEmpty());
    }

    void remoteImportRemembersTheRequestingProjectAcrossNavigation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto a = root + "/first/import-history-request";
        const auto b = root + "/second/import-history-request";
        QVERIFY(QDir().mkpath(a));
        QVERIFY(QDir().mkpath(b));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        profile.setSetting("reduceMotion", "true");
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(a);
        const auto idA = window.currentId();
        QVERIFY(controller.thread(idA));
        const auto projectA = controller.thread(idA)->project;

        auto *importAction = window.findChild<QAction *>("importAntigravitySessions");
        QVERIFY(importAction);
        bool examined = false;
        auto *poll = new QTimer(&window);
        poll->setInterval(15);
        connect(poll, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("remoteImportDialog");
            if (!dialog || !dialog->isVisible())
                return;
            poll->stop();
            const auto rejectOnFailure = qScopeGuard([&] {
                if (dialog->isVisible())
                    dialog->reject();
            });
            auto *target = dialog->findChild<QLabel *>("remoteImportDestination");
            auto *pathLabel = dialog->findChild<QLabel *>("remoteImportPath");
            auto *list = dialog->findChild<QListWidget *>("remoteImportSessions");
            auto *confirm = dialog->findChild<QPushButton *>("remoteImportConfirm");
            QVERIFY(target && pathLabel && list && confirm);
            QVERIFY(target->text().contains("import-history-request"));
            QCOMPARE(pathLabel->text(), QDir::toNativeSeparators(a));
            QCOMPARE(pathLabel->toolTip(), pathLabel->text());
            QVERIFY(pathLabel->text() != QDir::toNativeSeparators(b));
            QCOMPARE(list->count(), 2);
            QVERIFY(list->selectedItems().isEmpty() && !confirm->isEnabled());
            list->item(0)->setSelected(true);
            QCOMPARE(confirm->text(), QString("导入 1 项"));
            list->item(1)->setSelected(true);
            QCOMPARE(confirm->text(), QString("导入 2 项"));
            list->clearSelection();
            QVERIFY(!confirm->isEnabled());
            QVERIFY(dialog->isVisible());
            list->item(1)->setSelected(true);
            QVERIFY(confirm->isEnabled());
            examined = true;
            confirm->click();
        });
        poll->start();
        importAction->trigger();
        window.openPath(b);
        const auto idB = window.currentId();
        QVERIFY(idA != idB);
        controller.setDraft(idB, {"unsent in the other project", {}});
        QTRY_VERIFY_WITH_TIMEOUT(examined, 6000);
        QCOMPARE(window.currentId(), idB);
        QCOMPARE(controller.thread(idB)->draft.text, QString("unsent in the other project"));
        QCOMPARE(controller.threads().size(), 3);

        QString imported;
        for (const auto &thread : controller.threads()) {
            if (thread.remote.isEmpty())
                continue;
            QCOMPARE(thread.project, projectA);
            QCOMPARE(thread.remote, QString("two"));
            QVERIFY(thread.messages.isEmpty() && thread.draft.empty());
            QCOMPARE(controller.runtime(thread.id).phase, Phase::Offline);
            imported = thread.id;
        }
        QVERIFY(!imported.isEmpty());
        QCOMPARE(profile.threads().value(imported).remote, QString("two"));
        QVERIFY(profile.threads().value(imported).messages.isEmpty());
    }

    void importedHistoryKeepsOmissionNoticeAndUnsentDraftAcrossRestart()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        const auto dbPath = root + "/profile";
        const QString id = "imported";
        const QString unsent = "Keep this unsent draft";
        {
            Profile profile(dbPath);
            profile.save(Project{"test", root});
            Thread thread;
            thread.id = id;
            thread.project = "test";
            thread.remote = "mixed-history";
            thread.draft.text = unsent;
            profile.save(thread);
            Controller controller(profile, fixture);
            controller.connectThread(id);
            QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
            QCOMPARE(controller.thread(id)->messages.size(), 3);
            QCOMPARE(controller.thread(id)->draft.text, unsent);
        }
        Profile profile(dbPath);
        Controller reopened(profile, fixture);
        const auto saved = reopened.thread(id);
        QVERIFY(saved);
        QCOMPARE(saved->draft.text, unsent);
        QCOMPARE(saved->messages.size(), 3);
        QCOMPARE(saved->messages.at(1).text, "前半段后半段");
        QCOMPARE(saved->messages.last().role, "system");
        QVERIFY(saved->messages.last().text.contains("非文本内容未导入"));
        reopened.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(reopened.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(reopened.thread(id)->messages.size(), 3);
        QCOMPARE(reopened.thread(id)->draft.text, unsent);
    }

    void workbenchFolderDropOpensProjectWithoutSending()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto folder = root + "/项目 空格";
        const auto otherFolder = root + "/other";
        const auto vanishing = root + "/vanishing";
        const auto note = root + "/note.txt";
        for (const auto &dir : {folder, otherFolder, vanishing})
            QVERIFY(QDir().mkdir(dir));
        QFile file(note);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();

        Profile profile(root + "/profile");
        profile.setSetting("reduceMotion", "true");
        Controller controller(profile);
        const auto capture = qEnvironmentVariable("ORBITE_WORKBENCH_OPENING_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(980, 690);
        window.show();
        auto *workbench = window.findChild<Workbench *>("workbench");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        QVERIFY(workbench && home);
        auto *hint = workbench->findChild<QLabel *>("workbenchDropHint");
        QVERIFY(hint && hint->isVisible());
        QVERIFY(hint->text().contains("文件夹"));
        auto *opening = workbench->findChild<QLabel *>("workbenchOpeningDescription");
        auto *heading = workbench->findChild<QLabel *>("homeTitle");
        auto *open = workbench->findChild<QPushButton *>("workbenchOpenProject");
        auto *scroll = workbench->findChild<QScrollArea *>("workbenchScroll");
        QVERIFY(opening && heading && open && scroll && open->isVisible());
        QVERIFY(opening->isVisible());
        QCOMPARE(heading->text(), QString("从项目开始"));
        for (auto *table : workbench->findChildren<QFrame *>("homeTable"))
            QVERIFY(!table->isVisible());
        for (const QSize &size : {QSize(1350, 820), QSize(780, 630)}) {
            window.resize(size);
            QCoreApplication::processEvents();
            QTRY_COMPARE(scroll->horizontalScrollBar()->maximum(), 0);
            const auto center = [&](const QWidget *widget) {
                return widget->mapTo(workbench, widget->rect().center());
            };
            QVERIFY(center(heading).y() < center(opening).y());
            QVERIFY(center(opening).y() < center(open).y());
            QVERIFY(hint->property("openingDrop").toBool());
            QVERIFY(center(open).y() < center(hint).y());
            QCOMPARE(open->mapTo(workbench, QPoint()).x(), hint->mapTo(workbench, QPoint()).x());
            QVERIFY(hint->width() > open->width());
            QVERIFY(scroll->viewport()->rect().contains(hint->mapTo(scroll->viewport(), hint->rect().bottomRight())));
            if (!capture.isEmpty()) {
                const QFileInfo info(capture);
                const auto path = size.width() == 780
                    ? info.dir().filePath(info.completeBaseName() + "-narrow.png") : capture;
                QVERIFY(window.grab().save(path));
            }
        }
        window.resize(980, 690);
        QSignalSpy accepted(workbench, &Workbench::projectFolderDropped);
        const QPoint pos(30, 30);
        const auto enterDropTarget = [&](const QMimeData &mime, Qt::DropActions actions, bool expected) {
            QDragEnterEvent enter(pos, actions, &mime, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(workbench, &enter);
            QCOMPARE(enter.isAccepted(), expected);
            QCOMPARE(hint->property("activeDrop").toBool(), expected);
            if (expected)
                QCOMPARE(enter.dropAction(), Qt::CopyAction);
        };

        QMimeData local;
        local.setUrls({QUrl::fromLocalFile(folder)});
        for (const QList<QUrl> &urls : {
                 QList<QUrl>{QUrl::fromLocalFile(note)},
                 QList<QUrl>{QUrl::fromLocalFile(folder), QUrl::fromLocalFile(otherFolder)},
                 QList<QUrl>{QUrl("https://example.test/project")},
                 QList<QUrl>{QUrl("file://example.test/share/project")},
                 QList<QUrl>{QUrl::fromLocalFile(QDir::rootPath())}}) {
            QMimeData rejected;
            rejected.setUrls(urls);
            enterDropTarget(rejected, Qt::CopyAction, false);
        }
#ifndef Q_OS_WIN
        const auto shortcut = root + "/shortcut";
        QVERIFY(QFile::link(folder, shortcut));
        QMimeData link;
        link.setUrls({QUrl::fromLocalFile(shortcut + "/")});
        enterDropTarget(link, Qt::CopyAction, false);
#endif
        enterDropTarget(local, Qt::MoveAction, false);
        QVERIFY(controller.projects().isEmpty());
        QVERIFY(controller.threads().isEmpty());
        QCOMPARE(accepted.size(), 0);

        QMimeData stale;
        stale.setUrls({QUrl::fromLocalFile(vanishing)});
        enterDropTarget(stale, Qt::CopyAction, true);
        QVERIFY(QDir().rmdir(vanishing));
        QDropEvent invalidDrop(pos, Qt::CopyAction, &stale, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(workbench, &invalidDrop);
        QVERIFY(!invalidDrop.isAccepted());
        QVERIFY(!hint->property("activeDrop").toBool());
        QVERIFY(controller.projects().isEmpty());
        QCOMPARE(accepted.size(), 0);

        const auto actions = Qt::CopyAction | Qt::MoveAction;
        enterDropTarget(local, actions, true);
        QDragLeaveEvent leave;
        QApplication::sendEvent(workbench, &leave);
        QVERIFY(!hint->property("activeDrop").toBool());
        QCOMPARE(accepted.size(), 0);
        const auto drop = [&] {
            enterDropTarget(local, actions, true);
            QDropEvent event(pos, actions, &local, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(workbench, &event);
            QVERIFY(event.isAccepted());
            QCOMPARE(event.dropAction(), Qt::CopyAction);
            QVERIFY(!hint->property("activeDrop").toBool());
        };
        drop();
        QCOMPARE(accepted.size(), 1);
        QCOMPARE(controller.projects().size(), 1);
        QCOMPARE(controller.threads().size(), 1);
        const auto id = window.currentId();
        const auto *thread = controller.thread(id);
        QVERIFY(thread && thread->messages.isEmpty() && thread->draft.empty());
        const auto registered = controller.projects().value(thread->project).root;
        QCOMPARE(registered, QFileInfo(folder).canonicalFilePath());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);

        controller.setDraft(id, {"unsent project notes", {}});
        home->click();
        QVERIFY(workbench->isVisible());
        QCOMPARE(heading->text(), QString("工作台"));
        QVERIFY(open->isVisible() && !opening->isVisible());
        QVERIFY(!hint->property("openingDrop").toBool());
        QCOMPARE(workbench->findChildren<QPushButton *>("workbenchOpenProject").size(), 1);
        drop();
        QCOMPARE(accepted.size(), 2);
        QCOMPARE(window.currentId(), id);
        QCOMPARE(controller.projects().size(), 1);
        QCOMPARE(controller.threads().size(), 1);
        QCOMPARE(controller.thread(id)->draft.text, "unsent project notes");
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo(folder).isDir());
    }

    void workbenchKeepsKeyboardTargetAcrossBackgroundNavigationUpdates()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/workspace";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        profile.save(Project{"fixture", workspace});
        Thread target;
        target.id = "keyboard-target";
        target.project = "fixture";
        target.title = "Same session title";
        target.draft.text = "untouched draft";
        target.updated = QDateTime::currentDateTime().addDays(-2);
        profile.save(target);
        Thread background = target;
        background.id = "background";
        background.draft.text = "activity wait";
        background.updated = target.updated.addDays(-1);
        profile.save(background);
        profile.setSetting("reduceMotion", "true");

        Controller controller(profile, fixture);
        Window window(controller);
        window.resize(1050, 720);
        window.show();
        QApplication::setActiveWindow(&window);
        auto *workbench = window.findChild<Workbench *>("workbench");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        QVERIFY(workbench && home && search);
        home->click();
        QVERIFY(window.currentId().isEmpty());
        const auto visibleRows = [&] {
            QList<QPushButton *> rows;
            for (auto *row : workbench->findChildren<QPushButton *>("workbenchRecentRow"))
                if (row->isVisible())
                    rows << row;
            return rows;
        };
        QTRY_COMPARE(visibleRows().size(), 2);
        auto rows = visibleRows();
        QVERIFY(rows[0]->mapTo(workbench, QPoint()).y() < rows[1]->mapTo(workbench, QPoint()).y());
        for (auto *row : rows) {
            const auto *title = row->findChild<QLabel *>("homeRecentName");
            QVERIFY(title);
            QCOMPARE(title->text(), target.title);
        }
        QCOMPARE(rows[0]->property("workbenchThreadId").toString(), target.id);
        rows[0]->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rows[0]));

        controller.send(background.id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(background.id).phase, Phase::Running, 6000);
        controller.stop(background.id);
        QTRY_COMPARE(controller.runtime(background.id).phase, Phase::Ready);
        QVERIFY(window.currentId().isEmpty());
        QTRY_COMPARE(visibleRows().size(), 2);
        rows = visibleRows();
        QCOMPARE(rows[0]->property("workbenchThreadId").toString(), background.id);
        QCOMPARE(rows[1]->property("workbenchThreadId").toString(), target.id);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(rows[1]));
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
        QTRY_COMPARE(window.currentId(), target.id);
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(editor);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        QCOMPARE(controller.thread(target.id)->draft.text, target.draft.text);
        QTest::keyClicks(QApplication::focusWidget(), " + edit");
        QCOMPARE(controller.thread(target.id)->draft.text, target.draft.text + " + edit");
        QVERIFY(controller.thread(target.id)->messages.isEmpty());
        QVERIFY(!controller.runtime(target.id).client);

        home->click();
        QTRY_COMPARE(visibleRows().size(), 2);
        auto *open = workbench->findChild<QPushButton *>("workbenchOpenProject");
        QVERIFY(open);
        auto *backgroundRow = visibleRows().first();
        QCOMPARE(backgroundRow->property("workbenchThreadId").toString(), background.id);
        backgroundRow->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(backgroundRow));
        controller.setArchived(background.id, true);
        QTRY_COMPARE(visibleRows().size(), 1);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(open));
        QVERIFY(window.currentId().isEmpty());

        search->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));
        controller.setArchived(background.id, false);
        QTRY_COMPARE(visibleRows().size(), 2);
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));
        QVERIFY(window.currentId().isEmpty());
    }

    void workbenchFlipPaintsBothDirectionsOnX11()
    {
        if (!qEnvironmentVariableIsSet("ORBITE_VERIFY_X11_FLIP"))
            QSKIP("Runs separately on an X11 test desktop.");
        QCOMPARE(QGuiApplication::platformName(), "xcb");

        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto historyProject = root + "/history";
        QVERIFY(QDir().mkdir(historyProject));
        Profile profile(root + "/profile");
        profile.save(Project{"history-project", historyProject});
        Thread history;
        history.id = "long-history";
        history.project = "history-project";
        history.draft.text = "draft in long session";
        const auto longReply = QString("Paragraph with **Markdown** and some illustrative text.\n\n").repeated(530);
        history.messages.append({"assistant", longReply + "History tail marker", {}, {}});
        profile.save(history);
        Controller controller(profile);
        applyTheme("light");
        Window window(controller);
        window.resize(1100, 720);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *flip = window.findChild<QWidget *>("pageFlip");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(flip && home && editor);
        FlipPaintProbe probe;
        flip->installEventFilter(&probe);

        probe.reset();
        window.openPath(root);
        probe.markDispatchReturned();
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty() && editor->isVisible());
        QVERIFY2(flip->isVisible(), "The forward flip did not start on the X11 test surface.");
        QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
        probe.report("forward");
        QVERIFY2(probe.paints.size() >= 2, "No intermediate frames were painted.");

        editor->setPlainText("unsent draft");
        probe.reset();
        QTest::mouseClick(home, Qt::LeftButton);
        probe.markDispatchReturned();
        QVERIFY(window.currentId().isEmpty());
        QVERIFY2(flip->isVisible(), "The reverse flip did not start on the X11 test surface.");
        QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
        probe.report("reverse");
        QVERIFY2(probe.paints.size() >= 2, "No intermediate frames were painted.");
        QCOMPARE(controller.thread(id)->draft.text, "unsent draft");

        auto *timeline = flip->findChild<QVariantAnimation *>("pageFlipTimeline");
        QVERIFY(timeline);
        const auto checkEdge = [&] {
            QVERIFY(flip->isVisible());
            QCOMPARE(timeline->state(), QAbstractAnimation::Running);
            timeline->pause();
            const int centerTime = timeline->duration() / 2;
            const auto bg = flip->palette().color(QPalette::Window);
            for (const int offset : {-1, 0, 1}) {
                timeline->setCurrentTime(centerTime + offset);
                QImage frame(flip->size(), QImage::Format_RGB32);
                flip->render(&frame);
                const int x = frame.width() / 2, y = frame.height() / 2;
                QCOMPARE(frame.pixelColor(8, y), bg);
                QCOMPARE(frame.pixelColor(frame.width() - 9, y), bg);
                QVERIFY2(frame.pixelColor(x, y) != bg, "The rotating edge disappeared.");
                if (!offset) {
                    QCOMPARE(frame.pixelColor(x - 2, y), bg);
                    QCOMPARE(frame.pixelColor(x + 1, y), bg);
                }
            }
            timeline->resume();
            QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
        };
        window.openPath(root);
        checkEdge();
        if (QTest::currentTestFailed())
            return;
        QTest::mouseClick(home, Qt::LeftButton);
        checkEdge();
        if (QTest::currentTestFailed())
            return;

        window.openPath(root);
        QVERIFY(flip->isVisible());
        editor->setFocus();
        editor->moveCursor(QTextCursor::End);
        QTest::keyClick(editor, Qt::Key_X);
        QVERIFY(!flip->isVisible());
        QCOMPARE(controller.thread(id)->draft.text, "unsent draftx");

        QTest::mouseClick(home, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
        probe.reset();
        window.openPath(historyProject);
        QCOMPARE(window.currentId(), history.id);
        QVERIFY(editor->isVisible());
        QVERIFY(!flip->isVisible());
        auto *view = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(view && view->isVisible());
        QVERIFY(!view->toPlainText().contains("History tail marker"));
        QTRY_VERIFY(view->toPlainText().contains("History tail marker"));
        QVERIFY(probe.paints.isEmpty());
        QCOMPARE(editor->toPlainText(), history.draft.text);
        QCOMPARE(controller.thread(id)->draft.text, "unsent draftx");
    }

    void workbenchFlipMeasuresHiDpiAndSidebarBudgetOnX11()
    {
        if (!qEnvironmentVariableIsSet("ORBITE_VERIFY_X11_HIDPI_FLIP"))
            QSKIP("Runs separately on a 2x X11 test desktop.");
        QCOMPARE(QGuiApplication::platformName(), "xcb");

        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        applyTheme("light");
        Window window(controller);
        window.resize(900, 650);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QApplication::setActiveWindow(&window);

        auto *flip = window.findChild<QWidget *>("pageFlip");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *rail = window.findChild<QWidget *>("rail");
        auto *sidebar = window.findChild<QAction *>("showProjectSidebar");
        auto *split = qobject_cast<QSplitter *>(window.centralWidget());
        QVERIFY(flip && home && editor && rail && sidebar && split);
        auto *surface = flip->parentWidget();
        QVERIFY(surface);
        QCOMPARE(surface->devicePixelRatioF(), 2.0);
        const auto area = [surface] {
            const auto dpr = surface->devicePixelRatioF();
            return qint64(qRound(surface->width() * dpr)) * qRound(surface->height() * dpr);
        };
        const auto measure = [&](const char *label) {
            qInfo() << "Qt HiDPI flip surface" << label << surface->size()
                    << "DPR" << surface->devicePixelRatioF() << "backing pixels" << area()
                    << "sidebar visible" << rail->isVisible();
        };
        const qint64 pixelLimit = 5000000;
        FlipPaintProbe probe;
        flip->installEventFilter(&probe);
        QString id;
        const QString draft = "unsent at 2x";
        const auto roundtrip = [&](const char *label, bool requireFlip, bool requireImmediate) {
            measure(label);
            probe.reset();
            window.openPath(root);
            probe.markDispatchReturned();
            QVERIFY(!window.currentId().isEmpty());
            const bool first = id.isEmpty();
            if (first)
                id = window.currentId();
            QCOMPARE(window.currentId(), id);
            QVERIFY(editor->isVisible());
            const bool forward = flip->isVisible();
            qInfo() << "Qt HiDPI flip transition" << label << "forward" << forward;
            QVERIFY(!requireFlip || forward);
            QVERIFY(!requireImmediate || !forward);
            QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
            if (forward) {
                probe.report("forward at 2x");
                QVERIFY(probe.paints.size() >= 2);
            }
            if (!first)
                editor->setFocus(Qt::TabFocusReason);
            QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
            if (first)
                editor->setPlainText(draft);
            QCOMPARE(editor->toPlainText(), draft);

            probe.reset();
            QTest::mouseClick(home, Qt::LeftButton);
            probe.markDispatchReturned();
            QVERIFY(window.currentId().isEmpty());
            QVERIFY(!editor->isVisible());
            const bool reverse = flip->isVisible();
            qInfo() << "Qt HiDPI flip transition" << label << "reverse" << reverse;
            QVERIFY(!requireFlip || reverse);
            QVERIFY(!requireImmediate || !reverse);
            QTRY_VERIFY_WITH_TIMEOUT(!flip->isVisible(), 1200);
            if (reverse) {
                probe.report("reverse at 2x");
                QVERIFY(probe.paints.size() >= 2);
            }
            QCOMPARE(controller.thread(id)->draft.text, draft);
        };

        QVERIFY(area() < pixelLimit);
        roundtrip("ordinary", true, false);
        if (QTest::currentTestFailed())
            return;

        window.resize(1550, 966);
        split->setSizes({256, 1294, 0});
        QTRY_COMPARE(window.size(), QSize(1550, 966));
        QVERIFY(rail->isVisible());
        QTRY_VERIFY(area() < pixelLimit);
        roundtrip("wide with sidebar", false, false);
        if (QTest::currentTestFailed())
            return;

        sidebar->setChecked(false);
        QTRY_VERIFY(!rail->isVisible());
        QTRY_VERIFY(area() > pixelLimit);
        // The wide surface is now eligible at reduced snapshot resolution.
        // Allow the elapsed-time fallback on a busy runner; ordinary motion
        // above still requires intermediate frames in both directions.
        QVERIFY(area() < 7000000);
        roundtrip("wide with sidebar hidden", false, false);
        if (QTest::currentTestFailed())
            return;

        window.resize(1750, 1070);
        QTRY_COMPARE(window.size(), QSize(1750, 1070));
        QTRY_VERIFY(area() > 7000000);
        roundtrip("oversize with sidebar hidden", false, true);
    }

    void sidebarSearchKeepsProjectFoldsAndRevealsDeliberateNavigation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QDir root(temp.path());
        QVERIFY(root.mkdir("atlas") && root.mkdir("notes") && root.mkdir("studio"));
        Profile profile(root.filePath("profile"));
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.resize(850, 610);
        window.show();
        window.openPath(root.filePath("atlas"));
        const auto atlas = window.currentId();
        controller.rename(atlas, "release checklist needle");
        window.openPath(root.filePath("notes"));
        window.openPath(root.filePath("studio"));
        const auto studio = window.currentId();
        auto *nav = window.findChild<QTreeWidget *>("navigation");
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        QVERIFY(nav && search);
        const auto branch = [&](const QString &name) -> QTreeWidgetItem * {
            for (int i = 0; i < nav->topLevelItemCount(); ++i) {
                auto *item = nav->topLevelItem(i);
                if (item->text(0) == name)
                    return item;
            }
            return nullptr;
        };
        QVERIFY(branch("atlas") && branch("notes") && branch("studio"));
        branch("atlas")->setExpanded(false);
        branch("notes")->setExpanded(false);

        search->setText("checklist needle");
        QCOMPARE(nav->topLevelItemCount(), 1);
        QVERIFY(branch("atlas") && branch("atlas")->isExpanded());
        search->clear();
        QVERIFY(branch("atlas") && branch("notes"));
        QVERIFY(!branch("atlas")->isExpanded() && !branch("notes")->isExpanded());
        QCOMPARE(window.currentId(), studio);

        search->setText("checklist needle");
        QVERIFY(branch("atlas") && branch("atlas")->child(0));
        nav->setCurrentItem(branch("atlas")->child(0));
        QCOMPARE(window.currentId(), atlas);
        search->clear();
        QVERIFY(branch("atlas") && branch("notes"));
        QVERIFY(branch("atlas")->isExpanded() && !branch("notes")->isExpanded());

        branch("atlas")->setExpanded(false);
        controller.rename(atlas, "release checklist revised");
        QVERIFY(branch("atlas") && branch("notes"));
        QVERIFY(!branch("atlas")->isExpanded() && !branch("notes")->isExpanded());
        QCOMPARE(window.currentId(), atlas);
    }

    void backgroundNavigationRefreshKeepsSidebarScrollAnchor()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/sidebar";
        QVERIFY(QDir().mkdir(project));
        Profile profile(root + "/profile");
        profile.save(Project{"sidebar", project});
        const auto base = QDateTime::currentDateTimeUtc().addDays(-1);
        for (int i = 0; i < 65; ++i) {
            Thread thread;
            thread.id = QString("session-%1").arg(i);
            thread.project = "sidebar";
            thread.title = "重复的会话名";
            thread.updated = base.addSecs(-i);
            if (i == 0)
                thread.draft.text = "stay on this session";
            profile.save(thread);
        }
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.resize(900, 620);
        window.show();
        window.openPath(project);
        auto *nav = window.findChild<QTreeWidget *>("navigation");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(nav && editor);
        const auto findRow = [&](const QString &id) -> QTreeWidgetItem * {
            for (QTreeWidgetItemIterator it(nav); *it; ++it)
                if ((*it)->data(0, Qt::UserRole + 1).toString() == id)
                    return *it;
            return nullptr;
        };
        auto *first = findRow("session-24");
        QVERIFY(first);
        nav->scrollToItem(first, QAbstractItemView::PositionAtTop);
        auto *scroll = nav->verticalScrollBar();
        scroll->setValue(scroll->value() + 5);
        const int firstColumnX = nav->header()->sectionViewportPosition(0) + nav->header()->sectionSize(0) / 2;
        QTRY_COMPARE(nav->itemAt(firstColumnX, 0), first);
        const auto offset = scroll->value();
        const auto top = nav->visualItemRect(first).top();
        QVERIFY(offset > 100 && top < 0);
        controller.setPinned("session-44", true);
        QTRY_VERIFY(findRow("session-24") && nav->itemAt(firstColumnX, 0) == findRow("session-24"));
        QCOMPARE(nav->visualItemRect(findRow("session-24")).top(), top);
        QVERIFY(scroll->value() > offset);
        QCOMPARE(window.currentId(), "session-0");
        QCOMPARE(editor->toPlainText(), "stay on this session");
    }

    void exportsOnlySelectedConversationText()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir().mkdir(root + "/source") && QDir().mkdir(root + "/other"));
        Profile profile(root + "/profile");
        profile.save(Project{"source", root + "/source"});
        profile.save(Project{"other", root + "/other"});
        Thread first;
        first.id = "first";
        first.project = "source";
        first.title = "会话";
        first.remote = "private-remote-id";
        first.draft.text = "private unsent draft";
        first.queued.text = "private queued text";
        first.interrupted = true;
        first.messages = {{"user", "问题：示例？", {"private attachment.txt"}, {}},
                          {"system", "private rejected supplement", {}, {}},
                          {"steer", "补充：用终端示例。", {}, {}},
                          {"system", "private tool output", {}, {}},
                          {"user", "  ", {}, {}},
                          {"system", "", {"private non-user file.txt"}, {}},
                          {"user", "", {"private attachment-only file.txt"}, {}, "/private/fixture-batch"},
                          {"assistant", "### 示例\n\n\x60\x60\x60text\nanswer\n\x60\x60\x60", {}, {}}};
        profile.save(first);
        Thread other;
        other.id = "second";
        other.project = "other";
        other.title = first.title;
        other.messages = {{"user", "", {"private wrong conversation file.txt"}, {}}};
        profile.save(other);
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(root + "/source");
        QCOMPARE(window.currentId(), first.id);
        auto *exportText = window.findChild<QAction *>("exportConversation");
        QVERIFY(exportText);
        exportText->trigger();
        auto *picker = window.findChild<QFileDialog *>("exportConversationPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->defaultSuffix(), "md");
        window.openPath(root + "/other");
        QCOMPARE(window.currentId(), other.id);
        const auto destination = root + "/会话正文.md";
        picker->selectFile(destination);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QTRY_VERIFY(QFileInfo::exists(destination));
        QFile saved(destination);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const auto contents = QString::fromUtf8(saved.readAll());
        QCOMPARE(contents, "# Orbite 会话\n\n> 最近一轮未确认，正文可能不完整。\n\n"
                           "## 用户\n\n问题：示例？\n\n## 用户 · 补充\n\n补充：用终端示例。\n\n"
                           "## 用户\n\n（本轮附件未包含在正文导出中。）\n\n"
                           "## 助手\n\n" + first.messages.last().text + "\n\n");
        QCOMPARE(controller.thread(first.id)->draft.text, first.draft.text);
        QCOMPARE(controller.thread(first.id)->queued.text, first.queued.text);
        QCOMPARE(window.currentId(), other.id);
        QTRY_VERIFY(!window.findChild<QFileDialog *>("exportConversationPicker"));
        exportText->trigger();
        picker = window.findChild<QFileDialog *>("exportConversationPicker");
        QVERIFY(picker && picker->isVisible());
        QVERIFY(picker->nameFilters().contains("文本文件 (*.txt)"));
        picker->selectNameFilter("文本文件 (*.txt)");
        QVERIFY(QMetaObject::invokeMethod(picker, "filterSelected", Qt::DirectConnection,
                                          Q_ARG(QString, QStringLiteral("文本文件 (*.txt)"))));
        QCOMPARE(picker->defaultSuffix(), "txt");
        const auto plainPath = root + "/纯文本.txt";
        picker->selectFile(plainPath);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QTRY_VERIFY(QFileInfo::exists(plainPath));
        QFile plain(plainPath);
        QVERIFY(plain.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(plain.readAll()), "Orbite 会话\n\n用户：\n\n（本轮附件未包含在正文导出中。）\n\n");
        QTRY_VERIFY(!window.findChild<QFileDialog *>("exportConversationPicker"));
        exportText->trigger();
        picker = window.findChild<QFileDialog *>("exportConversationPicker");
        QVERIFY(picker && picker->isVisible());
        const auto cancelled = root + "/未保存.md";
        picker->selectFile(cancelled);
        picker->reject();
        QVERIFY(!QFileInfo::exists(cancelled));
    }

    void quickSessionSwitchFiltersProjectsAndPreservesDrafts()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QDir root(temp.path());
        QVERIFY(root.mkpath("alpha/shared"));
        QVERIFY(root.mkpath("beta/shared"));
        Profile profile(root.filePath("profile"));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Controller controller(profile, fixture);
        const auto previewPath = qEnvironmentVariable("ORBITE_SWITCHER_SCREENSHOT");
        if (!previewPath.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.show();
        auto *action = window.findChild<QAction *>("quickSwitchSession");
        auto *sidebar = window.findChild<QAction *>("showProjectSidebar");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *headerSwitch = window.findChild<QPushButton *>("headerQuickSwitch");
        QVERIFY(action && sidebar && editor && headerSwitch);
        QVERIFY(!headerSwitch->accessibleName().isEmpty());
        window.openPath(root.filePath("alpha/shared"));
        const auto alpha = window.currentId();
        controller.rename(alpha, "设计评审");
        editor->setPlainText("alpha draft");
        window.openPath(root.filePath("beta/shared"));
        const auto beta = window.currentId();
        controller.rename(beta, "设计评审");
        editor->setPlainText("beta draft");
        const auto archive = controller.newThread(controller.thread(beta)->project);
        controller.rename(archive, "归档内容");
        controller.setArchived(archive, true);
        sidebar->setChecked(false);

        auto nextDialog = [&](const auto &interact, bool fromHeader = false) {
            bool seen = false;
            QTimer::singleShot(0, &window, [&] {
                auto *dialog = window.findChild<QDialog *>("sessionSwitcher");
                if (!dialog)
                    return;
                auto *query = dialog->findChild<QLineEdit *>("sessionSwitchQuery");
                auto *results = dialog->findChild<QTreeWidget *>("sessionSwitchResults");
                // Ensure a failed assertion in the interaction cannot leave
                // the test nested in the modal event loop.
                const auto rejectOnFailure = qScopeGuard([&] {
                    if (dialog->isVisible())
                        dialog->reject();
                });
                QVERIFY(query && results);
                seen = true;
                interact(query, results);
            });
            if (fromHeader)
                QTest::mouseClick(headerSwitch, Qt::LeftButton);
            else
                action->trigger();
            QVERIFY(seen);
        };
        QVERIFY(headerSwitch->isVisible());
        nextDialog([&](QLineEdit *query, QTreeWidget *results) {
            QCOMPARE(results->topLevelItemCount(), 2);
            QCOMPARE(results->topLevelItem(0)->text(2), "有草稿");
            QCOMPARE(results->topLevelItem(1)->text(2), "当前 · 有草稿");
            QCOMPARE(results->topLevelItem(0)->text(1), "alpha · shared");
            QCOMPARE(results->topLevelItem(1)->text(1), "beta · shared");
            const auto alphaPath = QDir::toNativeSeparators(QFileInfo(root.filePath("alpha/shared")).canonicalFilePath());
            QCOMPARE(results->topLevelItem(0)->toolTip(1), "<p>" + alphaPath.toHtmlEscaped() + "</p>");
            if (!previewPath.isEmpty()) {
                QTest::qWait(50);
                QVERIFY(query->window()->grab().save(previewPath));
            }
            query->setText("归档内容");
            QCOMPARE(results->topLevelItemCount(), 0);
            QTest::keyClick(query, Qt::Key_Return);
            QVERIFY(query->isVisible());
            QTest::keyClick(query, Qt::Key_Escape);
        }, true);
        QCOMPARE(window.currentId(), beta);
        QCOMPARE(editor->toPlainText(), "beta draft");

        // A background turn changes status while the search stays open.
        const auto runner = controller.newThread(controller.thread(alpha)->project);
        controller.rename(runner, "后台任务");
        nextDialog([&](QLineEdit *query, QTreeWidget *results) {
            query->setText("alpha 后台");
            QCOMPARE(results->topLevelItemCount(), 1);
            auto *row = results->currentItem();
            QVERIFY(row);
            QVERIFY(row->text(2).isEmpty());
            controller.setDraft(runner, {"wait", {}});
            QCOMPARE(row->text(2), "有草稿");
            controller.send(runner);
            QTRY_COMPARE_WITH_TIMEOUT(row->text(2), "运行中", 5000);
            controller.setDraft(runner, {"leave queued", {}});
            controller.queueDraft(runner);
            controller.stop(runner);
            QTRY_COMPARE_WITH_TIMEOUT(row->text(2), "队列已暂停", 5000);
            QCOMPARE(results->currentItem(), row);
            QCOMPARE(query->text(), "alpha 后台");
            QCOMPARE(window.currentId(), beta);
            QTest::keyClick(query, Qt::Key_Return);
        });
        QCOMPARE(window.currentId(), runner);
        QCOMPARE(controller.runtime(runner).phase, Phase::Ready);
        QCOMPARE(controller.thread(runner)->queued.text, "leave queued");
        auto *queueState = window.findChild<QLabel *>("queueState");
        QVERIFY(queueState && queueState->isVisible());
        QCOMPARE(queueState->text(), "已暂停");

        nextDialog([](QLineEdit *query, QTreeWidget *results) {
            query->setText("ALPHA 设计");
            QCOMPARE(results->topLevelItemCount(), 1);
            QCOMPARE(results->currentItem()->text(1), "alpha · shared");
            QCOMPARE(results->currentItem()->text(2), "有草稿");
            QTest::keyClick(query, Qt::Key_Return);
        });
        QCOMPARE(window.currentId(), alpha);
        QCOMPARE(editor->toPlainText(), "alpha draft");
        QCOMPARE(controller.thread(beta)->draft.text, "beta draft");
        QVERIFY(!sidebar->isChecked());
    }

    void quickSwitchRanksOldExactTitlesAheadOfNewerPathMatches()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/meetings";
        QVERIFY(QDir().mkdir(project));
        Profile profile(root + "/profile");
        profile.save(Project{"meetings", project});
        const auto stamp = QDateTime::currentDateTimeUtc().addDays(-80);
        const auto add = [&](const QString &id, const QString &title, int minutes) {
            Thread thread;
            thread.id = id;
            thread.project = "meetings";
            thread.title = title;
            thread.updated = stamp.addSecs(minutes * 60);
            profile.save(thread);
        };
        add("exact", "Meetings", 0);
        add("prefix", "Meetings summary", 1);
        add("title", "Notes for meetings", 2);
        for (int i = 0; i < 86; ++i)
            add(QString("recent-%1").arg(i), QString("Recent day %1").arg(i), 3 + i);
        profile.setSetting("selected", "recent-85");
        profile.setSetting("reduceMotion", "true");
        Controller controller(profile);
        Window window(controller);
        window.show();
        auto *action = window.findChild<QAction *>("quickSwitchSession");
        QVERIFY(action);
        bool checked = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("sessionSwitcher");
            if (!dialog)
                return;
            const auto rejectIfOpen = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto *query = dialog->findChild<QLineEdit *>("sessionSwitchQuery");
            auto *results = dialog->findChild<QTreeWidget *>("sessionSwitchResults");
            QVERIFY(query && results);
            QCOMPARE(results->topLevelItemCount(), 80);
            QVERIFY(results->topLevelItem(0)->text(0).startsWith("Recent day"));
            query->setText("  MEETINGS ");
            QCOMPARE(results->topLevelItemCount(), 80);
            QCOMPARE(results->topLevelItem(0)->text(0), "Meetings");
            QCOMPARE(results->topLevelItem(1)->text(0), "Meetings summary");
            QCOMPARE(results->topLevelItem(2)->text(0), "Notes for meetings");
            QCOMPARE(results->currentItem(), results->topLevelItem(0));
            checked = true;
            QTest::keyClick(query, Qt::Key_Return);
        });
        action->trigger();
        QVERIFY(checked);
        QCOMPARE(window.currentId(), QString("exact"));
        QVERIFY(!controller.busy());
    }

    void reducedMotionKeepsWorkbenchNavigationImmediate()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.resize(1100, 720);
        window.show();
        auto *option = window.findChild<QAction *>("reduceMotion");
        auto *flip = window.findChild<QWidget *>("pageFlip");
        QVERIFY(option && flip && option->isCheckable());
        option->setChecked(true);
        QCOMPARE(controller.setting("reduceMotion"), "true");
        window.openPath(root);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        QVERIFY(!flip->isVisible());
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(editor && editor->isVisible());
        editor->setPlainText("retain this draft");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        QVERIFY(home);
        QTest::mouseClick(home, Qt::LeftButton);
        QVERIFY(window.currentId().isEmpty());
        QVERIFY(!flip->isVisible());
        window.openPath(root);
        QCOMPARE(window.currentId(), id);
        QCOMPARE(editor->toPlainText(), "retain this draft");
        QVERIFY(!flip->isVisible());
        Window restored(controller);
        QVERIFY(restored.findChild<QAction *>("reduceMotion")->isChecked());
    }

    void reviewKeepsItsFullWidthInCompactWindows()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/review-layout";
        QVERIFY(QDir().mkdir(workspace));
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.resize(850, 630);
        window.show();
        window.openPath(workspace);
        QVERIFY(!window.currentId().isEmpty());
        auto *rail = window.findChild<QWidget *>("rail");
        auto *panel = window.findChild<QWidget *>("reviewPanel");
        auto *title = window.findChild<QLabel *>("reviewTitle");
        auto *refresh = window.findChild<QPushButton *>("refreshReview");
        auto *sidebar = window.findChild<QPushButton *>("sidebarToggle");
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        QVERIFY(rail && panel && title && refresh && sidebar && review);
        const auto fits = [&] {
            return panel->isVisible() &&
                   window.rect().contains(QRect(panel->mapTo(&window, QPoint()), panel->size())) &&
                   title->visibleRegion().contains(title->rect()) &&
                   refresh->visibleRegion().contains(refresh->rect());
        };
        QVERIFY(rail->isVisible());
        review->click();
        QTRY_VERIFY(!rail->isVisible() && !sidebar->isChecked() && fits());
        window.resize(1120, 630);
        QTRY_VERIFY(rail->isVisible() && sidebar->isChecked() && fits());
        window.resize(850, 630);
        QTRY_VERIFY(!rail->isVisible() && fits());
        review->click();
        QTRY_VERIFY(rail->isVisible() && !panel->isVisible());
        review->click();
        QTRY_VERIFY(!rail->isVisible() && fits());
        sidebar->click();
        QTRY_VERIFY(rail->isVisible() && !panel->isVisible());
        sidebar->click();
        QTRY_VERIFY(!rail->isVisible());
        review->click();
        QTRY_VERIFY(fits());
        review->click();
        QVERIFY(!rail->isVisible());
    }

    void reviewRemembersPreferredWidthAcrossNarrowLayoutsAndRestart()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        {
            Profile profile(root + "/profile");
            Controller controller(profile);
            controller.setSetting("reduceMotion", "true");
            Window window(controller);
            window.resize(1300, 680);
            window.show();
            window.openPath(root);
            auto *review = window.findChild<QPushButton *>("reviewToggle");
            auto *split = qobject_cast<QSplitter *>(window.centralWidget());
            QVERIFY(review && split);
            review->click();
            QTRY_VERIFY(split->sizes().at(2) > 340);
            auto sizes = split->sizes();
            sizes[1] -= 535 - sizes[2];
            sizes[2] = 535;
            split->setSizes(sizes);
            // Use the actual width produced by the splitter; simulate its
            // user-drag notification independently of the platform mouse plugin.
            QVERIFY(QMetaObject::invokeMethod(split, "splitterMoved", Qt::DirectConnection,
                                               Q_ARG(int, 0), Q_ARG(int, 2)));
            const int preferred = split->sizes().at(2);
            QVERIFY(preferred >= 520);
            review->click();
            review->click();
            QTRY_VERIFY(qAbs(split->sizes().at(2) - preferred) <= 2);
            review->click();
            window.resize(850, 630);
            review->click();
            QTRY_VERIFY(split->sizes().at(2) >= 340 && split->sizes().at(2) < preferred);
            QVERIFY(window.close());
            QCOMPARE(controller.setting("reviewPaneWidth").toInt(), preferred);
        }
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window reopened(controller);
        reopened.resize(1300, 680);
        reopened.show();
        reopened.openPath(root);
        auto *review = reopened.findChild<QPushButton *>("reviewToggle");
        auto *split = qobject_cast<QSplitter *>(reopened.centralWidget());
        QVERIFY(review && split);
        review->click();
        QTRY_VERIFY(qAbs(split->sizes().at(2) - controller.setting("reviewPaneWidth").toInt()) <= 2);
    }

    void sidebarToggleFreesSpaceAndSearchRestoresIt()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.resize(1040, 700);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(root);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *rail = window.findChild<QWidget *>("rail");
        auto *toggle = window.findChild<QPushButton *>("sidebarToggle");
        auto *option = window.findChild<QAction *>("showProjectSidebar");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        auto *split = qobject_cast<QSplitter *>(window.centralWidget());
        QVERIFY(rail && toggle && option && editor && search && split);
        QVERIFY(rail->isVisible() && toggle->isChecked() && option->isChecked());
        split->setSizes({283, 756, 0});
        const int railWidth = split->sizes().at(0);
        const int conversationWidth = split->sizes().at(1);
        QVERIFY(railWidth > 250);
        editor->setPlainText("keep this draft");
        editor->moveCursor(QTextCursor::Start);
        search->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));
        QTest::keyClick(search, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(!rail->isVisible());
        QVERIFY(!toggle->isChecked() && !option->isChecked());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        // Hiding a splitter child posts a layout request on some platform plugins.
        QTRY_COMPARE(split->sizes().at(1), split->contentsRect().width());
        QVERIFY(split->sizes().at(1) >= conversationWidth + railWidth);
        QCOMPARE(window.currentId(), id);
        QCOMPARE(editor->toPlainText(), "keep this draft");
        QCOMPARE(editor->textCursor().position(), 0);

        QTest::keyClick(editor, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(rail->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));
        QVERIFY(toggle->isChecked() && option->isChecked());
        QTRY_VERIFY(qAbs(split->sizes().at(0) - railWidth) <= 2);
        QCOMPARE(window.currentId(), id);
        QCOMPARE(editor->toPlainText(), "keep this draft");

        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(!rail->isVisible());
        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(rail->isVisible());
        QTRY_VERIFY(qAbs(split->sizes().at(0) - railWidth) <= 2);
    }

    void inlineWorkspaceFileSelectionPreservesTheDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Workspace";
        QVERIFY(QDir().mkpath(workspace + "/A 资料"));
        QVERIFY(QDir().mkpath(workspace + "/B 资料"));
        for (const auto &path : QStringList{workspace + "/A 资料/资料.txt", workspace + "/B 资料/资料.txt",
                                            workspace + "/A 资料/资料.pem", root + "/资料-outside.txt"}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
#ifndef Q_OS_WIN
        QVERIFY(QFile::link(root + "/资料-outside.txt", workspace + "/资料-link.txt"));
#endif
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *files = window.findChild<QListWidget *>("workspaceFileChoices");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        QVERIFY(editor && files && home);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));

        const QString uncommitted = "先看 @ 再总结。";
        editor->setPlainText(uncommitted);
        auto cursor = editor->textCursor();
        cursor.setPosition(QString("先看 @").size());
        editor->setTextCursor(cursor);
        QTRY_VERIFY_WITH_TIMEOUT(files->isVisible(), 3000);
        QVERIFY(files->item(0));

        QInputMethodEvent preedit("ziliao", {});
        QApplication::sendEvent(editor, &preedit);
        QVERIFY(!files->isVisible());
        QCOMPARE(controller.thread(id)->draft.text, uncommitted);
        files->itemClicked(files->item(0));
        QCOMPARE(editor->toPlainText(), uncommitted);
        QTest::qWait(260);
        QVERIFY(!files->isVisible());

        QInputMethodEvent commit;
        commit.setCommitString("资料");
        QApplication::sendEvent(editor, &commit);
        QCOMPARE(editor->toPlainText(), "先看 @资料 再总结。");
        QTRY_VERIFY_WITH_TIMEOUT(files->isVisible(), 3000);
        QCOMPARE(files->count(), 2);
        QCOMPARE(files->item(0)->text(), "A 资料/资料.txt");
        QCOMPARE(files->item(1)->text(), "B 资料/资料.txt");
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        QTest::keyClick(editor, Qt::Key_Down);
        QCOMPARE(files->currentRow(), 1);
        QTest::keyClick(editor, Qt::Key_Return);
        QTRY_COMPARE(editor->toPlainText(), "先看 `B 资料/资料.txt` 再总结。");
        QCOMPARE(controller.thread(id)->draft.text, editor->toPlainText());
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QVERIFY(controller.thread(id)->messages.isEmpty());

        editor->setPlainText("@资料");
        editor->moveCursor(QTextCursor::End);
        QTRY_VERIFY_WITH_TIMEOUT(files->isVisible(), 3000);
        home->click();
        QVERIFY(window.currentId().isEmpty());
        QVERIFY(!files->isVisible());
        files->itemClicked(files->item(1));
        QCOMPARE(controller.thread(id)->draft.text, "@资料");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void composerExpandsAndCapsHeightWithoutTruncatingTheDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.resize(1000, 700);
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *edit = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        QVERIFY(edit && send && edit->isVisible());
        QCoreApplication::processEvents();
        const int compact = edit->height();
        const QString multiline = "One\nTwo\nThree\nFour\nFive";
        edit->setPlainText(multiline);
        QTRY_VERIFY(edit->height() > compact);
        const int medium = edit->height();
        QString longDraft;
        for (int i = 0; i < 45; ++i)
            longDraft += QString("Line %1\n").arg(i);
        edit->setPlainText(longDraft);
        edit->moveCursor(QTextCursor::End, QTextCursor::KeepAnchor);
        QTRY_VERIFY(edit->height() > medium);
        const int capped = edit->height();
        QVERIFY(capped - compact < 125);
        QTRY_VERIFY(edit->verticalScrollBar()->maximum() > 0);
        QVERIFY(edit->textCursor().hasSelection());
        QCOMPARE(edit->textCursor().selectedText().size(), longDraft.size());
        QCOMPARE(controller.thread(id)->draft.text, longDraft);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(send->isVisible());

        edit->clear();
        QTRY_COMPARE(edit->height(), compact);
        const QString wrapped = QString("long words for wrapping ").repeated(65);
        edit->setPlainText(wrapped);
        QTRY_COMPARE(edit->height(), capped);
        QCOMPARE(edit->document()->blockCount(), 1);
        edit->setPlainText("short again");
        QTRY_COMPARE(edit->height(), compact);
        QCOMPARE(controller.thread(id)->draft.text, "short again");
    }

    void sidebarEmptyFiltersOfferAnExitWithoutLeavingTheDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/workspace";
        QVERIFY(QDir().mkdir(project));
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(project);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setDraft(id, {"Draft for this project", {}});
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        auto *archive = window.findChild<QCheckBox *>("archiveFilter");
        auto *tree = window.findChild<QTreeWidget *>("navigation");
        auto *reset = window.findChild<QPushButton *>("resetNavigationFilter");
        QLabel *notice = nullptr;
        for (auto *label : window.findChildren<QLabel *>()) {
            if (label->property("navigationEmpty").toBool())
                notice = label;
        }
        QVERIFY(search && archive && tree && reset && notice);
        QVERIFY(!notice->isVisible());
        search->setText("no matching fixture");
        QCOMPARE(tree->topLevelItemCount(), 0);
        QVERIFY(notice->isVisible());
        QCOMPARE(notice->text(), "没有匹配的项目或会话。");
        QCOMPARE(reset->text(), "清空搜索");
        reset->click();
        QVERIFY(search->text().isEmpty() && !notice->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));

        archive->setChecked(true);
        QCOMPARE(tree->topLevelItemCount(), 0);
        QVERIFY(notice->isVisible());
        QCOMPARE(notice->text(), "还没有归档的会话。");
        QCOMPARE(reset->text(), "返回会话");
        reset->click();
        QVERIFY(!archive->isChecked() && !notice->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(archive));
        archive->setChecked(true);
        const auto stored = controller.newThread(controller.thread(id)->project);
        controller.rename(stored, "Archived fixture");
        controller.setArchived(stored, true);
        QTRY_COMPARE(tree->topLevelItemCount(), 1);
        QVERIFY(!notice->isVisible());
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
        search->setText("does not match the archive");
        QCOMPARE(notice->text(), "没有匹配的归档会话。");
        reset->click();
        QVERIFY(archive->isChecked() && search->text().isEmpty() && !notice->isVisible());
        QCOMPARE(window.currentId(), id);
        QCOMPARE(controller.thread(id)->draft.text, "Draft for this project");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void searchReturnOpensOnlyAnUnambiguousConversation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread first;
        first.id = "first";
        first.project = "project";
        first.title = "Original session";
        first.draft.text = "not sent";
        first.messages.append(Message{"assistant", "共享关键词", {}, {}});
        profile.save(first);
        Thread second;
        second.id = "second";
        second.project = "project";
        second.title = "Destination session";
        second.draft.text = "target draft";
        second.messages.append(Message{"assistant", "共享关键词，仍有唯一的鲸鱼线索 🐋", {}, {}});
        profile.save(second);
        profile.setSetting("selected", first.id);
        profile.setSetting("reduceMotion", "true");
        Controller controller(profile);
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        auto *rail = window.findChild<QWidget *>("rail");
        auto *toggle = window.findChild<QPushButton *>("sidebarToggle");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(editor && search && rail && toggle && transcript);
        QCOMPARE(window.currentId(), first.id);
        QCOMPARE(toggle->accessibleName(), "隐藏项目侧栏");
        toggle->click();
        QVERIFY(!rail->isVisible());
        QCOMPARE(toggle->accessibleName(), "显示项目侧栏");
        editor->setFocus();
        QTest::keyClick(editor, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(rail->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));

        for (const auto &query : {QString("   "), QString("无匹配项目"), QString("共享关键词")}) {
            search->setText(query);
            QTest::keyClick(search, Qt::Key_Return);
            QCOMPARE(window.currentId(), first.id);
            QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(search));
            QCOMPARE(editor->toPlainText(), first.draft.text);
        }
        search->setText("鲸鱼线索 🐋");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(window.currentId(), second.id);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(transcript));
        search->setFocus();
        search->setText("Original session");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(window.currentId(), first.id);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        QCOMPARE(editor->toPlainText(), first.draft.text);
        QCOMPARE(controller.thread(second.id)->draft.text, second.draft.text);
        QCOMPARE(controller.thread(first.id)->draft.text, first.draft.text);
        QCOMPARE(controller.thread(first.id)->messages.size(), 1);
        QCOMPARE(controller.thread(second.id)->messages.size(), 1);
        QVERIFY(!controller.busy());
    }

    void sidebarSearchRevealsTheNewestOldHitWithoutLoadingTheLiveTail()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread history;
        history.id = "history";
        history.project = "project";
        history.title = "History fixture";
        history.draft.text = "keep this draft";
        const QString phrase = "鲸鱼线索 🐋";
        for (int i = 0; i < 240; ++i) {
            auto body = QString("历史消息 %1").arg(i);
            if (i == 41 || i == 80)
                body += "，" + phrase;
            if (i == 239)
                body = "这是最新消息";
            history.messages.append(Message{"user", body, {}, {}});
        }
        profile.save(history);
        Thread other;
        other.id = "other";
        other.project = "project";
        other.title = "Other fixture";
        other.draft.text = "independent draft";
        other.messages.append(Message{"assistant", "另一条会话的消息", {}, {}});
        profile.save(other);
        profile.setSetting("selected", history.id);
        profile.setSetting("reduceMotion", "true");
        const auto capture = qEnvironmentVariable("ORBITE_SEARCH_HIT_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Controller controller(profile);
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        auto *search = window.findChild<QLineEdit *>("projectSearch");
        auto *view = window.findChild<QTextBrowser *>("transcript");
        auto *latest = window.findChild<QPushButton *>("transcriptLatest");
        QVERIFY(search && view && latest);
        QTRY_VERIFY(view->toPlainText().contains("这是最新消息"));
        QVERIFY(!view->toPlainText().contains(phrase));
        const auto layout = [&](const char *stage) {
            const auto *doc = view->document();
            const auto frames = doc->rootFrame()->childFrames();
            const auto *engine = doc->documentLayout();
            qInfo() << stage << "viewport" << view->viewport()->width() << "doc" << engine->documentSize().width()
                    << "horizontal max" << view->horizontalScrollBar()->maximum()
                    << "first frame" << (frames.isEmpty() ? QRectF() : engine->frameBoundingRect(frames.first()));
            return view->horizontalScrollBar()->maximum();
        };
        QTRY_COMPARE(view->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(layout("latest short prompts"), 0);

        search->setFocus();
        search->setText(phrase);
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(view));
        const auto hit = view->document()->find("历史消息 80");
        QVERIFY(!hit.isNull());
        QVERIFY(view->viewport()->rect().contains(view->cursorRect(hit).center()));
        auto marks = view->extraSelections();
        QCOMPARE(marks.size(), 1);
        QCOMPARE(marks.first().cursor.selectedText(), phrase);
        QVERIFY(marks.first().cursor.selectionStart() > hit.selectionEnd());
        QVERIFY(!view->textCursor().hasSelection());
        QTRY_COMPARE(view->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(layout("historical short prompts"), 0);
        if (!capture.isEmpty())
            QVERIFY(window.grab().save(capture));
        window.resize(850, 610);
        QTRY_COMPARE(view->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(layout("narrow historical short prompts"), 0);
        QVERIFY(!view->toPlainText().contains("这是最新消息"));
        QVERIFY(view->document()->find("历史消息 0").isNull());
        QVERIFY(!view->toPlainText().contains("历史消息 121"));
        QCOMPARE(controller.thread(history.id)->draft.text, history.draft.text);
        view->anchorClicked(QUrl("orbite:older"));
        QCOMPARE(view->extraSelections().size(), 1);
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(view->extraSelections().isEmpty());
        QVERIFY(latest->isVisible());
        view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum());
        QVERIFY(latest->isVisible());
        QTest::mouseClick(latest, Qt::LeftButton);
        QTRY_VERIFY(view->toPlainText().contains("这是最新消息"));
        QVERIFY(!view->toPlainText().contains(phrase));
        QVERIFY(!latest->isVisible());
        QTRY_COMPARE(view->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(layout("back to latest"), 0);

        search->setText(phrase);
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(latest->isVisible());
        QCOMPARE(view->extraSelections().size(), 1);
        search->setText("Other fixture");
        QVERIFY(view->extraSelections().isEmpty());
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(window.currentId(), other.id);
        QTRY_VERIFY(view->toPlainText().contains("另一条会话的消息"));
        QVERIFY(!view->toPlainText().contains(phrase));
        QVERIFY(!latest->isVisible());
        QCOMPARE(controller.thread(other.id)->draft.text, other.draft.text);
        QVERIFY(!controller.busy());
    }

    void sessionFindNavigatesOldMatchesWithoutChangingTheSidebarOrDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread thread;
        thread.id = "history";
        thread.project = "project";
        thread.title = "Matching topic";
        thread.draft.text = "unsent draft";
        for (int i = 0; i < 230; ++i) {
            auto message = QString("Message %1").arg(i);
            if (i == 8 || i == 52 || i == 85)
                message += " Matching topic 🐋";
            thread.messages.append({"user", message, {}, {}});
        }
        profile.save(thread);
        profile.setSetting("selected", thread.id);
        profile.setSetting("reduceMotion", "true");
        const auto capture = qEnvironmentVariable("ORBITE_SESSION_FIND_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Controller controller(profile, fixture);
        Window window(controller);
        window.resize(850, 630);
        window.show();
        QApplication::setActiveWindow(&window);
        auto *global = window.findChild<QLineEdit *>("projectSearch");
        auto *view = window.findChild<QTextBrowser *>("transcript");
        auto *query = window.findChild<QLineEdit *>("transcriptQuery");
        auto *count = window.findChild<QLabel *>("transcriptFindCount");
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(global && view && query && count && input);
        global->setText("Matching topic");
        QTRY_VERIFY(view->toPlainText().contains("Message 229"));
        QVERIFY(!query->isVisible());
        input->setFocus();
        auto insertionPoint = input->textCursor();
        insertionPoint.setPosition(6);
        input->setTextCursor(insertionPoint);
        const auto shortcut = QKeySequence(QKeySequence::Find)[0];
        QTest::keyClick(input, shortcut.key(), shortcut.keyboardModifiers());
        QTRY_VERIFY(query->isVisible() && query->hasFocus());
        query->setText("Matching topic 🐋");
        QCOMPARE(count->text(), "3 / 3 条");
        QCOMPARE(view->extraSelections().size(), 1);
        QVERIFY(view->extraSelections().first().cursor.block().text().startsWith("Message 85"));
        QVERIFY(!view->toPlainText().contains("Message 229"));
        QTest::keyClick(query, Qt::Key_Return);
        QCOMPARE(count->text(), "2 / 3 条");
        QCOMPARE(view->extraSelections().size(), 1);
        QVERIFY(view->extraSelections().first().cursor.block().text().startsWith("Message 52"));
        QTest::keyClick(query, Qt::Key_Return);
        QCOMPARE(count->text(), "1 / 3 条");
        QCOMPARE(view->extraSelections().size(), 1);
        QVERIFY(view->extraSelections().first().cursor.block().text().startsWith("Message 8"));
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(count->text(), "2 / 3 条");
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(count->text(), "3 / 3 条");
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(count->text(), "1 / 3 条");
        QCOMPARE(global->text(), "Matching topic");
        QTRY_VERIFY(count->contentsRect().width() >= count->fontMetrics().horizontalAdvance(count->text()));
        if (!capture.isEmpty())
            QVERIFY(window.grab().save(capture));
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!query->isVisible() && input->hasFocus());
        QVERIFY(view->toPlainText().contains("Message 229"));
        QVERIFY(view->extraSelections().isEmpty());
        QCOMPARE(input->toPlainText(), thread.draft.text);
        QCOMPARE(input->textCursor().position(), 6);
        QVERIFY(!controller.busy());

        view->setFocus();
        QTest::keyClick(view, shortcut.key(), shortcut.keyboardModifiers());
        QTRY_VERIFY(query->isVisible() && query->hasFocus());
        query->setText("Matching topic 🐋");
        QTest::keyClick(query, Qt::Key_Return);
        QCOMPARE(count->text(), "2 / 3 条");
        controller.setDraft(thread.id, {"Another Matching topic 🐋", {}});
        controller.send(thread.id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(thread.id).status, "本轮完成", 6000);
        QCOMPARE(count->text(), "2 / 4 条");
        QVERIFY(query->hasFocus());
        QCOMPARE(global->text(), "Matching topic");
        QCOMPARE(view->extraSelections().size(), 1);
        QVERIFY(view->extraSelections().first().cursor.block().text().startsWith("Message 52"));
        QVERIFY(!view->toPlainText().contains("Another Matching topic"));
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QTest::keyClick(query, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(count->text(), "4 / 4 条");
        QVERIFY(view->toPlainText().contains("Another Matching topic"));
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!query->isVisible() && view->hasFocus());
    }

    void transcriptRetainsHorizontalAccessForAnActuallyWideTable()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread thread;
        thread.id = "table";
        thread.project = "project";
        thread.title = "Wide Markdown fixture";
        const QString table = QString("| name ").repeated(63) + "| last column |\n" +
                              QString("| --- ").repeated(64) + "|\n" +
                              QString("| cell ").repeated(63) + "| final value |\n";
        thread.messages.append({"assistant", "比较结果：\n\n" + table, {}, {}});
        profile.save(thread);
        profile.setSetting("selected", thread.id);
        Controller controller(profile);
        Window window(controller);
        window.resize(850, 610);
        window.show();
        auto *view = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(view);
        QTRY_VERIFY(view->toPlainText().contains("final value"));
        const auto cursor = view->document()->find("final value");
        QVERIFY(cursor.currentTable());
        QCOMPARE(cursor.currentTable()->columns(), 64);
        QTRY_VERIFY(view->horizontalScrollBar()->maximum() > 20);
        view->horizontalScrollBar()->setValue(view->horizontalScrollBar()->maximum());
        QVERIFY(view->viewport()->rect().contains(view->cursorRect(cursor).center()));
    }

    void computerUseDiagnosticDraftStaysWithItsOpeningSession()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto a = root + "/alpha";
        const auto b = root + "/beta";
        QVERIFY(QDir().mkdir(a));
        QVERIFY(QDir().mkdir(b));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        controller.setSetting("driver", fixture);
        Window window(controller);
        window.show();
        window.openPath(b);
        const auto idB = window.currentId();
        QVERIFY(!idB.isEmpty());
        controller.setCua(idB, true);
        controller.setDraft(idB, {"Existing Beta draft", {}});
        window.openPath(a);
        const auto idA = window.currentId();
        QVERIFY(!idA.isEmpty() && idA != idB);
        controller.rename(idA, "Alpha diagnostic target");
        controller.setCua(idA, true);

        auto *action = window.findChild<QAction *>("showComputerUseDiagnostics");
        QVERIFY(action);
        action->trigger();
        auto *old = window.findChild<QDialog *>("computerUseDiagnostics");
        QVERIFY(old);
        auto *context = old->findChild<QLabel *>("computerUseComposeContext");
        auto *probe = old->findChild<QPushButton *>("computerUseProbe");
        auto *compose = old->findChild<QPushButton *>("computerUseComposeReadOnly");
        auto *output = old->findChild<QPlainTextEdit *>("computerUseDiagnosticText");
        auto *busy = old->findChild<QLabel *>("computerUseBusyNotice");
        auto *grant = old->findChild<QPushButton *>("computerUseAuthorize");
        auto *test = old->findChild<QPushButton *>("computerUseSelfTest");
        auto *docs = old->findChild<QPushButton *>("computerUseDocs");
        QVERIFY(context && probe && compose && output && busy && grant && test && docs);
        QVERIFY(probe->isEnabled() && !busy->isVisible());
        QVERIFY(context->text().contains("Alpha diagnostic target"));
        QVERIFY(context->text().contains("请先点「检测本机」"));
        QVERIFY(!compose->isEnabled());
        action->trigger();
        QCOMPARE(window.findChildren<QDialog *>("computerUseDiagnostics").size(), 1);
        QCOMPARE(window.findChild<QDialog *>("computerUseDiagnostics"), old);
        auto *settings = old->findChild<QPushButton *>("computerUseDriverSettings");
        QVERIFY(settings && settings->isVisible());
        bool settingsOpened = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("orbiteSettings");
            if (!dialog)
                return;
            auto *path = dialog->findChild<QLineEdit *>("cuaDriverPath");
            settingsOpened = path && path->text() == fixture && path->accessibleName() == "Cua Driver 路径";
            dialog->reject();
        });
        settings->click();
        QVERIFY(settingsOpened && old->isVisible());
        QCOMPARE(controller.setting("driver"), fixture);
        QVERIFY(controller.thread(idA)->draft.empty());

        probe->click();
        QVERIFY(!controller.driverCheckAllowed());
        QVERIFY(!probe->isEnabled() && !grant->isEnabled() && !test->isEnabled());
        QVERIFY(busy->isVisible() && busy->text().contains("正在执行"));
        QVERIFY(docs->isEnabled());
        const auto pending = output->toPlainText();
        probe->click();
        QCOMPARE(output->toPlainText(), pending);
        window.openPath(b);
        QCOMPARE(window.currentId(), idB);
        QTRY_VERIFY_WITH_TIMEOUT(output->toPlainText().contains("可从会话发起"), 6000);
        QVERIFY(probe->isEnabled() && !busy->isVisible());
        QVERIFY(context->text().contains("请在目标会话中重新打开"));
        QVERIFY(!compose->isEnabled());
        compose->click();
        QCOMPARE(controller.thread(idB)->draft.text, QString("Existing Beta draft"));

        window.openPath(a);
        QCOMPARE(window.currentId(), idA);
        QVERIFY(!compose->isEnabled());
        QVERIFY(controller.thread(idA)->draft.empty());
        QPointer<QDialog> older(old);
        action->trigger();
        QVERIFY(!older || !older->isVisible());
        QTRY_VERIFY(older.isNull());
        QCOMPARE(window.findChildren<QDialog *>("computerUseDiagnostics").size(), 1);
        auto *fresh = window.findChild<QDialog *>("computerUseDiagnostics");
        QVERIFY(fresh && fresh->isVisible());
        probe = fresh->findChild<QPushButton *>("computerUseProbe");
        compose = fresh->findChild<QPushButton *>("computerUseComposeReadOnly");
        output = fresh->findChild<QPlainTextEdit *>("computerUseDiagnosticText");
        const auto *freshContext = fresh->findChild<QLabel *>("computerUseComposeContext");
        QVERIFY(probe && compose && output && freshContext);
        probe->click();
        QVERIFY(!controller.driverCheckAllowed());
        // Even an A -> B -> A setting change invalidates an in-flight result.
        controller.setSetting("driver", fixture + "-unused");
        controller.setSetting("driver", fixture);
        QTRY_VERIFY_WITH_TIMEOUT(controller.driverCheckAllowed(), 6000);
        QVERIFY(!compose->isEnabled());
        QVERIFY(output->toPlainText().contains("请重新检测本机"));
        QVERIFY(controller.thread(idA)->draft.empty());
        {
            const auto restore = qScopeGuard([] { qunsetenv("ORBITE_TEST_DRIVER_TOOL_LIST"); });
            QVERIFY(qputenv("ORBITE_TEST_DRIVER_TOOL_LIST", "incomplete"));
            probe->click();
            QTRY_VERIFY_WITH_TIMEOUT(output->toPlainText().contains("握手成功，未完整读取工具列表"), 6000);
            QVERIFY(!compose->isEnabled());
            QVERIFY(freshContext->text().contains("请先点「检测本机」"));
            compose->click();
            QVERIFY(controller.thread(idA)->draft.empty());
            QVERIFY(controller.thread(idA)->messages.isEmpty());
        }
        probe->click();
        QTRY_VERIFY_WITH_TIMEOUT(compose->isEnabled(), 6000);
        QVERIFY(freshContext->text().contains("仅填入草稿，不会发送"));
        controller.setSetting("driver", fixture + "-unused");
        QVERIFY(!compose->isEnabled());
        QVERIFY(output->toPlainText().contains("请重新检测本机"));
        controller.setSetting("driver", fixture);
        probe->click();
        QTRY_VERIFY_WITH_TIMEOUT(compose->isEnabled(), 6000);
        controller.setDraft(idA, {"Existing Alpha draft", {}});
        QVERIFY(!compose->isEnabled());
        QCOMPARE(controller.thread(idA)->draft.text, QString("Existing Alpha draft"));
        controller.setDraft(idA, {});
        QTRY_VERIFY(compose->isEnabled());
        controller.setDriverTesting(true); // Another diagnostic operation holds the shared driver.
        QVERIFY(!compose->isEnabled());
        QVERIFY(freshContext->text().contains("桌面驱动正忙"));
        compose->click();
        QVERIFY(controller.thread(idA)->draft.empty());
        controller.setDriverTesting(false);
        QTRY_VERIFY(compose->isEnabled());
        compose->click();
        QTRY_VERIFY(!window.findChild<QDialog *>("computerUseDiagnostics"));
        QVERIFY(controller.thread(idA)->draft.text.contains("check_permissions"));
        QVERIFY(controller.thread(idA)->draft.text.contains("\"prompt\": false"));
        QCOMPARE(controller.thread(idB)->draft.text, QString("Existing Beta draft"));
        for (const auto &id : {idA, idB}) {
            QVERIFY(controller.thread(id)->messages.isEmpty());
            QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        }
    }

    void computerUseConnectPinsTheCheckedDesktopService()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir().mkdir(root + "/cua-linked"));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("driver", fixture);
        const auto id = controller.newThread(controller.openProject(root + "/cua-linked"));
        Window window(controller);
        window.show();
        window.openPath(root + "/cua-linked");
        QCOMPARE(window.currentId(), id);
        auto *indicator = window.findChild<QPushButton *>("composerCuaMode");
        QVERIFY(indicator && indicator->menu());
        auto *disable = indicator->menu()->findChild<QAction *>("disableComposerCua");
        QVERIFY(disable && !indicator->isVisible());

        controller.setDraft(id, {"Unsent desktop check", {}});
        controller.setCua(id, true);
        QVERIFY(indicator->isVisible() && disable->isEnabled());
        QVERIFY(indicator->text().endsWith("待连接"));

        const auto restore = qScopeGuard([] { qunsetenv("ORBITE_TEST_DRIVER_STATUS"); });
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_STATUS", "no-socket"));
        controller.connectThread(id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).status.contains("连接地址"), 6000);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(!controller.runtime(id).client);
        QVERIFY(indicator->isVisible() && disable->isEnabled());
        QVERIFY(indicator->text().endsWith("驱动未就绪"));
        QVERIFY(indicator->accessibleName().contains("驱动未就绪"));
        QCOMPARE(controller.thread(id)->draft.text, QString("Unsent desktop check"));
        QVERIFY(controller.thread(id)->messages.isEmpty());

        qunsetenv("ORBITE_TEST_DRIVER_STATUS");
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(controller.thread(id)->draft.text, QString("Unsent desktop check"));
        QVERIFY(indicator->text().endsWith("已关联"));
        QVERIFY(indicator->toolTip().contains("系统权限和实际桌面操作仍需单独验证"));
        QVERIFY(controller.thread(id)->messages.isEmpty());
        disable->trigger();
        QVERIFY(!controller.thread(id)->useCua && !indicator->isVisible());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QCOMPARE(controller.thread(id)->draft.text, QString("Unsent desktop check"));
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void changingDriverCancelsPendingComputerUseConnectionWithoutSending()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/pending-driver";
        const auto plain = root + "/plain-session";
        QVERIFY(QDir().mkdir(project) && QDir().mkdir(plain));
        const auto marker = root + "/old-driver-started";
        const auto restore = qScopeGuard([] {
            qunsetenv("ORBITE_TEST_DRIVER_STATUS");
            qunsetenv("ORBITE_TEST_DRIVER_PROBE_MARKER");
        });
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_STATUS", "delayed-ready"));
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_PROBE_MARKER", QFile::encodeName(marker)));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("driver", fixture);
        const auto id = controller.newThread(controller.openProject(project));
        const auto unaffected = controller.newThread(controller.openProject(plain));
        controller.setCua(id, true);
        controller.setDraft(id, {"Never send after a driver choice changes", {}});
        controller.connectThread(unaffected);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(unaffected).phase, Phase::Ready, 6000);
        controller.send(id);
        QCOMPARE(controller.runtime(id).phase, Phase::Connecting);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 4000);
        controller.setSetting("driver", fixture + "-not-selected-anymore");
        QVERIFY(controller.thread(id)->useCua);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(controller.runtime(id).recovery == ConnectionRecovery::DriverUnavailable);
        QVERIFY(controller.runtime(id).status.contains("驱动路径已更改"));
        QCOMPARE(controller.runtime(id).source, SendSource::None);
        QVERIFY(!controller.runtime(id).client);
        QCOMPARE(controller.runtime(unaffected).phase, Phase::Ready);

        controller.setSetting("driver", fixture);
        QFile release(marker + ".resume");
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QVERIFY(QThreadPool::globalInstance()->waitForDone(6000));
        QCoreApplication::processEvents();
        QVERIFY(!controller.runtime(id).client && controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QCOMPARE(controller.thread(id)->draft.text, QString("Never send after a driver choice changes"));

        qunsetenv("ORBITE_TEST_DRIVER_STATUS");
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(controller.runtime(id).source, SendSource::None);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.thread(id)->draft.text, QString("Never send after a driver choice changes"));
    }

    void computerUseCanBeRevokedWhileCheckingTheDriver()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/cua-detach";
        QVERIFY(QDir().mkdir(project));
        const auto git = [&](const QStringList &args) {
            const auto result = runCommand(findTool("git"), args, project, 10000, 1024 * 1024);
            if (result.code)
                throw Failure(QString::fromUtf8(result.error));
            return result.output;
        };
        git({"init", "-q"});
        git({"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test",
             "commit", "--allow-empty", "-qm", "fixture"});
        const auto initialWorktrees = git({"worktree", "list", "--porcelain"});
        const auto marker = root + "/probe-started";
        const auto restore = qScopeGuard([] {
            qunsetenv("ORBITE_TEST_DRIVER_STATUS");
            qunsetenv("ORBITE_TEST_DRIVER_PROBE_MARKER");
        });
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_STATUS", "delayed-ready"));
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_PROBE_MARKER", QFile::encodeName(marker)));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("driver", fixture);
        Window window(controller);
        window.show();
        window.openPath(project);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        const QString draft = "Do not send this draft";
        controller.setIsolated(id, true);
        QVERIFY(controller.thread(id)->isolated);
        controller.setCua(id, true);
        controller.setDraft(id, {draft, {}});
        controller.connectThread(id);
        QCOMPARE(controller.runtime(id).phase, Phase::Connecting);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 4000);
        auto *disable = window.findChild<QAction *>("disableComposerCua");
        QVERIFY(disable && disable->isEnabled());
        QCOMPARE(disable->text(), "取消连接并停用");
        disable->trigger();
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(!controller.thread(id)->useCua && !controller.runtime(id).client);
        QCOMPARE(controller.thread(id)->draft.text, draft);
        QVERIFY(!profile.threads().value(id).useCua);
        QFile release(marker + ".resume");
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        // Drain the worker without dispatching its Qt completion callback yet.
        QVERIFY(QThreadPool::globalInstance()->waitForDone(6000));
        QVERIFY(!QFileInfo::exists(profile.directory() + "/worktrees/" + id));
        QCOMPARE(git({"worktree", "list", "--porcelain"}), initialWorktrees);

        controller.setIsolated(id, false);
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QVERIFY(controller.runtime(id).client);
        QCOMPARE(controller.runtime(id).scope.cwd, QFileInfo(project).canonicalFilePath());
        QCOMPARE(controller.thread(id)->draft.text, draft);
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void computerUseConnectionFailureOffersScopedDiagnostics()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/cua-unreachable";
        QVERIFY(QDir().mkdir(workspace));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        const auto restore = qScopeGuard([] { qunsetenv("ORBITE_TEST_DRIVER_STATUS"); });
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_STATUS", "stopped"));
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("driver", fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setCua(id, true);
        controller.setDraft(id, {"keep text without sending", {}});
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).recovery, ConnectionRecovery::DriverUnavailable, 6000);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(!controller.runtime(id).client);
        auto *diagnose = window.findChild<QPushButton *>("connectionSettings");
        auto *status = window.findChild<QLabel *>("engineStatus");
        auto *retry = window.findChild<QPushButton *>("connectAntigravity");
        QVERIFY(diagnose && status && retry);
        QTRY_VERIFY(diagnose->isVisible());
        QCOMPARE(diagnose->text(), "驱动诊断…");
        QVERIFY(status->text().contains("驱动未就绪"));
        diagnose->click();
        auto *dialog = window.findChild<QDialog *>("computerUseDiagnostics");
        QVERIFY(dialog && dialog->isVisible());
        const auto *details = dialog->findChild<QPlainTextEdit *>("computerUseDiagnosticText");
        QVERIFY(details && details->toPlainText().contains(controller.runtime(id).status));
        QVERIFY(controller.driverCheckAllowed());
        QVERIFY(controller.thread(id)->useCua);
        dialog->reject();
        controller.setCua(id, false);
        QVERIFY(!diagnose->isVisible());
        retry->click();
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(controller.thread(id)->draft.text, "keep text without sending");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void computerUseCanBeRevokedDuringAnActiveTurn_data()
    {
        QTest::addColumn<bool>("rejectSave");
        QTest::newRow("saved immediately") << false;
        QTest::newRow("store unavailable during revocation") << true;
    }

    void computerUseCanBeRevokedDuringAnActiveTurn()
    {
        QFETCH(bool, rejectSave);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/cua-linked";
        QVERIFY(QDir().mkdir(project));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("driver", fixture);
        Window window(controller);
        window.show();
        window.openPath(project);
        const auto id = window.currentId();
        auto *indicator = window.findChild<QPushButton *>("composerCuaMode");
        QVERIFY(indicator && indicator->menu());
        auto *disable = indicator->menu()->findChild<QAction *>("disableComposerCua");
        QVERIFY(disable);
        controller.setCua(id, true);
        controller.setDraft(id, {"wait for revocation", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Running, 6000);
        QTRY_COMPARE(controller.thread(id)->messages.last().text, "等待中");
        const auto client = controller.runtime(id).client;
        QVERIFY(client);
        controller.setDraft(id, {"Queued but must not send", {}});
        controller.queueDraft(id);
        controller.setDraft(id, {"Unsent edits stay", {}});
        QVERIFY(disable->isEnabled());
        QCOMPARE(disable->text(), "停止本轮并停用");
        QVERIFY(controller.flush());
        QVERIFY(profile.threads().value(id).useCua);
        const auto name = "cua-revoke-" + QUuid::createUuid().toString();
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto database = QSqlDatabase::addDatabase("QSQLITE", name);
        database.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(database.open(), qPrintable(database.lastError().text()));
        QSqlQuery sql(database);
        if (rejectSave) {
            QVERIFY2(sql.exec("CREATE TRIGGER reject_revocation BEFORE UPDATE ON threads "
                              "BEGIN SELECT RAISE(FAIL, 'fixture blocks revocation save'); END"),
                     qPrintable(sql.lastError().text()));
        }
        disable->trigger();
        QVERIFY(!controller.thread(id)->useCua && !indicator->isVisible());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(controller.thread(id)->interrupted);
        QVERIFY(!controller.runtime(id).client);
        QVERIFY(!controller.runtime(id).autoRunQueued);
        QCOMPARE(controller.thread(id)->queued.text, "Queued but must not send");
        QCOMPARE(controller.thread(id)->draft.text, "Unsent edits stay");
        QTRY_VERIFY(client.isNull());
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(controller.thread(id)->messages.last().text, "等待中");
        QCOMPARE(profile.threads().value(id).queued.text, "Queued but must not send");
        if (rejectSave) {
            QVERIFY(profile.threads().value(id).useCua);
            auto *retry = window.findChild<QPushButton *>("retryAutosave");
            QVERIFY(retry);
            QTRY_VERIFY_WITH_TIMEOUT(retry->isVisible(), 5500);
            QVERIFY(!controller.runtime(id).client && !controller.thread(id)->useCua);
            QVERIFY2(sql.exec("DROP TRIGGER reject_revocation"), qPrintable(sql.lastError().text()));
            retry->click();
            QTRY_VERIFY(!retry->isVisible());
            QCOMPARE(profile.threads().value(id).draft.text, "Unsent edits stay");
            QVERIFY(!controller.runtime(id).autoRunQueued && !controller.runtime(id).client);
        }
        QVERIFY(!profile.threads().value(id).useCua);
    }

    void failedConnectionStaysWithItsDraftAndClearsOnRetry()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/broken-scope";
        const auto other = root + "/other";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *notice = window.findChild<QLabel *>("connectionNotice");
        auto *status = window.findChild<QLabel *>("engineStatus");
        auto *connectButton = window.findChild<QPushButton *>("connectAntigravity");
        QVERIFY(notice && status && connectButton);
        controller.setDraft(id, {"keep this draft", {}});
        controller.setIsolated(id, true); // Non-Git directory fails the async scope check.
        QSignalSpy notices(&controller, &Controller::statusMessage);
        connectButton->click();
        QCOMPARE(controller.runtime(id).phase, Phase::Connecting);
        window.openPath(other);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).recovery == ConnectionRecovery::Failed, 5000);
        QVERIFY(!notice->isVisible() && notice->text().isEmpty());
        QVERIFY(notices.isEmpty());

        window.openPath(workspace);
        QVERIFY(notice->isVisible());
        QCOMPARE(notice->textFormat(), Qt::PlainText);
        QCOMPARE(notice->text(), controller.runtime(id).status);
        QVERIFY(!notice->text().trimmed().isEmpty());
        QVERIFY(status->text().contains("连接失败"));
        QCOMPARE(connectButton->text(), "重试连接");
        QCOMPARE(controller.thread(id)->draft.text, "keep this draft");

        controller.setIsolated(id, false);
        connectButton->click();
        QVERIFY(!notice->isVisible());
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Offline, 5000);
        QVERIFY(controller.runtime(id).recovery == ConnectionRecovery::None);
        QVERIFY(!notice->isVisible());
        QCOMPARE(connectButton->text(), "连接");

        connectButton->click();
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        QVERIFY(!notice->isVisible());
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.thread(id)->draft.text, "keep this draft");
    }

    void missingCliOffersSettingsAndDoesNotSendTheDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/first-use";
        QVERIFY(QDir().mkdir(workspace));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        controller.setSetting("agy", root + "/not-installed");
        const auto capture = qEnvironmentVariable("ORBITE_MISSING_CLI_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(1000, 680);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"保留这条测试草稿。", {}});
        auto *settings = window.findChild<QPushButton *>("connectionSettings");
        auto *connect = window.findChild<QPushButton *>("connectAntigravity");
        auto *notice = window.findChild<QLabel *>("connectionNotice");
        QVERIFY(settings && connect && notice);
        QVERIFY(!settings->isVisible());
        connect->click();
        QVERIFY(settings->isVisible() && notice->isVisible());
        QCOMPARE(controller.runtime(id).recovery, ConnectionRecovery::MissingCli);
        QVERIFY(notice->text().contains("Antigravity CLI"));
        auto *status = window.findChild<QLabel *>("engineStatus");
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        auto *title = window.findChild<QLabel *>("threadTitle");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        QVERIFY(status && review && title && send);
        const auto actionsSeparated = [&] {
            return !connect->geometry().intersects(send->geometry()) &&
                   connect->geometry().top() > send->geometry().bottom();
        };
        const auto statusFits = [&] {
            return status->contentsRect().width() >= status->fontMetrics().horizontalAdvance(status->text());
        };
        const auto retryFits = [&] {
            QStyleOptionButton option;
            option.initFrom(connect);
            option.text = connect->text();
            const auto inside = connect->style()->subElementRect(QStyle::SE_PushButtonContents, &option, connect);
            return inside.width() >= connect->fontMetrics().horizontalAdvance(option.text);
        };
        QTRY_VERIFY(statusFits() && retryFits() && actionsSeparated());
        if (!capture.isEmpty())
            QVERIFY(window.grab().save(capture));

        controller.rename(id, "检查 Orbite Antigravity 首次连接和附件草稿状态 · mixed workspace title");
        review->click();
        window.resize(850, 610);
        QTRY_VERIFY(window.findChild<QWidget *>("reviewPanel")->isVisible());
        QTRY_VERIFY2(statusFits(), qPrintable(QString("header status %1px for %2")
                                                 .arg(status->contentsRect().width()).arg(status->text())));
        QTRY_VERIFY2(retryFits(), qPrintable(QString("Retry button %1px, hint %2px")
                                                .arg(connect->width()).arg(connect->sizeHint().width())));
        QTRY_VERIFY(actionsSeparated());
        QVERIFY(title->contentsRect().width() < title->fontMetrics().horizontalAdvance(title->text()));
        review->click();
        window.resize(1000, 680);

        bool usedSettings = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("orbiteSettings");
            if (!dialog)
                return;
            if (auto *path = dialog->findChild<QLineEdit *>("antigravityCliPath")) {
                usedSettings = dialog->focusWidget() == path;
                path->setText(fixture);
                dialog->accept();
            } else {
                dialog->reject();
            }
        });
        settings->click();
        QVERIFY(usedSettings);
        QCOMPARE(controller.setting("agy"), fixture);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        connect->click();
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QVERIFY(!settings->isVisible());
        QCOMPARE(controller.thread(id)->draft.text, "保留这条测试草稿。");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void connectRoutesGoogleAndTerminalSignInWithoutSendingDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir().mkdir(root + "/auth"));
        QVERIFY(QDir().mkdir(root + "/auth-terminal"));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
        QString program = root + "/Test CLI's ‘path’";
#ifdef Q_OS_WIN
        fixture += ".exe";
        program += ".exe";
#endif
        QVERIFY(QFile::copy(fixture, program));
        Profile profile(root + "/profile");
        Controller controller(profile, program);
        controller.setSetting("reduceMotion", "true");
        QStringList copied;
        Window window(controller, [&](const QString &text) { copied.append(text); });
        window.resize(850, 610);
        window.show();
        auto *connectButton = window.findChild<QPushButton *>("connectAntigravity");
        auto *help = window.findChild<QPushButton *>("terminalLoginHelp");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *notice = window.findChild<QLabel *>("connectionNotice");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        auto *panel = window.findChild<QWidget *>("reviewPanel");
        QVERIFY(connectButton && help && editor && notice && send && review && panel);

        window.openPath(root + "/auth");
        auto id = window.currentId();
        editor->setPlainText("Keep the browser sign-in draft");
        QTest::mouseClick(connectButton, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::NeedAuth, 5000);
        QCOMPARE(connectButton->text(), QString("Google 登录"));
        QCOMPARE(connectButton->accessibleDescription(), "只登录并连接，不发送草稿。");
        QVERIFY(!help->isVisible());
        QTest::mouseClick(connectButton, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        QVERIFY(connectButton->accessibleDescription().isEmpty());
        QCOMPARE(controller.thread(id)->draft.text, QString("Keep the browser sign-in draft"));
        QVERIFY(controller.thread(id)->messages.isEmpty());

        window.openPath(root + "/auth-terminal");
        id = window.currentId();
        editor->setPlainText("Keep the terminal sign-in draft");
        QTest::mouseClick(connectButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(help->isVisible(), 5000);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(controller.runtime(id).recovery == ConnectionRecovery::TerminalLogin);
        QCOMPARE(connectButton->text(), "重新连接");
        review->click();
        QTRY_VERIFY(panel->isVisible());
        QTRY_VERIFY(notice->isVisible() && notice->width() > 0);
        QTRY_VERIFY(help->geometry().top() > send->geometry().bottom() &&
                    connectButton->geometry().top() > send->geometry().bottom());
        QVERIFY(!help->geometry().intersects(connectButton->geometry()));
#ifdef Q_OS_WIN
        QCOMPARE(controller.runtime(id).terminalLogin,
                 QString("& '%1\\Test CLI''s ‘‘path’’.exe' acp --login").arg(QDir::toNativeSeparators(root)));
#else
        QCOMPARE(controller.runtime(id).terminalLogin,
                 QString("'%1/Test CLI'\\''s ‘path’' acp --login").arg(root));
#endif
        bool copiedExactCommand = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("terminalLoginDialog");
            if (!dialog)
                return;
            auto *command = dialog->findChild<QPlainTextEdit *>("terminalLoginCommand");
            auto *copy = dialog->findChild<QPushButton *>("copyTerminalLogin");
            if (command && command->isReadOnly() && copy && copied.isEmpty()) {
                copy->click();
                copiedExactCommand = command->toPlainText() == controller.runtime(id).terminalLogin &&
                    copied == QStringList{controller.runtime(id).terminalLogin};
            }
            dialog->reject();
        });
        help->click();
        QVERIFY(copiedExactCommand);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QCOMPARE(controller.thread(id)->draft.text, QString("Keep the terminal sign-in draft"));
        QVERIFY(controller.thread(id)->messages.isEmpty());

        connectButton->click();
        QTRY_VERIFY(!help->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(help->isVisible(), 5000);
        QCOMPARE(connectButton->text(), "重新连接");
        QCOMPARE(controller.thread(id)->draft.text, QString("Keep the terminal sign-in draft"));
        QVERIFY(controller.thread(id)->messages.isEmpty());

        bool staleDisabled = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("terminalLoginDialog");
            if (!dialog)
                return;
            const auto close = qScopeGuard([&] { dialog->reject(); });
            auto *retry = dialog->findChild<QPushButton *>("retryTerminalSession");
            if (!retry || !retry->isEnabled())
                return;
            window.openPath(root + "/auth");
            window.openPath(root + "/auth-terminal");
            staleDisabled = window.currentId() == id && !retry->isEnabled();
            retry->click();
        });
        help->click();
        QVERIFY(staleDisabled);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);

        bool retried = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("terminalLoginDialog");
            if (!dialog)
                return;
            const auto close = qScopeGuard([&] { if (!retried) dialog->reject(); });
            auto *target = dialog->findChild<QLabel *>("terminalLoginSessionTarget");
            auto *retry = dialog->findChild<QPushButton *>("retryTerminalSession");
            QVERIFY(target && target->accessibleName().contains(controller.thread(id)->title));
            QVERIFY(retry && retry->isEnabled());
            QFile marker(root + "/auth-terminal/fixture-signed-in");
            QVERIFY(marker.open(QIODevice::WriteOnly));
            marker.close();
            retry->click();
            retried = true;
        });
        help->click();
        QVERIFY(retried);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        QCOMPARE(controller.thread(id)->draft.text, "Keep the terminal sign-in draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void autosaveRetriesTransientFailureAndStopsAfterItsBudget()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/editor";
        QVERIFY(QDir().mkdir(workspace));
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *hint = window.findChild<QLabel *>("composerFootnote");
        auto *retry = window.findChild<QPushButton *>("retryAutosave");
        QVERIFY(hint && retry);
        QVERIFY(!retry->isVisible());
        QVERIFY(!id.isEmpty());
        const QString name = "autosave-fixture-" + QUuid::createUuid().toString();
        const auto remove = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        const auto block = "CREATE TRIGGER test_autosave BEFORE UPDATE ON threads "
                           "BEGIN SELECT RAISE(FAIL, 'fixture rejects write'); END";
        QVERIFY2(sql.exec(block), qPrintable(sql.lastError().text()));
        const QString recovered = "最新草稿 🐋";
        controller.setDraft(id, {recovered, {}});
        QTest::qWait(440);
        QVERIFY(profile.threads().value(id).draft.empty());
        QVERIFY(!controller.autosaveFailed(id));
        QVERIFY2(sql.exec("DROP TRIGGER test_autosave"), qPrintable(sql.lastError().text()));
        QTRY_COMPARE_WITH_TIMEOUT(profile.threads().value(id).draft.text, recovered, 5500);
        QVERIFY(!controller.autosaveFailed(id));

        QVERIFY2(sql.exec(block), qPrintable(sql.lastError().text()));
        auto notifications = QSignalSpy(&controller, &Controller::autosaveStateChanged);
        auto globalErrors = QSignalSpy(&controller, &Controller::statusMessage);
        controller.setDraft(id, {"retained after persistent failure", {}});
        QTRY_VERIFY_WITH_TIMEOUT(controller.autosaveFailed(id), 5500);
        QTRY_VERIFY(hint->text().contains("尚未保存"));
        QCOMPARE(notifications.count(), 1);
        QVERIFY(globalErrors.isEmpty());
        QTRY_VERIFY(retry->isVisible());
        retry->click(); // Storage still refuses writes. Keep both the draft and recovery action.
        QCOMPARE(globalErrors.size(), 1);
        QVERIFY(controller.autosaveFailed(id));
        QCOMPARE(notifications.count(), 1);
        QVERIFY(retry->isVisible());
        QVERIFY2(sql.exec("DROP TRIGGER test_autosave"), qPrintable(sql.lastError().text()));
        QTest::qWait(700);
        QCOMPARE(profile.threads().value(id).draft.text, recovered);
        QCOMPARE(controller.thread(id)->draft.text, "retained after persistent failure");

        retry->click(); // Retry without retyping or closing the window.
        QCOMPARE(profile.threads().value(id).draft.text, "retained after persistent failure");
        QTRY_VERIFY(!retry->isVisible());
        QVERIFY(!hint->text().contains("尚未保存"));
        QCOMPARE(notifications.count(), 2);
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QCOMPARE(controller.thread(id)->messages.size(), 0);

        controller.setDraft(id, {"edited after storage recovered", {}});
        QTRY_COMPARE(profile.threads().value(id).draft.text, "edited after storage recovered");
    }

    void closingKeepsTheWindowOpenUntilPendingDraftsCanBeSaved()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/unflushed drafts";
        QVERIFY(QDir().mkdir(workspace));
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(!id.isEmpty() && input);
        const auto project = controller.thread(id)->project;
        const auto background = controller.newThread(project);
        QVERIFY(!background.isEmpty() && background != id);
        const auto name = "close-save-fixture-" + QUuid::createUuid().toString();
        const auto remove = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        // Save the foreground draft normally but fail the other session, to
        // prove closing accounts for more than the currently open editor.
        const auto trigger = QString("CREATE TRIGGER test_close BEFORE UPDATE ON threads "
                                     "WHEN NEW.id = '%1' BEGIN SELECT RAISE(FAIL, 'fixture rejects write'); END")
                                 .arg(background);
        QVERIFY2(sql.exec(trigger), qPrintable(sql.lastError().text()));
        input->setPlainText("visible draft");
        controller.setDraft(background, {"unsaved background draft", {}});
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        QVERIFY(window.statusBar()->currentMessage().contains("窗口保持打开"));
        QCOMPARE(input->toPlainText(), "visible draft");
        QCOMPARE(profile.threads().value(id).draft.text, "visible draft");
        QCOMPARE(controller.thread(background)->draft.text, "unsaved background draft");
        QVERIFY(profile.threads().value(background).draft.empty());
        QVERIFY2(sql.exec("DROP TRIGGER test_close"), qPrintable(sql.lastError().text()));
        QVERIFY(window.close());
        QVERIFY(!window.isVisible());
        QCOMPARE(profile.threads().value(background).draft.text, "unsaved background draft");
    }

    void queueMovesKeepTheirSourceWhenStorageRejectsWrites()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/queue-storage";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        const auto project = controller.openProject(workspace);
        const auto id = controller.newThread(project);
        controller.setDraft(id, {"wait finish during cancel", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Running, 6000);

        const auto name = "queue-storage-" + QUuid::createUuid().toString();
        const auto remove = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        const auto block = "CREATE TRIGGER test_queue_storage BEFORE UPDATE ON threads "
                           "BEGIN SELECT RAISE(FAIL, 'fixture rejects queue write'); END";
        const QString draft = "keep on the original side";
        controller.setDraft(id, {draft, {}});
        QVERIFY2(sql.exec(block), qPrintable(sql.lastError().text()));
        controller.queueDraft(id);
        QVERIFY(controller.thread(id)->queued.empty());
        QCOMPARE(controller.thread(id)->draft.text, draft);
        QVERIFY(!controller.runtime(id).autoRunQueued);

        QVERIFY2(sql.exec("DROP TRIGGER test_queue_storage"), qPrintable(sql.lastError().text()));
        controller.queueDraft(id);
        QVERIFY(controller.runtime(id).autoRunQueued);
        QCOMPARE(profile.threads().value(id).queued.text, draft);
        QVERIFY(controller.thread(id)->draft.empty());

        QVERIFY2(sql.exec(block), qPrintable(sql.lastError().text()));
        controller.restoreQueue(id);
        QVERIFY(controller.thread(id)->draft.empty());
        QCOMPARE(controller.thread(id)->queued.text, draft);
        QVERIFY(!controller.runtime(id).autoRunQueued);
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(profile.threads().value(id).queued.text, draft);

        QVERIFY2(sql.exec("DROP TRIGGER test_queue_storage"), qPrintable(sql.lastError().text()));
        controller.restoreQueue(id);
        QCOMPARE(profile.threads().value(id).draft.text, draft);
        QVERIFY(profile.threads().value(id).queued.empty());
        QCOMPARE(controller.thread(id)->messages.size(), 2);
    }

    void takingBackQueueWithAnotherDraftPausesIt_data()
    {
        QTest::addColumn<bool>("atCompletion");
        QTest::newRow("while-running") << false;
        QTest::newRow("as-reply-completes") << true;
    }

    void takingBackQueueWithAnotherDraftPausesIt()
    {
        QFETCH(bool, atCompletion);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/queue-withdrawal";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        bool withdrew = false;
        const auto capture = qEnvironmentVariable("ORBITE_QUEUE_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(850, 630);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *restore = window.findChild<QPushButton *>("restoreQueuedDraft");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        auto *state = window.findChild<QLabel *>("queueState");
        auto *preview = window.findChild<QLabel *>("queuePreview");
        auto *openPreview = window.findChild<QPushButton *>("previewQueuedDraft");
        auto *run = window.findChild<QPushButton *>("runQueuedDraft");
        auto *card = window.findChild<QWidget *>("queueCard");
        auto *review = window.findChild<QPushButton *>("reviewToggle");
        QVERIFY(restore && transcript && state && preview && openPreview && run && card && review);
        const auto fit = [&] {
            const auto inside = card->contentsRect();
            return inside.contains(state->geometry()) && inside.contains(restore->geometry()) &&
                   inside.contains(run->geometry()) && state->geometry().right() < preview->geometry().left() &&
                   preview->geometry().right() < openPreview->geometry().left() &&
                   openPreview->geometry().right() < restore->geometry().left() &&
                   restore->geometry().right() < run->geometry().left();
        };
        const QString queued = "Check the Windows, macOS and Linux test builds before preparing release notes.\n"
                               "\nThis is synthetic queue text with <literal markup> and  double spaces.";
        QVERIFY(QDir().mkpath(workspace + "/before"));
        QVERIFY(QDir().mkpath(workspace + "/after"));
        const QStringList attachments{workspace + "/before/review.txt", workspace + "/after/review.txt",
                                      workspace + "/notes.txt"};
        for (const auto &path : attachments) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("synthetic"), qint64(9));
        }
        controller.setDraft(id, {"wait for queue release fixture", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("fixture queue gate ready"), 6000);
        controller.setDraft(id, {queued, attachments});
        controller.queueDraft(id);
        QVERIFY(controller.runtime(id).autoRunQueued);
        controller.setDraft(id, {"different fixture draft", {}});
        QCOMPARE(restore->text(), "暂停排队");
        QCOMPARE(state->text(), "下一轮");
        QVERIFY(preview->toolTip().contains("预览") && !preview->toolTip().contains(queued));
        QCOMPARE(run->accessibleName(), "运行排队消息");
        QTRY_VERIFY(fit() && !preview->text().isEmpty() && preview->text().endsWith("…"));
        openPreview->click();
        auto *dialog = window.findChild<QDialog *>("queuedDraftPreview");
        QVERIFY(dialog && dialog->isVisible());
        auto *body = dialog->findChild<QPlainTextEdit *>("queuedPreviewBody");
        auto *files = dialog->findChild<QListWidget *>("queuedPreviewFiles");
        QVERIFY(body && body->isReadOnly() && files);
        QCOMPARE(body->toPlainText(), queued);
        QCOMPARE(files->count(), 3);
        QCOMPARE(files->item(0)->text(), QDir::toNativeSeparators("before/review.txt"));
        QCOMPARE(files->item(1)->text(), QDir::toNativeSeparators("after/review.txt"));
        QCOMPARE(files->item(2)->text(), "notes.txt");
        QVERIFY(files->item(1)->toolTip().contains(QDir::toNativeSeparators(attachments[1]).toHtmlEscaped()));
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(controller.thread(id)->draft.text, "different fixture draft");
        QCOMPARE(controller.thread(id)->queued.files, attachments);
        QVERIFY(controller.runtime(id).autoRunQueued);
        if (!capture.isEmpty() && !atCompletion) {
            const QFileInfo info(capture);
            QTest::qWait(40);
            QVERIFY(dialog->grab().save(info.dir().filePath(info.completeBaseName() + "-preview.png")));
        }
        dialog->reject();
        QTRY_VERIFY(!window.findChild<QDialog *>("queuedDraftPreview"));
        QSignalSpy notices(&controller, &Controller::statusMessage);
        const auto withdraw = [&] {
            withdrew = true;
            restore->click();
        };
        if (atCompletion) {
            connect(&controller, &Controller::threadChanged, &window, [&](const QString &changed) {
                if (changed == id && !withdrew && controller.runtime(id).phase == Phase::Ready)
                    withdraw();
            });
        } else {
            withdraw();
        }
        QFile release(workspace + "/fixture-release");
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(withdrew && controller.runtime(id).phase == Phase::Ready, 6000);
        QVERIFY(!controller.runtime(id).autoRunQueued);
        QCOMPARE(restore->text(), "取回草稿");
        QCOMPARE(state->text(), "已暂停");
        if (!capture.isEmpty()) {
            QTRY_VERIFY(fit());
            const QFileInfo info(capture);
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + ".png")));
            review->click();
            auto *panel = window.findChild<QWidget *>("reviewPanel");
            auto *title = window.findChild<QLabel *>("reviewTitle");
            QVERIFY(panel && title);
            QTRY_VERIFY(fit() && panel->isVisible() &&
                        window.rect().contains(QRect(panel->mapTo(&window, QPoint()), panel->size())) &&
                        title->visibleRegion().contains(title->rect()));
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + "-review.png")));
        }
        QVERIFY(std::any_of(notices.cbegin(), notices.cend(), [](const auto &args) {
            return args.value(0).toString().contains("两条草稿均保留");
        }));
        QTest::qWait(250);
        QCOMPARE(controller.runtime(id).phase, Phase::Ready);
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(controller.thread(id)->queued.text, queued);
        QCOMPARE(controller.thread(id)->draft.text, "different fixture draft");
        QCOMPARE(profile.threads().value(id).queued.text, queued);
        QCOMPARE(profile.threads().value(id).draft.text, "different fixture draft");
        {
            // Merely reopening the profile or building navigation must not
            // rearm the persisted queue or expose either draft's contents.
            Profile reopened(root + "/profile");
            Controller cold(reopened, fixture);
            Workbench workbench(cold, nullptr);
            workbench.rebuild();
            const auto rows = workbench.findChildren<QPushButton *>("workbenchRecentRow");
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows.first()->property("workbenchThreadId").toString(), id);
            QVERIFY(rows.first()->accessibleName().contains("队列已暂停"));
            QVERIFY(!rows.first()->toolTip().contains(queued));
            QVERIFY(!rows.first()->toolTip().contains("different fixture draft"));
            QVERIFY(!cold.runtime(id).client);
            QVERIFY(!cold.runtime(id).autoRunQueued);
            QCOMPARE(cold.thread(id)->queued.text, queued);
            QCOMPARE(cold.thread(id)->draft.text, "different fixture draft");
        }
        controller.setDraft(id, {});
        restore->click();
        QCOMPARE(profile.threads().value(id).draft.text, queued);
        QCOMPARE(profile.threads().value(id).draft.files, attachments);
        QVERIFY(profile.threads().value(id).queued.empty());
    }

    void runningAPausedQueueShowsConnectionAndPreparation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/queue-connect";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        const auto canonical = QDir(workspace).canonicalPath();
        profile.save(Project{"queue-project", canonical});
        Thread saved;
        saved.id = "queue-status";
        saved.project = "queue-project";
        saved.title = "排队状态";
        saved.queued = {"synthetic queued message", {}};
        saved.draft = {"untouched editor contents", {}};
        profile.save(saved);
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        QStringList seen;
        Window window(controller);
        window.show();
        window.openPath(canonical);
        QCOMPARE(window.currentId(), saved.id);
        auto *state = window.findChild<QLabel *>("queueState");
        auto *run = window.findChild<QPushButton *>("runQueuedDraft");
        QVERIFY(state && run && state->isVisible() && run->isEnabled());
        QCOMPARE(state->text(), "已暂停");
        connect(&controller, &Controller::threadChanged, &window, [&](const QString &id) {
            if (id == saved.id && state->isVisible())
                seen << state->text();
        });
        run->click();
        QTRY_VERIFY_WITH_TIMEOUT(seen.contains("连接中") && seen.contains("准备中"), 6000);
        QTRY_VERIFY_WITH_TIMEOUT(controller.thread(saved.id)->queued.empty(), 6000);
        QCOMPARE(controller.thread(saved.id)->draft.text, saved.draft.text);
        QCOMPARE(controller.thread(saved.id)->messages.first().text, saved.queued.text);
    }

    void queueStaysPausedIfPreviousOutcomeCannotBeSaved()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/queue-save-gate";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        const auto project = controller.openProject(workspace);
        const auto id = controller.newThread(project);
        const QString followup = "Do not dispatch after failing to save the previous response";
        controller.setDraft(id, {"wait for queue release fixture", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).phase == Phase::Running &&
            controller.thread(id)->messages.last().text.contains("fixture queue gate ready"), 6000);
        controller.setDraft(id, {followup, {}});
        controller.queueDraft(id);
        QVERIFY(controller.runtime(id).autoRunQueued);
        QCOMPARE(profile.threads().value(id).queued.text, followup);
        QVERIFY(profile.threads().value(id).interrupted);

        const QString name = "queue-save-gate-" + QUuid::createUuid().toString();
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        QVERIFY2(sql.exec("CREATE TRIGGER reject_outcome BEFORE UPDATE ON threads "
                          "BEGIN SELECT RAISE(FAIL, 'fixture rejects the outcome'); END"),
                 qPrintable(sql.lastError().text()));
        QSignalSpy notices(&controller, &Controller::statusMessage);
        bool recovered = false;
        const auto ready = connect(&controller, &Controller::threadChanged, &controller, [&](const QString &changed) {
            if (changed == id && !recovered && controller.runtime(id).phase == Phase::Ready)
                recovered = sql.exec("DROP TRIGGER reject_outcome");
        });
        const auto disconnectReady = qScopeGuard([&] { QObject::disconnect(ready); });
        QFile release(workspace + "/fixture-release");
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(recovered, 6000);
        QCOMPARE(controller.thread(id)->queued.text, followup);
        QVERIFY(!controller.runtime(id).autoRunQueued);
        QVERIFY(std::any_of(notices.cbegin(), notices.cend(), [](const auto &args) {
            return args.value(0).toString().contains("排队消息已暂停");
        }));
        QTRY_VERIFY_WITH_TIMEOUT(!profile.threads().value(id).interrupted, 5000);
        QCOMPARE(controller.runtime(id).phase, Phase::Ready);
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(profile.threads().value(id).queued.text, followup);
        QVERIFY(controller.thread(id)->draft.empty());
    }

    void stoppingDisablesFollowupsEvenIfTheEngineCompletesNormally()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/cancel-race";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *hint = window.findChild<QLabel *>("composerFootnote");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *queue = window.findChild<QPushButton *>("queueDraft");
        QVERIFY(editor && hint && send && queue);
        controller.setDraft(id, {"wait finish during cancel", {}});
        send->click();
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Running);

        const QString draft = "Do not send this while cancelling";
        editor->setPlainText(draft);
        QVERIFY(send->isEnabled() && queue->isEnabled());
        controller.stop(id);
        QVERIFY(controller.runtime(id).cancelPending);
        QVERIFY(editor->isEnabled());
        QVERIFY(!send->isEnabled() && !queue->isEnabled());
        QCOMPARE(hint->text(), "正在停止，草稿不会发送");

        controller.queueDraft(id);
        controller.steer(id);
        QCOMPARE(controller.thread(id)->draft.text, draft);
        QVERIFY(controller.thread(id)->queued.empty());
        QVERIFY(!controller.runtime(id).autoRunQueued);
        QVERIFY(controller.runtime(id).steering.isEmpty());
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);
        QCOMPARE(controller.runtime(id).status, "已停止");
        QVERIFY(!controller.runtime(id).cancelPending);
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(profile.threads().value(id).draft.text, draft);
        QVERIFY(send->isEnabled());
    }

    void aPendingSupplementCannotAlsoBeQueued()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/pending supplement";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *hint = window.findChild<QLabel *>("composerFootnote");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *queue = window.findChild<QPushButton *>("queueDraft");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(editor && hint && send && queue && transcript);
        controller.setDraft(id, {"activity wait", {}});
        send->click();
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
        const QString supplement = "Only add me to the current turn";
        editor->setPlainText(supplement);
        QVERIFY(send->isEnabled() && queue->isEnabled());
        send->click();
        QCOMPARE(controller.runtime(id).steering, supplement);
        QVERIFY(!send->isEnabled() && !queue->isEnabled() && editor->isEnabled());
        QCOMPARE(hint->text(), "正在确认补充，可继续编辑草稿");
        controller.queueDraft(id); // Even a direct action cannot double-send the same draft.
        QCOMPARE(controller.thread(id)->draft.text, supplement);
        QVERIFY(controller.thread(id)->queued.empty());
        QVERIFY(!controller.runtime(id).autoRunQueued);

        const QString later = "A separate message I am still writing";
        editor->setPlainText(later);
        QVERIFY(!queue->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).steering.isEmpty(), 6000);
        QCOMPARE(controller.runtime(id).phase, Phase::Running);
        QCOMPARE(controller.thread(id)->draft.text, later);
        QCOMPARE(profile.threads().value(id).draft.text, later);
        QVERIFY(controller.thread(id)->queued.empty());
        QTRY_VERIFY(transcript->toPlainText().contains(supplement));
        QCOMPARE(transcript->toPlainText().count(supplement), 1);
        QVERIFY(send->isEnabled() && queue->isEnabled());
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(profile.threads().value(id).draft.text, later);
    }

    void quietSupplementAcknowledgementCanBeSavedWithoutResending()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/quiet-supplement";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        auto *retry = window.findChild<QPushButton *>("retryAutosave");
        QVERIFY(transcript && retry && !id.isEmpty());
        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
        const QString supplement = "Fixture supplement with a quiet ACK";
        const QString separate = "Keep the next draft independently";
        controller.setDraft(id, {supplement, {}});
        controller.steer(id);
        QCOMPARE(controller.runtime(id).steering, supplement);
        controller.setDraft(id, {separate, {}});
        // Wait for all earlier draft/output writes to finish while ACK is gated.
        QTRY_COMPARE_WITH_TIMEOUT(profile.threads().value(id).draft.text, separate, 5000);

        const QString name = "supplement-save-" + QUuid::createUuid().toString();
        const auto cleanup = qScopeGuard([&] { QSqlDatabase::removeDatabase(name); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(root + "/profile/orbite.sqlite3");
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery sql(db);
        QVERIFY2(sql.exec("CREATE TRIGGER reject_supplement BEFORE UPDATE ON threads "
                          "BEGIN SELECT RAISE(FAIL, 'fixture rejects the ACK write'); END"),
                 qPrintable(sql.lastError().text()));
        const auto countAcknowledgements = [&](const Thread &thread) {
            return std::count_if(thread.messages.cbegin(), thread.messages.cend(), [&](const Message &message) {
                return message.role == "steer" && message.text == supplement;
            });
        };
        QFile ack(workspace + "/fixture-supplement-ack");
        QVERIFY(ack.open(QIODevice::WriteOnly));
        ack.close();
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).steering.isEmpty(), 6000);
        QCOMPARE(countAcknowledgements(*controller.thread(id)), 1);
        QCOMPARE(countAcknowledgements(profile.threads().value(id)), 0);
        QTRY_VERIFY_WITH_TIMEOUT(retry->isVisible(), 5500);
        QCOMPARE(controller.runtime(id).phase, Phase::Running);
        QCOMPARE(controller.thread(id)->draft.text, separate);
        QVERIFY2(sql.exec("DROP TRIGGER reject_supplement"), qPrintable(sql.lastError().text()));
        retry->click();
        QCOMPARE(countAcknowledgements(profile.threads().value(id)), 1);
        QCOMPARE(profile.threads().value(id).draft.text, separate);
        QTRY_VERIFY(!retry->isVisible());
        QCOMPARE(controller.runtime(id).phase, Phase::Running);
        QCOMPARE(transcript->toPlainText().count(supplement), 1);
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(countAcknowledgements(profile.threads().value(id)), 1);
        QCOMPARE(profile.threads().value(id).draft.text, separate);
    }

    void unconfirmedSupplementAndNewDraftBothSurvive_data()
    {
        QTest::addColumn<bool>("disconnect");
        QTest::addColumn<bool>("editAfterSend");
        QTest::newRow("connection drops after editing") << true << true;
        QTest::newRow("app closes after editing") << false << true;
        QTest::newRow("same draft stays in composer") << false << false;
    }

    void unconfirmedSupplementAndNewDraftBothSurvive()
    {
        QFETCH(bool, disconnect);
        QFETCH(bool, editAfterSend);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/unconfirmed supplement";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        const auto profilePath = root + "/profile";
        const QString supplement = disconnect ? "Fixture supplement exits without ACK" : "Fixture supplement with no ACK";
        const QString newer = editAfterSend ? QString("My new draft remains here") : supplement;
        const QString note = "补充未确认（仅本地保留，未自动重发）\n" + supplement;
        QString id;
        {
            Profile profile(profilePath);
            Controller controller(profile, fixture);
            controller.setSetting("reduceMotion", "true");
            Window window(controller);
            window.show();
            window.openPath(workspace);
            id = window.currentId();
            auto *transcript = window.findChild<QTextBrowser *>("transcript");
            auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
            QVERIFY(transcript && editor && !id.isEmpty());
            controller.setDraft(id, {"activity wait", {}});
            controller.send(id);
            QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
            controller.setDraft(id, {supplement, {}});
            controller.steer(id);
            QCOMPARE(controller.runtime(id).steering, supplement);
            if (editAfterSend)
                editor->setPlainText(newer);
            if (disconnect) {
                QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Offline, 6000);
                QTRY_VERIFY(transcript->toPlainText().contains(note));
            } else {
                controller.stopAll();
            }
            QCOMPARE(controller.thread(id)->draft.text, newer);
            QVERIFY(controller.thread(id)->queued.empty());
        }
        Profile reopened(profilePath);
        const auto threads = reopened.threads();
        QVERIFY(threads.contains(id));
        const auto saved = threads.value(id);
        QVERIFY(saved.interrupted);
        QCOMPARE(saved.draft.text, newer);
        QVERIFY(saved.queued.empty());
        int localCopies = 0;
        for (const auto &message : saved.messages) {
            QVERIFY(message.role != "steer");
            if (message.role == "system" && message.text == note)
                ++localCopies;
        }
        QCOMPARE(localCopies, editAfterSend ? 1 : 0);
    }

    void rejectedSupplementDoesNotRewriteAnEditedDraft_data()
    {
        QTest::addColumn<QString>("edited");
        QTest::newRow("keep unchanged") << QString("Fixture rejects this supplement");
        QTest::newRow("separate draft") << QString("Unrelated next draft");
        QTest::newRow("overlapping text") << QString("Quote: Fixture rejects this supplement, then continue");
        QTest::newRow("intentionally cleared") << QString();
    }

    void rejectedSupplementDoesNotRewriteAnEditedDraft()
    {
        QFETCH(QString, edited);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/rejected supplement";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(!id.isEmpty() && editor && transcript);
        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);

        const QString supplement = "Fixture rejects this supplement";
        const QString note = "补充未确认（仅本地保留，未自动重发）\n" + supplement;
        QSignalSpy notices(&controller, &Controller::statusMessage);
        editor->setPlainText(supplement);
        controller.steer(id);
        QCOMPARE(controller.runtime(id).steering, supplement);
        if (edited != supplement)
            editor->setPlainText(edited);
        QTRY_VERIFY_WITH_TIMEOUT(controller.runtime(id).steering.isEmpty(), 6000);
        QVERIFY(std::any_of(notices.cbegin(), notices.cend(), [](const auto &args) {
            return args.value(0).toString().contains("Fixture supplement request rejected");
        }));
        QCOMPARE(controller.runtime(id).phase, Phase::Running);
        QCOMPARE(editor->toPlainText(), edited);
        QCOMPARE(controller.thread(id)->draft.text, edited);
        const auto saved = profile.threads().value(id);
        QCOMPARE(saved.draft.text, edited);
        QVERIFY(saved.queued.empty());
        int localCopies = 0;
        for (const auto &message : saved.messages) {
            QVERIFY(message.role != "steer");
            if (message.role == "system" && message.text == note)
                ++localCopies;
        }
        QCOMPARE(localCopies, edited == supplement ? 0 : 1);
        if (edited != supplement)
            QTRY_VERIFY(transcript->toPlainText().contains(note));
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(profile.threads().value(id).draft.text, edited);
    }

    void composerShortcutExplainsTheActualAction()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/composer";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *hint = window.findChild<QLabel *>("composerFootnote");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *queue = window.findChild<QPushButton *>("queueDraft");
        QVERIFY(editor && hint && send && queue);
        const auto submitKey = QKeySequence(Qt::CTRL | Qt::Key_Return).toString(QKeySequence::NativeText);
        controller.setDraft(id, {"activity wait", {}});
        QCOMPARE(hint->text(), submitKey + "  发送");
        QCOMPARE(send->toolTip(), hint->text());
        send->click();
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Running, 6000);

        controller.setDraft(id, {"supplement the active task", {}});
        QCOMPARE(hint->text(), submitKey + "  补充到当前轮");
        QCOMPARE(send->accessibleDescription(), hint->text());
        QVERIFY(send->isEnabled() && queue->isEnabled());

        const auto path = root + "/fixture.txt";
        QFile data(path);
        QVERIFY(data.open(QIODevice::WriteOnly));
        data.close();
        controller.setDraft(id, {"next task with file", {path}});
        QVERIFY(queue->isEnabled() && !send->isEnabled());
        QCOMPARE(hint->text(), "用「排队」发到下一轮");
        QVERIFY(send->toolTip().isEmpty());
        editor->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        QTest::keyClick(editor, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(controller.thread(id)->queued.empty());
        QCOMPARE(controller.thread(id)->draft.files, QStringList{path});
        QCOMPARE(controller.thread(id)->draft.text, "next task with file");
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        queue->click();
        QCOMPARE(controller.thread(id)->queued.files, QStringList{path});
        controller.setDraft(id, {"another unsent task", {path}});
        QVERIFY(!queue->isEnabled() && !send->isEnabled());
        QCOMPARE(hint->text(), "已有下一轮消息，当前草稿未发送");
        controller.stop(id);
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);
        QCOMPARE(hint->text(), submitKey + "  发送");
    }

    void pendingSendAcrossSignIn_data()
    {
        QTest::addColumn<bool>("editText");
        QTest::addColumn<bool>("removeAttachment");
        QTest::newRow("unchanged sends once") << false << false;
        QTest::newRow("text edit needs new confirmation") << true << false;
        QTest::newRow("attachment removal needs new confirmation") << false << true;
        QTest::newRow("text and attachment edited") << true << true;
    }

    void pendingSendAcrossSignIn()
    {
        QFETCH(bool, editText);
        QFETCH(bool, removeAttachment);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/auth";
        QVERIFY(QDir().mkdir(workspace));
        const auto path = root + "/removed-or-confirmed.txt";
        QFile sample(path);
        QVERIFY(sample.open(QIODevice::WriteOnly));
        QCOMPARE(sample.write("synthetic attachment"), qint64(20));
        sample.close();
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *connectButton = window.findChild<QPushButton *>("connectAntigravity");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *hint = window.findChild<QLabel *>("composerFootnote");
        QVERIFY(send && connectButton && editor && hint);
        controller.setDraft(id, {"Original synthetic prompt", {path}});
        QVERIFY(send->isEnabled());
        QTest::mouseClick(send, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::NeedAuth, 5000);
        QCOMPARE(controller.runtime(id).source, SendSource::Composer);
        QCOMPARE(hint->text(), "登录后继续发送未改动的消息");
        QVERIFY(connectButton->toolTip().contains("有改动就需要重新发送"));
        QCOMPARE(connectButton->accessibleDescription(), connectButton->toolTip());
        QVERIFY(!send->isEnabled() && send->toolTip().isEmpty());
        QVERIFY(editor->isEnabled());
        if (editText)
            editor->setPlainText("Revised synthetic prompt");
        const auto expected = editor->toPlainText();
        if (removeAttachment)
            controller.setDraft(id, {expected, {}});
        const auto expectedFiles = removeAttachment ? QStringList{} : QStringList{path};
        const bool changed = editText || removeAttachment;
        QSignalSpy notices(&controller, &Controller::statusMessage);
        QTest::mouseClick(connectButton, Qt::LeftButton);
        if (changed) {
            QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
            QCOMPARE(controller.runtime(id).source, SendSource::None);
            QVERIFY(controller.thread(id)->messages.isEmpty());
            QVERIFY(!QFileInfo::exists(workspace + "/.orbit-attachments"));
            QCOMPARE(controller.thread(id)->draft.text, expected);
            QCOMPARE(controller.thread(id)->draft.files, expectedFiles);
            QVERIFY(std::any_of(notices.cbegin(), notices.cend(), [](const auto &notice) {
                return notice.constFirst().toString().contains("请确认内容后重新发送");
            }));
            QVERIFY(send->isEnabled());
            QTest::mouseClick(send, Qt::LeftButton);
        }
        QTRY_COMPARE_WITH_TIMEOUT(controller.thread(id)->messages.size(), 2, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        const auto &messages = controller.thread(id)->messages;
        QCOMPARE(messages.first().role, "user");
        QCOMPARE(messages.first().text, expected);
        QCOMPARE(messages.first().attachments,
                 removeAttachment ? QStringList{} : QStringList{"removed-or-confirmed.txt"});
        QCOMPARE(messages.last().text, "完成。");
        QVERIFY(controller.thread(id)->draft.empty());
    }

    void composerBoundsInspectionOfRejectedAttachmentSources()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const QString first = root + "/accepted.txt";
        const QString later = root + "/add-separately.txt";
        for (const auto &name : {first, later}) {
            QFile file(name);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setDraft(id, {"Keep the unsent draft", {}});
        auto *frame = window.findChild<QWidget *>("composerCard");
        auto *notice = window.findChild<QLabel *>("attachmentIntakeNoticeText");
        QVERIFY(frame && notice);
        const auto dropPaths = [&](const QList<QUrl> &urls) {
            QMimeData mime;
            mime.setUrls(urls);
            const QPoint position(2, 2);
            QDragEnterEvent enter(position, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(frame, &enter);
            QVERIFY(enter.isAccepted());
            QDropEvent drop(position, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(frame, &drop);
            QVERIFY(drop.isAccepted());
        };
        QList<QUrl> urls{QUrl::fromLocalFile(first)};
        for (int i = 0; i < 63; ++i)
            urls << QUrl::fromLocalFile(root + QString("/missing-%1.txt").arg(i));
        urls << QUrl::fromLocalFile(later);
        dropPaths(urls);
        QCOMPARE(controller.thread(id)->draft.files, QStringList{first});
        QVERIFY(notice->isVisible() && notice->text().contains("最多检查 64 个新来源"));
        QVERIFY(notice->text().contains("已添加 1 项"));
        QVERIFY(notice->text().contains("分批添加"));
        dropPaths({QUrl::fromLocalFile(later)});
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{first, later}));
        QVERIFY(!notice->isVisible());
        QCOMPARE(controller.thread(id)->draft.text, "Keep the unsent draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(later));
    }

    void composerAcceptsFileAndFolderDropsAsCopy()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Project";
        const auto other = root + "/Other project";
        const auto folder = workspace + "/附件 folder";
        const auto file = workspace + "/file [1].txt";
        QVERIFY(QDir().mkpath(folder + "/nested"));
        QVERIFY(QDir().mkpath(other));
        for (const auto &path : {file, folder + "/nested/同名.txt"}) {
            QFile contents(path);
            QVERIFY(contents.open(QIODevice::WriteOnly));
            QCOMPARE(contents.write("fixture"), qint64(7));
        }

        Profile profile(root + "/profile");
        Controller controller(profile);
        const auto capture = qEnvironmentVariable("ORBITE_ATTACHMENT_DROP_SCREENSHOT");
        if (!capture.isEmpty())
            controller.setSetting("reduceMotion", "true");
        applyTheme(capture.isEmpty() ? QString("light") : qEnvironmentVariable("ORBITE_PREVIEW_THEME", "light"));
        Window window(controller);
        if (!capture.isEmpty())
            window.resize(1024, 680);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *frame = window.findChild<QWidget *>("composerCard");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *dropHint = window.findChild<QLabel *>("composerDropFeedback");
        QVERIFY(frame && editor && dropHint);
        editor->setPlainText("Keep the unsent draft");
        bool captured = false;
        auto *attachmentButton = frame->findChild<QPushButton *>("addAttachments");
        QVERIFY(attachmentButton && attachmentButton->isEnabled() && attachmentButton->menu());
        QCOMPARE(attachmentButton->text(), QString("附件"));
        auto *filePicker = attachmentButton->menu()->findChild<QAction *>("chooseAttachmentFiles");
        auto *folderPicker = attachmentButton->menu()->findChild<QAction *>("chooseAttachmentFolder");
        QVERIFY(filePicker && folderPicker);
        QVERIFY(filePicker->isEnabled() && folderPicker->isEnabled());

        const auto verifyDrop = [&](QWidget *target, const QMimeData &mime,
                                   Qt::DropActions actions, bool canCopy) {
            const QPoint point(2, 2);
            const auto before = frame->grab().toImage();
            QVERIFY(!before.isNull());
            QDragEnterEvent enter(point, actions, &mime, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &enter);
            QCOMPARE(enter.isAccepted(), canCopy);
            QCOMPARE(frame->property("attachmentHover").toBool(), canCopy);
            QCOMPARE(dropHint->isVisible(), canCopy);
            if (!canCopy)
                return;
            QCOMPARE(enter.dropAction(), Qt::CopyAction);
            QDragMoveEvent move(point, actions, &mime, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &move);
            QVERIFY(move.isAccepted());
            QCOMPARE(move.dropAction(), Qt::CopyAction);
            // The tint paints at the same size; leaving restores the resting
            // state without touching the draft or requiring a drop.
            const auto hover = frame->grab().toImage();
            QCOMPARE(hover.size(), before.size());
            QCOMPARE(dropHint->text(), "2 项待添加 · 不会发送");
            QCOMPARE(editor->toPlainText(), "Keep the unsent draft");
            if (!capture.isEmpty() && !captured) {
                auto *flip = window.findChild<QWidget *>("pageFlip");
                QTRY_VERIFY(dropHint->isVisible() && (!flip || !flip->isVisible()));
                QTest::qWait(40);
                QVERIFY(dropHint->isVisible() && (!flip || !flip->isVisible()));
                QVERIFY(window.grab().save(capture));
                captured = true;
            }
            const QPoint padding(hover.width() / 2, qRound(4 * hover.devicePixelRatio()));
            QVERIFY(hover.pixelColor(padding) != before.pixelColor(padding));
            QDragLeaveEvent leave;
            QApplication::sendEvent(target, &leave);
            QVERIFY(!frame->property("attachmentHover").toBool());
            QVERIFY(!dropHint->isVisible());
            QCOMPARE(frame->grab().toImage().pixelColor(padding), before.pixelColor(padding));
            QDragEnterEvent reenter(point, actions, &mime, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &reenter);
            QVERIFY(reenter.isAccepted());
            QVERIFY(frame->property("attachmentHover").toBool());
            QDropEvent drop(point, actions, &mime, Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &drop);
            QVERIFY(drop.isAccepted());
            QCOMPARE(drop.dropAction(), Qt::CopyAction);
            QVERIFY(!frame->property("attachmentHover").toBool());
            QVERIFY(!dropHint->isVisible());
        };

        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(file), QUrl::fromLocalFile(folder),
                      QUrl::fromLocalFile(file), QUrl("https://example.test/remote")});
        verifyDrop(frame, mime, Qt::MoveAction, false);
        verifyDrop(editor->viewport(), mime, Qt::MoveAction, false);
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        verifyDrop(frame, mime, Qt::CopyAction | Qt::MoveAction, true);
        const QStringList expected{QFileInfo(file).canonicalFilePath(), QFileInfo(folder).canonicalFilePath()};
        QCOMPARE(controller.thread(id)->draft.files, expected);
        QVERIFY(window.statusBar()->currentMessage().contains("已添加 2 项附件"));
        QVERIFY(!window.statusBar()->currentMessage().contains("已在草稿中"));
        verifyDrop(editor->viewport(), mime, Qt::CopyAction | Qt::MoveAction, true);
        QCOMPARE(controller.thread(id)->draft.files, expected);
        QVERIFY(window.statusBar()->currentMessage().contains("2 项附件已在草稿中"));
        QVERIFY(!window.statusBar()->currentMessage().contains("已添加"));
        QCOMPARE(editor->toPlainText(), "Keep the unsent draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo::exists(file));
        QVERIFY(QFileInfo::exists(folder + "/nested/同名.txt"));

        QMimeData remote;
        remote.setUrls({QUrl("https://example.test/remote")});
        verifyDrop(frame, remote, Qt::CopyAction, false);

        const auto verifyStaleDrop = [&](QWidget *target, bool returnToOriginal) {
            const QPoint point(2, 2);
            QDragEnterEvent enter(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &enter);
            QVERIFY(enter.isAccepted());
            QVERIFY(dropHint->isVisible());

            window.openPath(other);
            const auto otherId = window.currentId();
            QVERIFY(otherId != id);
            if (returnToOriginal)
                window.openPath(workspace);
            QVERIFY(!dropHint->isVisible());
            QDragMoveEvent move(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &move);
            QVERIFY(!move.isAccepted());
            QDropEvent drop(point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &drop);
            QVERIFY(!drop.isAccepted());
            QVERIFY(!dropHint->isVisible());
            QVERIFY(controller.thread(otherId)->draft.empty());
            QCOMPARE(controller.thread(id)->draft.files, expected);
            if (!returnToOriginal)
                window.openPath(workspace);
        };
        verifyStaleDrop(frame, false);
        verifyStaleDrop(editor->viewport(), true);
        QCOMPARE(window.currentId(), id);
        QCOMPARE(editor->toPlainText(), "Keep the unsent draft");
        QCOMPARE(controller.thread(id)->draft.files, expected);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const auto chips = frame->findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(chips.size(), 2);
        auto *fileChip = chips[0];
        auto *folderChip = chips[1];
        QCOMPARE(fileChip->accessibleName(), QString("文件选项：file [1].txt"));
        QCOMPARE(folderChip->accessibleName(), QString("文件夹选项：附件 folder"));
        QVERIFY(!fileChip->icon().isNull() && !folderChip->icon().isNull());
        QVERIFY(fileChip->property("lineIcon") != folderChip->property("lineIcon"));
        auto *folderRemove = folderChip->parentWidget()->findChild<QPushButton *>("removeStagedAttachment");
        QVERIFY(folderRemove);
        QTest::mouseClick(folderRemove, Qt::LeftButton);
        QCOMPARE(controller.thread(id)->draft.files, QStringList{expected.first()});
        QCOMPARE(editor->toPlainText(), "Keep the unsent draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo::exists(folder + "/nested/同名.txt"));
        window.close();
        QCOMPARE(profile.threads().value(id).draft.files, QStringList{expected.first()});
    }

    void failedFolderPreparationStaysWithItsDraftUntilManualRetry()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/project";
        const auto folder = workspace + "/materials";
        const auto other = root + "/another-project";
        QVERIFY(QDir().mkpath(folder) && QDir().mkpath(other));
        const auto source = folder + "/too-large.bin";
        QFile big(source);
        QVERIFY(big.open(QIODevice::WriteOnly));
        QVERIFY(big.resize(AttachmentByteLimit + 1));
        big.close();
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *notice = window.findChild<QLabel *>("connectionNotice");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *home = window.findChild<QPushButton *>("workbenchButton");
        QVERIFY(notice && send && home);
        const auto failureRow = [&]() -> QPushButton * {
            for (auto *row : window.findChildren<QPushButton *>("workbenchAttentionRow")) {
                if (row->isVisible() && row->property("workbenchThreadId").toString() == id)
                    return row;
            }
            return nullptr;
        };
        const Draft draft{"Keep this draft", {folder}};
        controller.setDraft(id, draft);
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        controller.send(id);
        QCOMPARE(controller.runtime(id).phase, Phase::Preparing);
        window.openPath(other);
        QVERIFY(window.currentId() != id);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.runtime(id).preparationError.isEmpty(), 5000);
        QVERIFY(!notice->isVisible() && notice->text().isEmpty());
        QVERIFY(!window.statusBar()->currentMessage().contains("64 MiB"));
        QCOMPARE(controller.thread(id)->draft.text, draft.text);
        QCOMPARE(controller.thread(id)->draft.files, draft.files);
        QVERIFY(controller.thread(id)->messages.isEmpty());

        home->click();
        QTRY_VERIFY(failureRow());
        auto *row = failureRow();
        QVERIFY(row->accessibleName().contains("附件准备失败"));
        QVERIFY(!row->toolTip().contains("too-large.bin"));
        QVERIFY(!row->toolTip().contains(draft.text));
        row->click();
        QCOMPARE(window.currentId(), id);
        QTRY_VERIFY(notice->isVisible());
        QCOMPARE(notice->textFormat(), Qt::PlainText);
        QVERIFY(notice->text().contains("草稿已保留，未发送"));
        QVERIFY(notice->text().contains("64 MiB"));
        QVERIFY(big.open(QIODevice::ReadWrite));
        QVERIFY(big.resize(7));
        big.close();
        QTest::qWait(40);
        // Fixing the source cannot silently resend the previously rejected draft.
        QVERIFY(notice->isVisible() && controller.thread(id)->messages.isEmpty());
        QVERIFY(send->isEnabled());
        send->click();
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        QTRY_COMPARE(controller.thread(id)->messages.size(), 2);
        QVERIFY(!notice->isVisible() && controller.runtime(id).preparationError.isEmpty());
        QVERIFY(controller.thread(id)->draft.empty());
        QCOMPARE(controller.thread(id)->messages.first().text, draft.text);
        home->click();
        QVERIFY(!failureRow());
    }

    void droppingFilesChecksTheDraftByteBudgetBeforeSend()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/project";
        const auto folder = workspace + "/folder";
        QVERIFY(QDir().mkpath(folder));
        const auto existing = workspace + "/existing.bin";
        const auto rejected = workspace + "/over.bin";
        const auto fits = workspace + "/exact.bin";
        const auto makeFile = [](const QString &path, qint64 size) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.resize(size);
        };
        QVERIFY(makeFile(existing, AttachmentByteLimit - 8));
        QVERIFY(makeFile(rejected, 9));
        QVERIFY(makeFile(fits, 8));

        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *frame = window.findChild<QWidget *>("composerCard");
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *notice = window.findChild<QLabel *>("attachmentIntakeNoticeText");
        QVERIFY(frame && input && notice);
        input->setPlainText("Keep this draft");
        const auto dropPaths = [frame](const QList<QUrl> &urls) {
            QMimeData mime;
            mime.setUrls(urls);
            QDragEnterEvent enter(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(frame, &enter);
            QDropEvent drop(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(frame, &drop);
            return enter.isAccepted() && drop.isAccepted();
        };
        QVERIFY(dropPaths({QUrl::fromLocalFile(existing)}));
        QVERIFY(dropPaths({QUrl::fromLocalFile(existing), QUrl::fromLocalFile(rejected),
                           QUrl::fromLocalFile(fits), QUrl::fromLocalFile(folder)}));
        const QStringList expected{QFileInfo(existing).canonicalFilePath(), QFileInfo(fits).canonicalFilePath(),
                                   QFileInfo(folder).canonicalFilePath()};
        QCOMPARE(controller.thread(id)->draft.files, expected);
        QCOMPARE(controller.thread(id)->draft.text, QString("Keep this draft"));
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        QVERIFY(notice->isVisible());
        QVERIFY(notice->text().contains("已添加 2 项"));
        QVERIFY(notice->text().contains("over.bin"));
        QVERIFY(notice->text().contains("总大小会超过 64 MiB"));

        const Draft original{"Keep this draft", {expected.first()}};
        controller.setDraft(id, original);
        QVERIFY(makeFile(existing, AttachmentByteLimit + 1));
        QVERIFY(dropPaths({QUrl::fromLocalFile(fits)}));
        QCOMPARE(controller.thread(id)->draft.files, original.files);
        QVERIFY(notice->isVisible() && notice->text().contains("exact.bin"));

        QVERIFY(makeFile(existing, AttachmentByteLimit - 8));
        QVERIFY(dropPaths({QUrl::fromLocalFile(fits)}));
        const QStringList repaired{expected.first(), expected.at(1)};
        QCOMPARE(controller.thread(id)->draft.files, repaired);
        QCOMPARE(controller.thread(id)->draft.text, original.text);
        QVERIFY(!notice->isVisible());
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
    }

    void oversizedDropKeepsTheValidFileAndTheUnsentDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/project";
        QVERIFY(QDir().mkdir(workspace));
        const auto tooLarge = workspace + "/too-large.bin";
        const auto valid = workspace + "/keep.txt";
        constexpr qint64 limit = 64 * 1024 * 1024;
        QFile big(tooLarge);
        QVERIFY(big.open(QIODevice::WriteOnly));
        QVERIFY(big.resize(limit));
        big.close();
        QCOMPARE(describeAttachment(tooLarge).size, limit);
        QVERIFY(big.open(QIODevice::ReadWrite));
        QVERIFY(big.resize(limit + 1));
        big.close();
        QFile small(valid);
        QVERIFY(small.open(QIODevice::WriteOnly));
        QCOMPARE(small.write("fixture"), qint64(7));
        small.close();
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *frame = window.findChild<QWidget *>("composerCard");
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(frame && editor);
        editor->setPlainText("Draft stays");
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(tooLarge), QUrl::fromLocalFile(valid)});
        QDragEnterEvent enter(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(frame, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(frame, &drop);
        QVERIFY(drop.isAccepted());
        QCOMPARE(controller.thread(id)->draft.files, QStringList{QFileInfo(valid).canonicalFilePath()});
        QCOMPARE(controller.thread(id)->draft.text, "Draft stays");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCOMPARE(controller.runtime(id).phase, Phase::Offline);
        const auto feedback = window.statusBar()->currentMessage();
        QVERIFY(feedback.contains("已添加 1 项附件"));
        QVERIFY(feedback.contains("文件「too-large.bin」超过 64 MiB"));
        auto *notice = window.findChild<QLabel *>("attachmentIntakeNoticeText");
        auto *dismiss = window.findChild<QPushButton *>("dismissAttachmentIntakeNotice");
        QVERIFY(notice && dismiss && notice->isVisible());
        QVERIFY(notice->text().contains("已添加 1 项"));
        QVERIFY(notice->text().contains("文件「too-large.bin」超过 64 MiB"));
        window.statusBar()->clearMessage();
        QVERIFY(notice->isVisible()); // A transient status must not hide the explanation.
        QApplication::setActiveWindow(&window);
        dismiss->setFocus();
        QTest::keyClick(dismiss, Qt::Key_Space);
        QVERIFY(!notice->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(editor));
        QCOMPARE(controller.thread(id)->draft.files, QStringList{QFileInfo(valid).canonicalFilePath()});
        QDragEnterEvent again(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(frame, &again);
        QDropEvent repeat(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(frame, &repeat);
        QVERIFY(notice->isVisible());
        const auto elsewhere = root + "/elsewhere";
        QVERIFY(QDir().mkdir(elsewhere));
        window.openPath(elsewhere);
        QVERIFY(!notice->isVisible());
        QVERIFY(controller.thread(window.currentId())->draft.empty());
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        QVERIFY(!notice->isVisible());
        QCOMPARE(QFileInfo(tooLarge).size(), limit + 1);
        QVERIFY(!QFileInfo::exists(workspace + "/.orbit-attachments"));
        window.close();
        QCOMPARE(profile.threads().value(id).draft.files, QStringList{QFileInfo(valid).canonicalFilePath()});
    }

    void attachmentPickerRemembersOnlyItsWorkspaceAndCannotRetarget()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/workspace";
        const auto other = root + "/other";
        const auto sources = root + "/selected files";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other) && QDir().mkdir(sources));
        const auto file = sources + "/source.txt";
        QFile data(file);
        QVERIFY(data.open(QIODevice::WriteOnly));
        QCOMPARE(data.write("fixture"), 7);
        data.close();
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"first draft", {}});
        auto *choose = window.findChild<QAction *>("chooseAttachmentFiles");
        QVERIFY(choose);
        choose->trigger();
        auto *picker = window.findChild<QFileDialog *>("addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->directory().canonicalPath(), workspace);
        picker->setDirectory(sources);
        picker->selectFile(file);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QCOMPARE(controller.thread(id)->draft.files, QStringList{QFileInfo(file).canonicalFilePath()});
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        choose->trigger();
        picker = window.findChild<QFileDialog *>("addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->directory().canonicalPath(), sources);
        // Simulate queued UI navigation while a chooser is outstanding.
        window.openPath(other);
        const auto second = window.currentId();
        QVERIFY(second != id);
        controller.setDraft(second, {"second draft", {}});
        picker->selectFile(file);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QVERIFY(controller.thread(second)->draft.files.isEmpty());
        QCOMPARE(controller.thread(second)->draft.text, "second draft");
        QCOMPARE(controller.thread(id)->draft.text, "first draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        choose->trigger();
        picker = window.findChild<QFileDialog *>("addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->directory().canonicalPath(), other);
        picker->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(controller.thread(second)->messages.isEmpty());

        const auto alternate = other + "/alternate.txt";
        QFile replacement(alternate);
        QVERIFY(replacement.open(QIODevice::WriteOnly));
        QCOMPARE(replacement.write("alternate"), 9);
        replacement.close();
        const QStringList original{QFileInfo(file).canonicalFilePath()};
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        choose->trigger();
        picker = window.findChild<QFileDialog *>("addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->directory().canonicalPath(), sources);
        auto *replaceWhileAdding = window.findChild<QAction *>("replaceAttachmentFile");
        QVERIFY(replaceWhileAdding);
        replaceWhileAdding->trigger();
        QVERIFY(!window.findChild<QFileDialog *>("replaceAttachmentPicker"));
        QCOMPARE(window.findChild<QFileDialog *>("addAttachmentPicker"), picker);
        window.openPath(other);
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        picker->selectFile(alternate);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QCOMPARE(controller.thread(id)->draft.files, original);
        QVERIFY(window.statusBar()->currentMessage().contains("未添加附件"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        auto *replaceFile = window.findChild<QAction *>("replaceAttachmentFile");
        QVERIFY(replaceFile);
        replaceFile->trigger();
        picker = window.findChild<QFileDialog *>("replaceAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        replaceFile->trigger();
        choose->trigger();
        QVERIFY(!window.findChild<QFileDialog *>("addAttachmentPicker"));
        QCOMPARE(window.findChildren<QFileDialog *>("replaceAttachmentPicker").size(), 1);
        QCOMPARE(window.findChild<QFileDialog *>("replaceAttachmentPicker"), picker);
        window.openPath(other);
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        picker->selectFile(alternate);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QCOMPARE(controller.thread(id)->draft.files, original);
        QCOMPARE(controller.thread(id)->draft.text, "first draft");
        QVERIFY(window.statusBar()->currentMessage().contains("未替换附件"));
        QVERIFY(controller.thread(id)->messages.isEmpty());

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        choose->trigger();
        picker = window.findChild<QFileDialog *>("addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->directory().canonicalPath(), sources);
        picker->reject();
        QVERIFY(QFileInfo::exists(file) && QFileInfo::exists(alternate));
    }

    void attachmentPickerRejectsDraftsMovedThroughTheQueue_data()
    {
        QTest::addColumn<bool>("replace");
        QTest::newRow("late add on a new draft") << false;
        QTest::newRow("late replacement after queue round trip") << true;
    }

    void attachmentPickerRejectsDraftsMovedThroughTheQueue()
    {
        QFETCH(bool, replace);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/picker queue";
        QVERIFY(QDir().mkdir(workspace));
        const auto original = workspace + "/original.txt";
        const auto alternate = workspace + "/alternate.txt";
        for (const auto &path : {original, alternate}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("fixture"), 7);
        }
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Running, 6000);
        const QStringList sources{QFileInfo(original).canonicalFilePath()};
        controller.setDraft(id, {"queued fixture", sources});
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto *action = window.findChild<QAction *>(replace ? "replaceAttachmentFile" : "chooseAttachmentFiles");
        QVERIFY(action);
        action->trigger();
        auto *picker = window.findChild<QFileDialog *>(replace ? "replaceAttachmentPicker" : "addAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        const auto messages = controller.thread(id)->messages.size();
        controller.queueDraft(id);
        QCOMPARE(controller.thread(id)->queued.files, sources);
        if (replace) {
            controller.restoreQueue(id);
            QCOMPARE(controller.thread(id)->draft.files, sources);
        } else {
            controller.setDraft(id, {"new independent draft", {}});
        }
        QCOMPARE(controller.thread(id)->messages.size(), messages);
        picker->selectFile(alternate);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QVERIFY(window.statusBar()->currentMessage().contains(replace ? "未替换附件" : "未添加附件"));
        QCOMPARE(controller.thread(id)->draft.files, replace ? sources : QStringList{});
        QCOMPARE(controller.thread(id)->draft.text, replace ? "queued fixture" : "new independent draft");
        QCOMPARE(controller.thread(id)->queued.files, replace ? QStringList{} : sources);
        QVERIFY(QFileInfo::exists(original) && QFileInfo::exists(alternate));
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        QCOMPARE(controller.thread(id)->messages.size(), messages);
    }

    void attachmentRemovalUndoCannotFollowDraftIntoAndOutOfQueue()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/attachments";
        QVERIFY(QDir().mkdir(workspace));
        QFile source(workspace + "/只留在原草稿.txt");
        QVERIFY(source.open(QIODevice::WriteOnly));
        QCOMPARE(source.write("fixture"), 7);
        source.close();
        const QStringList files{QFileInfo(source).canonicalFilePath()};
        QVERIFY(!files.first().isEmpty());
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *undo = window.findChild<QPushButton *>("undoAttachmentRemoval");
        QVERIFY(!id.isEmpty() && undo);
        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Running, 6000);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(transcript);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
        const auto transcriptSize = controller.thread(id)->messages.size();
        const auto chip = [&]() -> QPushButton * {
            for (auto *button : window.findChildren<QPushButton *>("removeStagedAttachment")) {
                if (button->isVisible())
                    return button;
            }
            return nullptr;
        };
        controller.setDraft(id, {"original queued draft", files});
        QTRY_VERIFY(chip());
        chip()->click();
        QVERIFY(undo->isVisible());
        QCOMPARE(controller.thread(id)->draft.files, QStringList{});
        controller.queueDraft(id);
        QCOMPARE(controller.thread(id)->queued.text, "original queued draft");
        QVERIFY(!undo->isVisible());
        controller.setDraft(id, {"separate unsent draft", {}});
        QVERIFY(!undo->isVisible());
        undo->click(); // Guard against stale activation, not only a hidden button.
        QCOMPARE(controller.thread(id)->draft.text, "separate unsent draft");
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QVERIFY(controller.thread(id)->queued.files.isEmpty());
        controller.setDraft(id, {});
        controller.restoreQueue(id);
        QCOMPARE(controller.thread(id)->draft.text, "original queued draft");
        QVERIFY(!undo->isVisible());
        undo->click();
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QVERIFY(controller.thread(id)->queued.empty());
        QCOMPARE(controller.thread(id)->messages.size(), transcriptSize);
        QVERIFY(QFileInfo(source).isFile());
        controller.stop(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
    }

    void removedAttachmentCanBeRestoredOnlyToItsUnsentDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/source";
        const auto other = root + "/other";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other));
        const auto file = workspace + "/first.txt";
        const auto folder = workspace + "/second";
        QVERIFY(QDir().mkdir(folder));
        QFile data(file);
        QVERIFY(data.open(QIODevice::WriteOnly));
        QCOMPARE(data.write("fixture"), 7);
        data.close();
        const QStringList selected{QFileInfo(file).canonicalFilePath(), QFileInfo(folder).canonicalFilePath()};
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *editor = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *undo = window.findChild<QPushButton *>("undoAttachmentRemoval");
        QVERIFY(editor && undo);
        auto visibleChip = [&](const QString &name) -> QPushButton * {
            for (auto *chip : window.findChildren<QPushButton *>("removeStagedAttachment")) {
                if (chip->isVisible() && chip->accessibleName().contains(name))
                    return chip;
            }
            return nullptr;
        };
        controller.setDraft(id, {"initial draft", selected});
        // QLayout makes newly added children visible on the next event pass.
        QPushButton *first = nullptr;
        QTRY_VERIFY((first = visibleChip("first.txt")) != nullptr);
        first->click();
        QVERIFY(undo->isVisible());
        QCOMPARE(controller.thread(id)->draft.files, QStringList{selected.last()});
        editor->setPlainText("edited after removal");
        undo->click();
        QVERIFY(!undo->isVisible());
        QCOMPARE(controller.thread(id)->draft.files, selected);
        QCOMPARE(controller.thread(id)->draft.text, "edited after removal");

        controller.setDraft(id, {"edited after removal", {selected.first()}});
        QTRY_VERIFY((first = visibleChip("first.txt")) != nullptr);
        first->click();
        QVERIFY(undo->isVisible() && controller.thread(id)->draft.files.isEmpty());
        undo->click();
        QCOMPARE(controller.thread(id)->draft.files, QStringList{selected.first()});

        QTRY_VERIFY((first = visibleChip("first.txt")) != nullptr);
        first->click();
        QVERIFY(undo->isVisible());
        controller.setDraft(id, {"edited after removal", {selected.last()}});
        QVERIFY(!undo->isVisible());
        QPushButton *second = nullptr;
        QTRY_VERIFY((second = visibleChip("second")) != nullptr);
        second->click();
        QVERIFY(undo->isVisible());
        window.openPath(other);
        QVERIFY(!undo->isVisible());
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        QVERIFY(!undo->isVisible());
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo::exists(file) && QFileInfo(folder).isDir());
    }

    void allDraftAttachmentsCanBeRemovedAndRestoredTogether()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/workspace";
        const auto other = root + "/other";
        const auto folder = root + "/资料";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other) && QDir().mkdir(folder));
        const auto file = root + "/example.txt";
        QFile sample(file);
        QVERIFY(sample.open(QIODevice::WriteOnly));
        QCOMPARE(sample.write("kept"), qint64(4));
        sample.close();

        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *clear = window.findChild<QAction *>("clearDraftAttachments");
        auto *undo = window.findChild<QPushButton *>("undoAttachmentRemoval");
        QVERIFY(clear && undo && !clear->isEnabled());
        controller.setDraft(id, {"文字保留", {folder, file}});
        QVERIFY(clear->isEnabled());
        clear->trigger();
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QCOMPARE(controller.thread(id)->draft.text, "文字保留");
        QVERIFY(!clear->isEnabled() && undo->isVisible());
        QVERIFY(undo->text().contains("2 项"));
        QVERIFY(QFileInfo::exists(file) && QDir(folder).exists());
        controller.setDraft(id, {"后来编辑的文字", {}});
        const auto moved = root + "/moved-example.txt";
        QVERIFY(QFile::rename(file, moved));
        undo->click();
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QCOMPARE(controller.thread(id)->draft.text, "后来编辑的文字");
        QVERIFY(undo->isVisible());
        QVERIFY(window.statusBar()->currentMessage().contains("example.txt"));
        QVERIFY(window.statusBar()->currentMessage().contains("重试撤销"));

        QVERIFY(QFile::rename(moved, file));
        undo->click();
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{folder, file}));
        QCOMPARE(controller.thread(id)->draft.text, "后来编辑的文字");
        QVERIFY(!undo->isVisible());
        QVERIFY(sample.open(QIODevice::ReadOnly));
        QCOMPARE(sample.readAll(), QByteArray("kept"));
        sample.close();
        QVERIFY(QDir(folder).exists());

        clear->trigger();
        QVERIFY(undo->isVisible());
        window.openPath(other);
        QVERIFY(!undo->isVisible());
        window.openPath(workspace);
        QVERIFY(!undo->isVisible());
        QVERIFY(controller.thread(id)->draft.files.isEmpty());
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void sameNameAttachmentsCanBeDistinguishedAndRemovedIndependently()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto leftDir = root + "/Left/Shared";
        const auto rightDir = root + "/Right & Co/Shared";
        QVERIFY(QDir().mkpath(leftDir));
        QVERIFY(QDir().mkpath(rightDir));
        const auto left = leftDir + "/README.txt";
        const auto right = rightDir + "/README.txt";
        for (const auto &path : {left, right}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        Profile profile(root + "/profile");
        Controller controller(profile);
        QStringList copiedPaths;
        const auto capture = qEnvironmentVariable("ORBITE_ATTACHMENT_MENU_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "light"));
        Window window(controller, [&](const QString &path) { copiedPaths.append(path); });
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame);
        controller.setDraft(id, {"keep the text", {left, right}});

        const auto chips = frame->findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(chips.size(), 2);
        // The rest of the parent suffix may elide at different DPI/font sizes.
        QVERIFY2(chips[0]->text().startsWith("1 · L"), qPrintable(chips[0]->text()));
        QVERIFY2(chips[1]->text().startsWith("2 · R"), qPrintable(chips[1]->text()));
        QCOMPARE(chips[0]->accessibleName(), "文件选项：" + QDir::toNativeSeparators(left));
        QCOMPARE(chips[1]->accessibleName(), "文件选项：" + QDir::toNativeSeparators(right));
        const auto nativeRight = QDir::toNativeSeparators(right);
        QVERIFY(chips[1]->toolTip().contains(nativeRight.toHtmlEscaped()));
        QVERIFY(!chips[1]->toolTip().contains(nativeRight));
        QVERIFY(chips[1]->toolTip().contains("点击文件名查看附件选项"));
        AttachmentSourceProbe probe;
        QDesktopServices::setUrlHandler("file", &probe, "record");
        const auto resetUrlHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        QPointer<QAction> removedCopyAction;
        for (auto *chip : chips) {
            auto *menu = chip->findChild<QMenu *>("attachmentSourceMenu");
            QVERIFY(menu);
            auto *reveal = menu->findChild<QAction *>("openAttachmentSource");
            auto *copyPath = menu->findChild<QAction *>("copyAttachmentSourcePath");
            QVERIFY(reveal && copyPath && !menu->isVisible());
            const auto actions = menu->actions();
            QCOMPARE(actions.size(), 8);
            QCOMPARE(actions.at(1), reveal);
            QCOMPARE(actions.at(2), copyPath);
            QVERIFY(actions.at(3)->isSeparator());
            QCOMPARE(actions.at(4)->objectName(), "replaceAttachmentFile");
            QCOMPARE(actions.at(5)->objectName(), "replaceAttachmentFolder");
            QVERIFY(actions.at(6)->isSeparator());
            if (chip == chips[1])
                removedCopyAction = copyPath;
            QVERIFY(QMetaObject::invokeMethod(chip, "customContextMenuRequested",
                                              Qt::DirectConnection, Q_ARG(QPoint, chip->rect().center())));
            QTRY_VERIFY(menu->isVisible());
            if (!capture.isEmpty() && chip == chips[0]) {
                menu->setActiveAction(copyPath);
                QCOMPARE(menu->activeAction(), copyPath);
                QVERIFY(menu->grab().save(capture));
            }
            reveal->trigger();
            copyPath->trigger();
            menu->hide();
        }
        QCOMPARE(probe.opened, (QList<QUrl>{QUrl::fromLocalFile(leftDir), QUrl::fromLocalFile(rightDir)}));
        const QStringList expectedCopied{QDir::toNativeSeparators(left), nativeRight};
        QCOMPARE(copiedPaths, expectedCopied);
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{left, right}));
        QCOMPARE(controller.thread(id)->draft.text, "keep the text");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(!QFileInfo::exists(root + "/.orbit-attachments"));
        auto *remove = chips[1]->parentWidget()->findChild<QPushButton *>("removeStagedAttachment");
        const QPointer<QPushButton> retiredRemove(
            chips[0]->parentWidget()->findChild<QPushButton *>("removeStagedAttachment"));
        const QPointer<QAction> retiredReveal(chips[0]->findChild<QAction *>("openAttachmentSource"));
        const QPointer<QAction> retiredPreview(chips[0]->findChild<QAction *>("previewAttachmentText"));
        const QPointer<QAction> retiredReplace(chips[0]->findChild<QAction *>("replaceAttachmentFile"));
        QVERIFY(remove);
        remove->click();
        QVERIFY(removedCopyAction);
        removedCopyAction->trigger();
        QCOMPARE(copiedPaths, expectedCopied);
        // Left is still staged, but its old controls no longer represent
        // the current tray. Trigger them before Qt runs deferred deletion.
        QVERIFY(retiredReveal && retiredPreview && retiredReplace && retiredRemove);
        retiredReveal->trigger();
        QCOMPARE(probe.opened.size(), 2);
        retiredPreview->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentTextPreviewDialog"));
        retiredReplace->trigger();
        QVERIFY(!window.findChild<QFileDialog *>("replaceAttachmentPicker"));
        retiredRemove->click();
        QCOMPARE(controller.thread(id)->draft.files, QStringList{left});
        QCOMPARE(controller.thread(id)->draft.text, "keep the text");
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QFileInfo::exists(left) && QFileInfo::exists(right));

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const auto remaining = frame->findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(remaining.size(), 1);
        QVERIFY(!remaining[0]->text().contains(" · "));
        QCOMPARE(remaining[0]->accessibleName(), "文件选项：README.txt");
        auto *currentReveal = remaining[0]->findChild<QAction *>("openAttachmentSource");
        QVERIFY(currentReveal);
        currentReveal->trigger();
        QCOMPARE(probe.opened.size(), 3);
        QCOMPARE(probe.opened.last(), QUrl::fromLocalFile(leftDir));
    }

    void folderAttachmentOpensItselfButNeverLaunchesAReplacementFile()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir(root).mkdir("Folder"));
        const auto folder = QFileInfo(root + "/Folder").canonicalFilePath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        controller.setDraft(id, {"keep the draft", {folder}});
        auto *action = window.findChild<QAction *>("openAttachmentSource");
        QVERIFY(action);
        QCOMPARE(action->text(), "打开此文件夹");
        AttachmentSourceProbe probe;
        QDesktopServices::setUrlHandler("file", &probe, "record");
        const auto resetUrlHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        action->trigger();
        QCOMPARE(probe.opened, (QList<QUrl>{QUrl::fromLocalFile(folder)}));

        QVERIFY(QDir().rmdir(folder));
        QFile replacement(folder);
        QVERIFY(replacement.open(QIODevice::WriteOnly));
        replacement.close();
        action->trigger();
        QCOMPARE(probe.opened.size(), 1);
        QVERIFY(window.statusBar()->currentMessage().contains("文件夹已移动或变化"));
        QCOMPARE(controller.thread(id)->draft.text, "keep the draft");
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{folder}));
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void attachmentTextPreviewIsLiteralReadOnlyAndBounded()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/preview";
        QVERIFY(QDir().mkdir(workspace));
        const auto path = root + "/样例.html";
        QFile file(path);
        const auto write = [&](const QByteArray &value) {
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            const bool written = file.write(value) == value.size();
            file.close();
            return written;
        };
        const QString literal = "<script>保留原文</script>\n<a href='file:///fixture'>测试</a>";
        QVERIFY(write(QByteArray::fromHex("efbbbf") + literal.toUtf8()));
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.resize(850, 610);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"review the file", {path}});
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame);
        auto *chip = frame->findChild<QPushButton *>("stagedAttachment");
        auto *remove = frame->findChild<QPushButton *>("removeStagedAttachment");
        auto *menu = frame->findChild<QMenu *>("attachmentSourceMenu");
        auto *action = frame->findChild<QAction *>("previewAttachmentText");
        QVERIFY(chip && remove && menu && action);
        QTRY_VERIFY(chip->isVisible() && remove->isVisible() && !chip->geometry().intersects(remove->geometry()));
        QTest::mouseClick(chip, Qt::LeftButton);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{path}));
        menu->hide();
        QTest::keyClick(chip, Qt::Key_Space);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{path}));
        menu->hide();
        QApplication::setActiveWindow(&window);
        chip->setFocus(Qt::TabFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(chip));
        QVERIFY(chip->accessibleDescription().contains("回车预览"));
        QTest::keyClick(chip, Qt::Key_Return);
        auto *dialog = window.findChild<QDialog *>("attachmentTextPreviewDialog");
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!menu->isVisible());
        auto *editor = dialog->findChild<QPlainTextEdit *>("attachmentTextPreview");
        QVERIFY(editor && editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), literal);
        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(chip));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!window.findChild<QDialog *>("attachmentTextPreviewDialog"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray::fromHex("efbbbf") + literal.toUtf8());
        file.close();

        QVERIFY(write(QByteArray(128 * 1024 + 1, 'x')));
        action->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentTextPreviewDialog"));
        QVERIFY(window.statusBar()->currentMessage().contains("128 KB"));
        QVERIFY(write(QByteArray::fromHex("c3")));
        action->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentTextPreviewDialog"));
        QVERIFY(window.statusBar()->currentMessage().contains("UTF-8"));
        QCOMPARE(controller.thread(id)->draft.text, "review the file");
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{path}));
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void commonBuildFilesAndPatchesHaveReadOnlyAttachmentPreview()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/preview";
        QVERIFY(QDir().mkdir(workspace));
        const QByteArray sample = "--- a/CMakeLists.txt\n"
                                  "+++ b/CMakeLists.txt\n"
                                  "@@ -10,2 +10,3 @@\n"
                                  "+ message(STATUS \"Package the Qt workbench and check the desktop startup result\")\n"
                                  "  add_subdirectory(src)\n";
        QStringList paths;
        for (const auto &name : {"changes.PATCH", "config.cmake", "Makefile", "Dockerfile", "Widget.QML",
                                 "layout.hpp", "Notes.swift", "App.tsx", "lib.rs", "setup.ps1", "data.bin"}) {
            QFile file(root + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(sample), qint64(sample.size()));
            paths << QFileInfo(file).canonicalFilePath();
        }
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        const auto capture = qEnvironmentVariable("ORBITE_ATTACHMENT_TEXT_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "light"));
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"review these files", paths});
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame);
        const auto chips = frame->findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(chips.size(), paths.size());
        QAction *patchPreview = nullptr;
        for (auto *chip : chips) {
            const auto path = chip->property("attachmentSourcePath").toString();
            auto *action = chip->findChild<QAction *>("previewAttachmentText");
            QCOMPARE(bool(action), !path.endsWith("/data.bin"));
            if (path == paths.first())
                patchPreview = action;
        }
        QVERIFY(patchPreview);
        patchPreview->trigger();
        auto *dialog = window.findChild<QDialog *>("attachmentTextPreviewDialog");
        QVERIFY(dialog && dialog->isVisible());
        const auto *editor = dialog->findChild<QPlainTextEdit *>("attachmentTextPreview");
        QVERIFY(editor && editor->isReadOnly());
        QCOMPARE(editor->toPlainText(), QString::fromUtf8(sample));
        auto *wrap = dialog->findChild<QCheckBox *>("attachmentTextPreviewWrap");
        QVERIFY(wrap && wrap->isVisible() && !wrap->isChecked());
        QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::NoWrap);
        wrap->setChecked(true);
        QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QCOMPARE(editor->toPlainText(), QString::fromUtf8(sample));
        if (!capture.isEmpty()) {
            QTRY_VERIFY(editor->isVisible() && editor->height() > 200);
            QVERIFY(dialog->grab().save(capture));
        }
        wrap->setChecked(false);
        QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::NoWrap);
        dialog->reject();
        QCOMPARE(controller.thread(id)->draft.files, paths);
        QCOMPARE(controller.thread(id)->draft.text, "review these files");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void attachmentPreviewReturnsFocusAfterTrayRebuild_data()
    {
        QTest::addColumn<bool>("originCollapsed");
        QTest::newRow("same-name-visible") << false;
        QTest::newRow("origin-now-collapsed") << true;
    }

    void attachmentPreviewReturnsFocusAfterTrayRebuild()
    {
        QFETCH(bool, originCollapsed);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        QVERIFY(QDir(root).mkdir("left"));
        QVERIFY(QDir(root).mkdir("right"));
        const auto write = [&](const QString &relative) {
            QFile file(root + "/" + relative);
            if (!file.open(QIODevice::WriteOnly) || file.write(relative.toUtf8()) != relative.toUtf8().size())
                return QString();
            file.close();
            return QFileInfo(file).canonicalFilePath();
        };
        const auto left = write("left/notes.txt");
        const auto right = write("right/notes.txt");
        const auto sibling = write("moved.txt");
        const auto extra1 = write("one.txt");
        const auto extra2 = write("two.txt");
        QVERIFY(!left.isEmpty() && !right.isEmpty() && !sibling.isEmpty() &&
                !extra1.isEmpty() && !extra2.isEmpty());
        Profile profile(root + "/profile");
        Controller controller(profile);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        const auto paths = originCollapsed ? QStringList{left, sibling, extra1, extra2, right}
                                           : QStringList{left, sibling, right, extra1, extra2};
        controller.setDraft(id, {"keep the draft", paths});
        auto *toggle = window.findChild<QPushButton *>("attachmentTrayToggle");
        QVERIFY(toggle);
        QTRY_VERIFY(toggle->isVisible());
        if (originCollapsed)
            toggle->click();
        const auto chipFor = [&](const QString &path) -> QPushButton * {
            for (auto *chip : window.findChildren<QPushButton *>("stagedAttachment")) {
                if (chip->accessibleName().endsWith(QDir::toNativeSeparators(path)))
                    return chip;
            }
            return nullptr;
        };
        const QPointer<QPushButton> origin(chipFor(right));
        QVERIFY(origin && origin->isVisible());
        QApplication::setActiveWindow(&window);
        origin->setFocus(Qt::TabFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(origin.data()));
        QTest::keyClick(origin, Qt::Key_Return);
        auto *dialog = window.findChild<QDialog *>("attachmentTextPreviewDialog");
        QVERIFY(dialog && dialog->isVisible());
        auto *text = dialog->findChild<QPlainTextEdit *>("attachmentTextPreview");
        QVERIFY(text);
        QCOMPARE(text->toPlainText(), "right/notes.txt");

        // Only a different source becomes unavailable. Preserve the exact
        // preview identity even though the old buttons no longer exist.
        QVERIFY(QFile::remove(sibling));
        QEvent activated(QEvent::WindowActivate);
        QCoreApplication::sendEvent(&window, &activated);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(origin.isNull());
        auto *replacement = chipFor(right);
        QVERIFY(replacement && chipFor(left) && replacement != chipFor(left));
        if (originCollapsed)
            toggle->click();
        QCOMPARE(replacement->isVisible(), !originCollapsed);
        const QPointer<QDialog> preview(dialog);
        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_VERIFY(!preview || !preview->isVisible());
        auto *expectedFocus = static_cast<QWidget *>(originCollapsed ? toggle : replacement);
        // The offscreen platform may leave no active top-level widget when the
        // modal closes. First verify the app chose the right focus target.
        QTRY_COMPARE(window.focusWidget(), expectedFocus);
        if (!window.isActiveWindow() && QGuiApplication::platformName() == "offscreen")
            QApplication::setActiveWindow(&window);
        QTRY_COMPARE(QApplication::focusWidget(), expectedFocus);
        QCOMPARE(controller.thread(id)->draft.files, paths);
        QCOMPARE(controller.thread(id)->draft.text, "keep the draft");
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void attachmentImagePreviewRendersBoundedLocalImages_data()
    {
        QTest::addColumn<QString>("extension");
        QTest::addColumn<QByteArray>("format");
        QTest::newRow("PNG") << QString("PNG") << QByteArray("PNG");
        QTest::newRow("JPEG") << QString("jpeg") << QByteArray("JPEG");
    }

    void attachmentImagePreviewRendersBoundedLocalImages()
    {
        QFETCH(QString, extension);
        QFETCH(QByteArray, format);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/preview";
        QVERIFY(QDir().mkdir(workspace));
        const auto path = root + "/截图." + extension;
        QImage image(720, 360, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path, format.constData()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto original = file.readAll();
        file.close();

        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.resize(850, 610);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        controller.setDraft(id, {"check this screenshot", {path}});
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame);
        auto *chip = frame->findChild<QPushButton *>("stagedAttachment");
        auto *menu = frame->findChild<QMenu *>("attachmentSourceMenu");
        auto *preview = frame->findChild<QAction *>("previewAttachmentImage");
        QVERIFY(chip && menu && preview);
        QVERIFY(!frame->findChild<QAction *>("previewAttachmentText"));
        QTRY_VERIFY(chip->isVisible());
        QTest::mouseClick(chip, Qt::LeftButton);
        QTRY_VERIFY(menu->isVisible());
        menu->hide();
        preview->trigger();
        auto *dialog = window.findChild<QDialog *>("attachmentImagePreviewDialog");
        QVERIFY(dialog && dialog->isVisible());
        auto *surface = dialog->findChild<QWidget *>("attachmentImagePreview");
        auto *scroll = dialog->findChild<QScrollArea *>("attachmentImageScroll");
        auto *fit = dialog->findChild<QPushButton *>("attachmentImageFit");
        auto *actual = dialog->findChild<QPushButton *>("attachmentImageActual");
        QVERIFY(surface && scroll && fit && actual);
        QVERIFY(fit->isChecked() && !actual->isChecked());
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        const auto thumbnail = surface->grab().toImage();
        QVERIFY(!thumbnail.isNull());
        const auto pixel = thumbnail.pixelColor(thumbnail.width() / 2, thumbnail.height() / 2);
        QVERIFY(pixel.red() > 245 && pixel.green() < 10 && pixel.blue() < 10);
        dialog->resize(dialog->minimumSize());
        QTest::keyClick(actual, Qt::Key_Space);
        QTRY_COMPARE(surface->size(), image.size() / surface->devicePixelRatioF());
        QVERIFY(actual->isChecked() && !fit->isChecked());
        QTRY_VERIFY(scroll->horizontalScrollBar()->maximum() > 0);
        scroll->horizontalScrollBar()->setValue(scroll->horizontalScrollBar()->maximum());
        QTest::keyClick(fit, Qt::Key_Space);
        QTRY_COMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        QVERIFY(fit->isChecked() && !actual->isChecked());
        dialog->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), original);
        file.close();

        if (format == "PNG") {
            QImage uhd(3840, 2160, QImage::Format_RGB32);
            uhd.fill(Qt::white);
            uhd.setPixelColor(3839, 2159, Qt::red);
            QVERIFY(uhd.save(path, "PNG"));
            preview->trigger();
            auto *uhdDialog = window.findChild<QDialog *>("attachmentImagePreviewDialog");
            QVERIFY(uhdDialog && uhdDialog->isVisible());
            auto *uhdActual = uhdDialog->findChild<QPushButton *>("attachmentImageActual");
            auto *uhdScroll = uhdDialog->findChild<QScrollArea *>("attachmentImageScroll");
            QVERIFY(uhdActual && uhdScroll);
            uhdActual->click();
            QTRY_VERIFY(uhdScroll->verticalScrollBar()->maximum() > 0);
            auto *h = uhdScroll->horizontalScrollBar();
            auto *v = uhdScroll->verticalScrollBar();
            h->setValue(h->maximum());
            v->setValue(v->maximum());
            QTRY_COMPARE(h->value(), h->maximum());
            QTRY_COMPARE(v->value(), v->maximum());
            uhdDialog->reject();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }

        QImage wide(4097, 1, QImage::Format_RGB32);
        wide.fill(Qt::red);
        QVERIFY(wide.save(path, format.constData()));
        preview->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentImagePreviewDialog"));
        QVERIFY(window.statusBar()->currentMessage().contains("尺寸过大"));

        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("not an image"), qint64(12));
        file.close();
        preview->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentImagePreviewDialog"));
        QVERIFY(window.statusBar()->currentMessage().contains("无法预览"));

        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.resize(8 * 1024 * 1024 + 1));
        file.close();
        preview->trigger();
        QVERIFY(!window.findChild<QDialog *>("attachmentImagePreviewDialog"));
        QVERIFY(window.statusBar()->currentMessage().contains("8 MB"));
        QCOMPARE(controller.thread(id)->draft.text, "check this screenshot");
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{path}));
        QVERIFY(controller.thread(id)->messages.isEmpty());
    }

    void movedAttachmentCanBeReplacedWithoutLosingTheDraft()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/project";
        const auto left = root + "/资料一/source.txt";
        const auto right = root + "/资料二/source.txt";
        const auto moved = root + "/移动后/source.txt";
        QVERIFY(QDir().mkpath(project));
        QVERIFY(QDir().mkpath(QFileInfo(moved).absolutePath()));
        for (const auto &entry : QList<QPair<QString, QByteArray>>{
                 {left, "left-original"}, {right, "right-recovered"}}) {
            QVERIFY(QDir().mkpath(QFileInfo(entry.first).absolutePath()));
            QFile file(entry.first);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(entry.second), qint64(entry.second.size()));
        }
        Profile profile(root + "/profile");
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(project);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.connectThread(id);
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
        const QString prompt = "Read recovered fixture attachments";
        controller.setDraft(id, {prompt, {left, right}});
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame && send && send->isEnabled());
        QVERIFY(QFile::rename(right, moved));
        const auto refreshOnReturn = [&] {
            QEvent activated(QEvent::WindowActivate);
            QCoreApplication::sendEvent(&window, &activated);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            return frame->findChildren<QPushButton *>("stagedAttachment");
        };
        auto rechecked = refreshOnReturn();
        QCOMPARE(rechecked.size(), 2);
        QVERIFY(!rechecked[0]->property("staleAttachment").toBool());
        QVERIFY(rechecked[1]->property("staleAttachment").toBool());
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{left, right}));
        QCOMPARE(controller.thread(id)->draft.text, prompt);
        QVERIFY(controller.thread(id)->messages.isEmpty());

        QVERIFY(QFile::rename(moved, right));
        rechecked = refreshOnReturn();
        QCOMPARE(rechecked.size(), 2);
        QVERIFY(!rechecked[1]->property("staleAttachment").toBool());
        QVERIFY(QFile::rename(right, moved));

        auto *preparation = window.findChild<QLabel *>("connectionNotice");
        QVERIFY(preparation);
        QTest::mouseClick(send, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(preparation->isVisible() &&
                                 preparation->text().contains("无法添加此附件"), 6000);
        QVERIFY(preparation->text().contains("草稿已保留，未发送"));
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{left, right}));
        QCOMPARE(controller.thread(id)->draft.text, prompt);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QVERIFY(QDir(project + "/.orbit-attachments").entryList({"turn-*"}, QDir::Dirs).isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const auto chips = frame->findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(chips.size(), 2);
        QVERIFY(!chips[0]->property("staleAttachment").toBool());
        QVERIFY(chips[1]->property("staleAttachment").toBool());
        QVERIFY(chips[1]->accessibleName().contains(QDir::toNativeSeparators(right)));
        auto *chooseFile = chips[1]->findChild<QAction *>("replaceAttachmentFile");
        auto *chooseFolder = chips[1]->findChild<QAction *>("replaceAttachmentFolder");
        QVERIFY(chooseFile && chooseFolder);
        chooseFolder->trigger();
        auto *picker = window.findChild<QFileDialog *>("replaceAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->fileMode(), QFileDialog::Directory);
        picker->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{left, right}));

        // This file is legal on its own, but cannot fit alongside the left one.
        const auto tooLargeTogether = root + "/over-budget.bin";
        {
            QFile file(tooLargeTogether);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.resize(AttachmentByteLimit));
        }
        chooseFile->trigger();
        picker = window.findChild<QFileDialog *>("replaceAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->fileMode(), QFileDialog::ExistingFile);
        picker->selectFile(tooLargeTogether);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(controller.thread(id)->draft.files, (QStringList{left, right}));
        QCOMPARE(controller.thread(id)->draft.text, prompt);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        auto *budgetNotice = window.findChild<QLabel *>("attachmentIntakeNoticeText");
        QVERIFY(budgetNotice && budgetNotice->isVisible());
        QVERIFY(budgetNotice->text().contains("64 MiB"));
        QVERIFY(budgetNotice->text().contains("原附件已保留"));

        chooseFile->trigger();
        picker = window.findChild<QFileDialog *>("replaceAttachmentPicker");
        QVERIFY(picker && picker->isVisible());
        picker->selectFile(moved);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection));
        QTRY_COMPARE(controller.thread(id)->draft.files,
                     (QStringList{left, QFileInfo(moved).canonicalFilePath()}));
        QVERIFY(!budgetNotice->isVisible());
        QCOMPARE(controller.thread(id)->draft.text, prompt);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(send->isEnabled());
        QTest::mouseClick(send, Qt::LeftButton);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(transcript);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("left-original | right-recovered"), 9000);
        QVERIFY(controller.thread(id)->draft.empty());
        QVERIFY(QFileInfo::exists(left) && QFileInfo::exists(moved) && !QFileInfo::exists(right));
        controller.stopAll();

        // Use a new controller to reload the on-disk record, then move the original again.
        auto reloaded = profile.threads().value(id);
        const auto sent = reloaded.messages.first();
        QCOMPARE(sent.attachments, (QStringList{"source.txt", "source.txt"}));
        QVERIFY(sent.attachmentBatch.startsWith(project + "/.orbit-attachments/turn-"));
        QVERIFY(QFile::rename(moved, right));
        {
            QFile staged(sent.attachmentBatch + "/2/source.txt");
            QVERIFY(staged.open(QIODevice::ReadOnly));
            QCOMPARE(staged.readAll(), QByteArray("right-recovered"));
        }
        reloaded.messages.append({"user", "Imported note", {"old-file.txt"}, {}});
        profile.save(reloaded);
        Controller reopened(profile, fixture);
        Window reopenedWindow(reopened);
        reopenedWindow.show();
        reopenedWindow.openPath(project);
        QCOMPARE(reopenedWindow.currentId(), id);
        auto *history = reopenedWindow.findChild<QTextBrowser *>("transcript");
        QVERIFY(history);
        QTRY_VERIFY(history->toPlainText().contains("查看本轮副本"));
        QVERIFY(history->toPlainText().contains("old-file.txt"));
        QSet<QUrl> links;
        for (auto block = history->document()->begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto fragment = it.fragment();
                if (fragment.charFormat().anchorHref().startsWith("orbite:attachment-"))
                    links.insert(QUrl(fragment.charFormat().anchorHref()));
            }
        }
        QCOMPARE(links.size(), 1);
        const auto link = *links.constBegin();
        QVERIFY(link.isValid() && !link.isEmpty());
        AttachmentSourceProbe probe;
        QDesktopServices::setUrlHandler("file", &probe, "record");
        const auto resetUrlHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        history->anchorClicked(QUrl("orbite:attachment-forged"));
        QVERIFY(probe.opened.isEmpty());
        history->anchorClicked(link);
        QCOMPARE(probe.opened, (QList<QUrl>{QUrl::fromLocalFile(sent.attachmentBatch)}));
        const auto foreign = root + "/.orbit-attachments/turn-123abc";
        QVERIFY(QDir().mkpath(foreign));
        QVERIFY(reopened.retainedAttachmentDirectory(id, foreign).isEmpty());

        QVERIFY(QDir(sent.attachmentBatch).removeRecursively());
        history->anchorClicked(link);
        QCOMPARE(probe.opened.size(), 1);
        QVERIFY(reopenedWindow.statusBar()->currentMessage().contains("副本目录已不可用"));
        QTRY_VERIFY(history->toPlainText().contains("副本已不可用"));
        QVERIFY(!history->toPlainText().contains("查看本轮副本"));
        history->anchorClicked(link);
        QCOMPARE(probe.opened.size(), 1);

        Window afterRemoval(reopened);
        afterRemoval.show();
        afterRemoval.openPath(project);
        QCOMPARE(afterRemoval.currentId(), id);
        auto *missingHistory = afterRemoval.findChild<QTextBrowser *>("transcript");
        QVERIFY(missingHistory);
        QTRY_VERIFY(missingHistory->toPlainText().contains("副本已不可用"));
        QVERIFY(!missingHistory->toPlainText().contains("查看本轮副本"));
        QVERIFY(missingHistory->toPlainText().contains("source.txt"));
        QVERIFY(QFileInfo::exists(right));
        QVERIFY(reopened.thread(id)->draft.empty());
    }

    void transcriptCopyUsesTheExactSelectedMessageAndRejectsStaleMenus()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto other = root + "/other";
        QVERIFY(QDir().mkdir(other));
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread thread;
        thread.id = "reply-source";
        thread.project = "project";
        thread.title = "Copy fixture";
        thread.draft.text = "unchanged draft";
        const QString earlier = "早先回复 🐋\n\n```cpp\n  return 0;\n```\n\n[文档](https://example.test/docs)\n";
        const QString prompt = "检查测试 📝\n  **保留字面格式**  ";
        const QString supplement = "这是补充，不是回复。";
        thread.messages.append({"user", prompt, {"只显示名称的附件.txt"}, {}});
        thread.messages.append({"steer", supplement, {}, {}});
        thread.messages.append({"assistant", earlier, {}, {}});
        thread.messages.append({"user", "再检查一次", {}, {}});
        thread.messages.append({"assistant", "不要复制这条较新的回复。", {}, {}});
        profile.save(thread);
        profile.save(Project{"second-project", other});
        Thread second;
        second.id = "reply-destination";
        second.project = "second-project";
        second.messages.append({"assistant", "另一个会话的回复。", {}, {}});
        profile.save(second);
        profile.setSetting("selected", thread.id);
        profile.setSetting("reduceMotion", "true");
        Controller controller(profile);
        QStringList copied;
        Window window(controller, [&](const QString &text) { copied.append(text); });
        window.show();
        auto *view = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(view);
        QTRY_VERIFY(view->toPlainText().contains("早先回复"));
        const auto actionAt = [&](const QString &phrase, const QString &name) -> QAction * {
            auto at = view->document()->find(phrase);
            if (at.isNull())
                return nullptr;
            at.setPosition(at.selectionStart() + 1);
            view->setTextCursor(at);
            view->ensureCursorVisible();
            view->customContextMenuRequested(view->cursorRect(at).center());
            const auto menus = view->findChildren<QMenu *>("transcriptContextMenu");
            if (menus.isEmpty())
                return nullptr;
            return menus.last()->findChild<QAction *>(name);
        };

        auto *action = actionAt("早先回复", "copyReplyMarkdown");
        QVERIFY(action);
        QCOMPARE(action->text(), "复制回复 Markdown");
        action->trigger();
        QCOMPARE(copied, QStringList{earlier});
        auto *menu = qobject_cast<QMenu *>(action->parent());
        QVERIFY(menu);
        auto *plain = menu->findChild<QAction *>("copyReplyPlainText");
        QVERIFY(plain);
        QCOMPARE(plain->text(), "复制回复纯文本");
        plain->trigger();
        QCOMPARE(copied.size(), 2);
        const auto rendered = copied.last();
        QVERIFY(rendered.contains("早先回复 🐋"));
        QVERIFY(rendered.contains("return 0;"));
        QVERIFY(rendered.contains("文档"));
        QVERIFY(!rendered.contains("```"));
        QVERIFY(!rendered.contains("https://example.test"));
        QVERIFY(!rendered.contains("不要复制"));
        menu->hide();
        QTRY_VERIFY(view->findChildren<QMenu *>("transcriptContextMenu").isEmpty());

        QVERIFY(!actionAt("只显示名称的附件.txt", "copyOwnTranscriptMessage"));
        const auto menus = view->findChildren<QMenu *>("transcriptContextMenu");
        QCOMPARE(menus.size(), 1);
        menus.last()->hide();
        QTRY_VERIFY(view->findChildren<QMenu *>("transcriptContextMenu").isEmpty());
        for (const auto &sample : {qMakePair(QString("检查测试"), prompt),
                                   qMakePair(QString("这是补充"), supplement)}) {
            auto *own = actionAt(sample.first, "copyOwnTranscriptMessage");
            QVERIFY(own);
            QCOMPARE(own->text(), "复制我的消息");
            own->trigger();
            QCOMPARE(copied.last(), sample.second);
            auto *ownMenu = qobject_cast<QMenu *>(own->parent());
            QVERIFY(ownMenu && !ownMenu->findChild<QAction *>("copyReplyMarkdown"));
            ownMenu->hide();
            QTRY_VERIFY(view->findChildren<QMenu *>("transcriptContextMenu").isEmpty());
        }
        const QPointer<QAction> staleOwn(actionAt("检查测试", "copyOwnTranscriptMessage"));
        QVERIFY(staleOwn);
        const QPointer<QMenu> staleOwnMenu(qobject_cast<QMenu *>(staleOwn->parent()));
        QVERIFY(staleOwnMenu);
        window.openPath(other);
        QCOMPARE(window.currentId(), second.id);
        QVERIFY(staleOwn);
        staleOwn->trigger();
        QCOMPARE(copied, (QStringList{earlier, rendered, prompt, supplement}));
        if (staleOwnMenu && staleOwnMenu->isVisible())
            staleOwnMenu->hide();
        QTRY_VERIFY(view->findChildren<QMenu *>("transcriptContextMenu").isEmpty());
        QTRY_VERIFY(view->toPlainText().contains("另一个会话的回复"));
        window.openPath(root);
        QTRY_VERIFY(view->toPlainText().contains("较新的回复"));
        action = actionAt("较新的回复", "copyReplyMarkdown");
        QVERIFY(action);
        menu = qobject_cast<QMenu *>(action->parent());
        QVERIFY(menu);
        plain = menu->findChild<QAction *>("copyReplyPlainText");
        QVERIFY(plain);
        window.openPath(other);
        QCOMPARE(window.currentId(), second.id);
        QVERIFY(view->isVisible());
        QVERIFY(!view->toPlainText().contains("早先回复"));
        QVERIFY(!view->toPlainText().contains("较新的回复"));
        action->trigger();
        plain->trigger();
        QCOMPARE(copied, (QStringList{earlier, rendered, prompt, supplement}));
        QTRY_VERIFY(view->toPlainText().contains("另一个会话的回复"));
        window.openPath(root);
        QCOMPARE(window.currentId(), thread.id);
        QVERIFY(!view->toPlainText().contains("另一个会话的回复"));
        QTRY_VERIFY(view->toPlainText().contains("早先回复"));
        QCOMPARE(controller.thread(thread.id)->draft.text, thread.draft.text);
        QCOMPARE(controller.thread(thread.id)->messages.size(), 5);
        QVERIFY(!controller.busy());
    }

    void transcriptTypographyKeepsCodeAndProseReadable()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"project", root});
        Thread thread;
        thread.id = "typography";
        thread.project = "project";
        thread.title = "检查构建输出";
        const QString code = "cmake --build build --target orbite_desktop_tests";
        thread.messages.append({"user", "帮我核对 Qt 测试包的构建步骤，并告诉我从哪里看测试结果。",
                                {"构建结果.png"}, {}, {}, 0, 0, 1});
        const QJsonArray tools{
            QJsonObject{{"toolCallId", "build"}, {"title", "读取构建记录"}, {"status", "completed"}}
        };
        thread.messages.append({"assistant",
            "### 本地构建\n\n先构建测试目标，再运行桌面测试。以下命令不会修改项目源码。\n\n"
            "```sh\n" + code + "\nctest --test-dir build --output-on-failure\n```\n\n"
            "- 一般测试结果会显示在终端中。\n- 失败时，先看第一条错误。\n", {}, tools});
        profile.save(thread);
        profile.setSetting("selected", thread.id);
        profile.setSetting("reduceMotion", "true");
        const auto capture = qEnvironmentVariable("ORBITE_TYPE_SCREENSHOT");
        if (!capture.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Controller controller(profile);
        Window window(controller);
        window.resize(1080, 760);
        window.show();
        auto *view = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(view);
        QTRY_VERIFY(view->toPlainText().contains(code));
        const auto codeHit = view->document()->find(code);
        QVERIFY(!codeHit.isNull());
        const auto format = codeHit.blockFormat();
        QVERIFY(format.hasProperty(QTextFormat::BlockCodeLanguage));
        QCOMPARE(format.background().color(), colors().codeSurface);
        QVERIFY(!format.nonBreakableLines());
        QCOMPARE(codeHit.selectedText(), code);
        const auto prose = view->document()->find("先构建测试目标");
        QVERIFY(!prose.isNull());
        QCOMPARE(prose.blockFormat().lineHeight(), qreal(120));
        QVERIFY(!prose.blockFormat().hasProperty(QTextFormat::BlockCodeLanguage));
        auto replyHeading = view->document()->find("Antigravity");
        auto prompt = view->document()->find("帮我核对 Qt");
        QVERIFY(!replyHeading.isNull() && !prompt.isNull());
        QCOMPARE(replyHeading.blockFormat().leftMargin(), qreal(12));
        QCOMPARE(prose.blockFormat().leftMargin(), qreal(12));
        QCOMPARE(prompt.blockFormat().leftMargin(), qreal(12));
        QCOMPARE(prompt.currentFrame(), view->document()->rootFrame());
        QVERIFY(!prompt.blockFormat().hasProperty(QTextFormat::BackgroundBrush));
        const auto receipt = view->document()->find("仅附文件链接");
        auto activity = view->document()->find("1 项工具操作");
        QVERIFY(!receipt.isNull() && !activity.isNull());
        QCOMPARE(receipt.blockFormat().leftMargin(), qreal(12));
        QCOMPARE(activity.blockFormat().leftMargin(), qreal(12));
        QVERIFY(prompt.position() < receipt.position());
        QVERIFY(receipt.position() < replyHeading.position());
        QVERIFY(replyHeading.position() < activity.position());
        QVERIFY(activity.position() < prose.position());
        prompt.setPosition(prompt.selectionStart());
        replyHeading.setPosition(replyHeading.selectionStart());
        QVERIFY(qAbs(view->cursorRect(prompt).left() -
                     view->cursorRect(replyHeading).left()) <= 2);
        QVERIFY(view->toPlainText().contains("失败时，先看第一条错误。"));
        if (!capture.isEmpty()) {
            QVERIFY(window.grab().save(capture));
            const QFileInfo info(capture);
            window.resize(850, 630);
            QTRY_COMPARE(window.size(), QSize(850, 630));
            QCoreApplication::processEvents();
            view->verticalScrollBar()->setValue(0);
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + "-compact.png")));
        }
    }

    void transcriptCanReturnToLiveOutputWithoutMovingHistory()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/story";
        const auto other = root + "/other";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        QString id;
        {
            Controller seed(profile, fixture);
            const auto project = seed.openProject(workspace);
            id = seed.newThread(project);
            auto thread = *seed.thread(id);
            for (int i = 0; i < 25; ++i) {
                thread.messages.append({"user", QString("检查工作区中的第 %1 项工作").arg(i + 1), {}, {}});
                thread.messages.append({"assistant", "已检查相关文件。没有修改工作区。", {}, {}});
            }
            profile.save(thread);
        }
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        const auto preview = qEnvironmentVariable("ORBITE_HISTORY_SCREENSHOT");
        if (!preview.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.show();
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        auto *latest = window.findChild<QPushButton *>("transcriptLatest");
        QVERIFY(transcript && latest);
        auto *scroll = transcript->verticalScrollBar();
        QTRY_VERIFY(scroll->maximum() > 200);
        QCOMPARE(scroll->value(), scroll->maximum());
        QVERIFY(!latest->isVisible());
        const int reading = scroll->maximum() / 3;
        scroll->setValue(reading);
        QVERIFY(latest->isVisible());
        QVERIFY(transcript->viewport()->rect().contains(latest->geometry()));

        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
        QCOMPARE(scroll->value(), reading);
        QVERIFY(latest->isVisible());
        if (!preview.isEmpty())
            QVERIFY(window.grab().save(preview));
        QTest::mouseClick(latest, Qt::LeftButton);
        QCOMPARE(scroll->value(), scroll->maximum());
        QVERIFY(!latest->isVisible());

        controller.setDraft(id, {"a follow-up on live output", {}});
        controller.steer(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("收到补充"), 6000);
        QCOMPARE(scroll->value(), scroll->maximum());
        QVERIFY(!latest->isVisible());
        controller.stop(id);
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);
        scroll->setValue(0);
        QVERIFY(latest->isVisible());
        window.openPath(other);
        QVERIFY(!latest->isVisible());
        window.openPath(workspace);
        QTRY_COMPARE(scroll->value(), scroll->maximum());
        QVERIFY(!latest->isVisible());
    }

    void longTranscriptKeepsTheSameMessageWhenLoadingEarlierHistory()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/long-history";
        QVERIFY(QDir().mkdir(workspace));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        QString id;
        {
            Controller seed(profile, fixture);
            const auto project = seed.openProject(workspace);
            id = seed.newThread(project);
            auto thread = *seed.thread(id);
            for (int i = 1; i <= 70; ++i) {
                thread.messages.append({"user", QString("Historical marker [%1]").arg(i), {}, {}});
                thread.messages.append({"assistant", "A completed check.", {}, {}});
            }
            profile.save(thread);
        }
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        Window window(controller);
        window.show();
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        auto *latest = window.findChild<QPushButton *>("transcriptLatest");
        QVERIFY(transcript && latest);
        auto *scroll = transcript->verticalScrollBar();
        QTRY_VERIFY(transcript->toPlainText().contains("显示更早的消息"));
        scroll->setValue(0);
        const auto marker = QString("Historical marker [11]");
        const auto yFor = [&](const QString &text) {
            const auto found = transcript->document()->find(text);
            return found.isNull() ? -99999 : transcript->cursorRect(found).top();
        };
        const int before = yFor(marker);
        QVERIFY(before >= 0 && before < transcript->viewport()->height());
        QVERIFY(yFor("Historical marker [10]") < 0);

        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("Later fixture answer"), 6000);
        QCOMPARE(yFor(marker), before);
        QVERIFY(latest->isVisible());

        transcript->anchorClicked(QUrl("orbite:older"));
        QVERIFY(!transcript->toPlainText().contains("显示更早的消息"));
        QVERIFY(transcript->toPlainText().contains("Historical marker [1]"));
        QVERIFY(scroll->value() > 0);
        // Real message geometry, not just the scrollbar value, is the anchor.
        QVERIFY(qAbs(yFor(marker) - before) <= 4);
        QVERIFY(latest->isVisible());
        QTest::mouseClick(latest, Qt::LeftButton);
        QCOMPARE(scroll->value(), scroll->maximum());
        QVERIFY(!latest->isVisible());
        controller.setDraft(id, {"follow the newest output", {}});
        controller.steer(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("收到补充"), 6000);
        QCOMPARE(scroll->value(), scroll->maximum());
        controller.stop(id);
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);
    }

    void transcriptToolLinkScopesActivityToOneReply()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/source";
        const auto other = root + "/other";
        QVERIFY(QDir().mkdir(workspace) && QDir().mkdir(other));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        const auto preview = qEnvironmentVariable("ORBITE_ACTIVITY_SCREENSHOT");
        if (!preview.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        if (preview.isEmpty())
            window.resize(850, 620);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(workspace);
        const auto id = window.currentId();
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        auto *activity = window.findChild<QTextBrowser *>("activityText");
        auto *scope = window.findChild<QLabel *>("activityScope");
        auto *showAll = window.findChild<QPushButton *>("activityShowAll");
        QVERIFY(transcript && activity && scope && showAll);
        const auto links = [&] {
            QList<QUrl> found;
            for (auto block = transcript->document()->begin(); block.isValid(); block = block.next()) {
                for (auto it = block.begin(); !it.atEnd(); ++it) {
                    const auto href = it.fragment().charFormat().anchorHref();
                    if (href.startsWith("orbite:activity-") && !found.contains(QUrl(href)))
                        found.append(QUrl(href));
                }
            }
            return found;
        };
        controller.setDraft(id, {"activity first", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(links().size(), 1, 6000);
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);
        const QString failedSummary = "2 项工具操作 · 失败 1";
        QTRY_VERIFY(transcript->toPlainText().contains(failedSummary));
        QVERIFY(transcript->toPlainText().indexOf(failedSummary) <
                transcript->toPlainText().indexOf("Earlier fixture answer"));
        controller.setDraft(id, {"activity wait", {}});
        controller.send(id);
        QTRY_COMPARE_WITH_TIMEOUT(links().size(), 2, 6000);
        QTRY_VERIFY(transcript->toPlainText().contains("1 项工具操作 · 执行中 1"));
        const auto initial = links();
        QVERIFY(!activity->isVisible());
        transcript->anchorClicked(QUrl("orbite:activity-forged"));
        QVERIFY(!activity->isVisible());
        transcript->moveCursor(QTextCursor::Start);
        transcript->setFocus(Qt::OtherFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(transcript));
        QTest::keyClick(transcript, Qt::Key_Tab);
        QTest::keyClick(transcript, Qt::Key_Return);
        QTRY_VERIFY(activity->isVisible() && showAll->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(activity));
        QCOMPARE(scope->text(), "第 1 轮 · 工具操作");
        QTest::keyClick(activity, Qt::Key_Escape);
        QTRY_VERIFY(!activity->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(transcript));
        QVERIFY(controller.thread(id)->draft.text.isEmpty());
        transcript->moveCursor(QTextCursor::Start);
        QTest::keyClick(transcript, Qt::Key_Tab);
        QTest::keyClick(transcript, Qt::Key_Return);
        QTRY_VERIFY(activity->isVisible() && showAll->isVisible());
        QCOMPARE(scope->text(), "第 1 轮 · 工具操作");
        QCOMPARE(activity->toPlainText(), "完成  ·  Earlier fixture tool\n失败  ·  Earlier fixture check");

        const auto statusStyle = activity->document()->begin().begin().fragment().charFormat();
        QCOMPARE(statusStyle.fontWeight(), int(QFont::DemiBold));
        QVERIFY(!statusStyle.isAnchor());

        controller.setDraft(id, {"steering text", {}});
        controller.steer(id);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("steering text"), 6000);
        QCOMPARE(scope->text(), "第 1 轮 · 工具操作");
        QCOMPARE(activity->toPlainText(), "完成  ·  Earlier fixture tool\n失败  ·  Earlier fixture check");
        showAll->click();
        QCOMPARE(scope->text(), "本会话");
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(activity));
        QVERIFY(!showAll->isVisible());
        QTRY_VERIFY(activity->toPlainText().contains("完成  ·  Later fixture tool"));
        QTRY_VERIFY(transcript->toPlainText().contains("1 项工具操作 · 已完成 1"));
        QVERIFY(!transcript->toPlainText().contains("1 项工具操作 · 执行中 1"));
        const auto planHeading = activity->document()->begin();
        QCOMPARE(planHeading.text(), "会话计划");
        QCOMPARE(planHeading.begin().fragment().charFormat().fontWeight(), int(QFont::DemiBold));
        QVERIFY(activity->toPlainText().contains("执行中  ·  Current session plan"));
        if (!preview.isEmpty())
            QVERIFY(window.grab().save(preview));
        QVERIFY(activity->toPlainText().contains("Earlier fixture tool"));
        transcript->anchorClicked(links().last());
        QCOMPARE(scope->text(), "第 2 轮 · 工具操作");
        QCOMPARE(activity->toPlainText(), "完成  ·  Later fixture tool");
        controller.stop(id);
        QTRY_COMPARE(controller.runtime(id).phase, Phase::Ready);

        window.openPath(other);
        QVERIFY(window.currentId() != id);
        QCOMPARE(scope->text(), "本会话");
        QVERIFY(activity->toPlainText().isEmpty());
        transcript->anchorClicked(initial.first());
        QVERIFY(activity->toPlainText().isEmpty() && !showAll->isVisible());
    }

    void droppedFolderCanBeReadFromTheIsolatedConversation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + "/Folder QA project";
        const auto folder = root + "/外部 文件夹";
        const QString left = folder + "/左边/说明.txt";
        const QString right = folder + "/右边/说明.txt";
        QVERIFY(QDir().mkpath(workspace));
        QVERIFY(QDir().mkpath(QFileInfo(left).path()));
        QVERIFY(QDir().mkpath(QFileInfo(right).path()));
        QVERIFY(QDir().mkpath(folder + "/node_modules"));
        {
            QFile excluded(folder + "/node_modules/skipped-fixture.txt");
            QVERIFY(excluded.open(QIODevice::WriteOnly));
            QCOMPARE(excluded.write("not included"), 12);
        }
        for (const auto &entry : QList<QPair<QString, QByteArray>>{
                 {left, "left-47a"}, {right, "right-9bf"}}) {
            QFile file(entry.first);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(entry.second), qint64(entry.second.size()));
        }

        const auto git = [&](const QStringList &args) {
            const auto result = runCommand(findTool("git"), args, workspace, 10000, 1024 * 1024);
            if (result.code)
                throw Failure(QString::fromUtf8(result.error));
        };
        git({"init", "-q"});
        git({"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test",
             "commit", "--allow-empty", "-qm", "base"});
        git({"config", "--local", "core.excludesFile", root + "/empty-ignore"});
        Profile profile(root + "/profile");
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(workspace);
        const auto id = window.currentId();
        QVERIFY(!id.isEmpty());
        controller.setIsolated(id, true);
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        auto *send = window.findChild<QPushButton *>("sendPrompt");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(input && send && transcript);
        input->setPlainText("Read both staged fixture documents");

        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(folder)});
        QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(input->viewport(), &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(input->viewport(), &drop);
        QVERIFY(drop.isAccepted());
        QCOMPARE(controller.thread(id)->draft.files, QStringList{QFileInfo(folder).canonicalFilePath()});
        QVERIFY(controller.thread(id)->messages.isEmpty());

        QSignalSpy notices(&controller, &Controller::statusMessage);
        QVERIFY(send->isEnabled());
        QTest::mouseClick(send, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(transcript->toPlainText().contains("left-47a | right-9bf"), 12000);
        QVERIFY(std::any_of(notices.cbegin(), notices.cend(), [](const auto &args) {
            return args.value(0).toString().contains("Git 可看到本轮的附件副本");
        }));
        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
        QVERIFY(controller.thread(id)->draft.empty());
        QVERIFY(controller.runtime(id).scope.cwd != QFileInfo(workspace).canonicalFilePath());
        QVERIFY(!QFileInfo::exists(workspace + "/.orbit-attachments"));
        const auto saved = profile.threads().value(id).messages.first();
        QCOMPARE(saved.skippedAttachmentEntries, 1);
        QVERIFY(transcript->toPlainText().contains("已跳过 1 个条目"));
        const auto batch = saved.attachmentBatch;
        QVERIFY(batch.startsWith(controller.runtime(id).scope.cwd + "/.orbit-attachments/turn-"));
        QCOMPARE(controller.retainedAttachmentDirectory(id, batch), batch);
        QFile originalLeft(left);
        QFile originalRight(right);
        QVERIFY(originalLeft.open(QIODevice::ReadOnly) && originalRight.open(QIODevice::ReadOnly));
        QCOMPARE(originalLeft.readAll(), QByteArray("left-47a"));
        QCOMPARE(originalRight.readAll(), QByteArray("right-9bf"));
        QVERIFY(QFileInfo::exists(folder + "/node_modules/skipped-fixture.txt"));
        QVERIFY(!QFileInfo::exists(batch + "/1/" + QFileInfo(folder).fileName() + "/node_modules"));
        controller.stopAll();

        Controller reopened(profile, fixture);
        Window reopenedWindow(reopened);
        reopenedWindow.show();
        reopenedWindow.openPath(workspace);
        QCOMPARE(reopenedWindow.currentId(), id);
        auto *history = reopenedWindow.findChild<QTextBrowser *>("transcript");
        QVERIFY(history);
        QTRY_VERIFY(history->toPlainText().contains("已跳过 1 个条目"));
        QVERIFY(history->toPlainText().contains("查看本轮副本"));
        QCOMPARE(reopened.thread(id)->messages.first().skippedAttachmentEntries, 1);
        QCOMPARE(reopened.thread(id)->messages.last().skippedAttachmentEntries, 0);
    }

    void attachmentImageDeliveryIsVisibleAfterReopen_data()
    {
        QTest::addColumn<bool>("embed");
        QTest::newRow("embedded") << true;
        QTest::newRow("link-only") << false;
    }

    void attachmentImageDeliveryIsVisibleAfterReopen()
    {
        QFETCH(bool, embed);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto workspace = root + (embed ? "/image-inline" : "/image-links-only");
        QVERIFY(QDir().mkdir(workspace));
        const auto path = root + "/fixture.png";
        QImage image(32, 16, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path, "PNG"));
        QString fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(root + "/profile");
        const QString expected = embed ? "1 张图片随消息发送" : "1 张图片仅附文件链接";
        const QString unexpected = embed ? "仅附文件链接" : "随消息发送";
        QString id;
        {
            Controller controller(profile, fixture);
            controller.setSetting("reduceMotion", "true");
            Window window(controller);
            window.show();
            window.openPath(workspace);
            id = window.currentId();
            QVERIFY(!id.isEmpty());
            controller.connectThread(id);
            QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 6000);
            controller.setDraft(id, {"Inspect fixture image delivery", {path}});
            auto *send = window.findChild<QPushButton *>("sendPrompt");
            auto *transcript = window.findChild<QTextBrowser *>("transcript");
            QVERIFY(send && transcript && send->isEnabled());
            QTest::mouseClick(send, Qt::LeftButton);
            QTRY_VERIFY(transcript->toPlainText().contains("Fixture image delivery verified"));
            QVERIFY(transcript->toPlainText().contains(expected));
            QVERIFY(!transcript->toPlainText().contains(unexpected));
            QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(id).phase, Phase::Ready, 5000);
            const auto messages = profile.threads().value(id).messages;
            QCOMPARE(messages.size(), 2);
            QCOMPARE(messages.first().embeddedAttachmentImages, int(embed));
            QCOMPARE(messages.first().linkedAttachmentImages, int(!embed));
            controller.stopAll();
        }
        Controller controller(profile, fixture);
        Window window(controller);
        window.show();
        window.openPath(workspace);
        QCOMPARE(window.currentId(), id);
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(transcript);
        QTRY_VERIFY(transcript->toPlainText().contains(expected));
        QVERIFY(!transcript->toPlainText().contains(unexpected));
    }

    void attachmentTrayCollapsesLongDraftsAndKeepsStaleCount()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        profile.save(Project{"tray-project", root});
        Thread recent;
        recent.id = "tray-session";
        recent.project = "tray-project";
        recent.title = "核对项目交付材料";
        recent.messages = {{QString("user"), QString("先把这批资料分一下类。"), {}, {}},
                           {QString("assistant"), QString("可以先区分会议记录、素材和最终交付件，再对照缺失文件。"), {}, {}}};
        profile.save(recent);
        Controller controller(profile);
        // Capture the settled composer, not the Workbench-to-session overlay.
        controller.setSetting("reduceMotion", "true");
        applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME", "dark"));
        Window window(controller);
        window.resize(850, 630);
        window.show();
        QApplication::setActiveWindow(&window);
        window.openPath(root);
        const auto id = window.currentId();
        QCOMPARE(id, recent.id);
        QStringList staged;
        for (int i = 0; i < 16; ++i) {
            QFile file(root + QString("/项目资料-%1.txt").arg(i + 1));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
            staged << QFileInfo(file).canonicalFilePath();
        }
        QVERIFY(QFile::remove(staged.last()));
        controller.setDraft(id, {"保留这段未发送的草稿", staged});
        auto *toggle = window.findChild<QPushButton *>("attachmentTrayToggle");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        const auto *flip = window.findChild<QWidget *>("pageFlip");
        QVERIFY(toggle && transcript && flip);
        QTRY_VERIFY(transcript->isVisible() && transcript->height() > 0 && !flip->isVisible());
        QTRY_VERIFY(transcript->toPlainText().contains(recent.messages.last().text));
        const auto visible = [&window] {
            const auto chips = window.findChildren<QPushButton *>("stagedAttachment");
            return std::count_if(chips.cbegin(), chips.cend(), [](auto *chip) { return chip->isVisible(); });
        };
        QTRY_VERIFY(toggle->isVisible());
        QTRY_COMPARE(visible(), 4);
        QVERIFY(toggle->text().contains("+12"));
        QVERIFY(toggle->text().contains("1 项失效"));
        QVERIFY(toggle->accessibleName().contains("展开其余 12 项附件"));
        QVERIFY(toggle->accessibleDescription().contains("共 16 项"));
        const auto chips = window.findChildren<QPushButton *>("stagedAttachment");
        QCOMPARE(chips.size(), 16);
        for (int i = 0; i < 4; ++i) {
            const auto name = QFileInfo(staged.at(i)).fileName();
            QCOMPARE(chips.at(i)->text(), name);
            QCOMPARE(chips.at(i)->accessibleName(), "文件选项：" + name);
            QVERIFY(chips.at(i)->toolTip().contains(QDir::toNativeSeparators(staged.at(i))));
            auto *remove = chips.at(i)->parentWidget()->findChild<QPushButton *>("removeStagedAttachment");
            QVERIFY(remove && remove->isVisible());
            QVERIFY(!chips.at(i)->geometry().intersects(remove->geometry()));
        }
        toggle->setFocus(Qt::TabFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(toggle));
        // Settle the first layout and measure both collapsed states with the same focus.
        QCoreApplication::processEvents();
        const auto collapsedHeight = transcript->height();
        const auto preview = qEnvironmentVariable("ORBITE_ATTACHMENT_TRAY_SCREENSHOT");
        if (!preview.isEmpty()) {
            QCOMPARE(window.size(), QSize(850, 630));
            QVERIFY(window.grab().save(preview));
        }
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_COMPARE(visible(), 16);
        QTRY_VERIFY(transcript->height() + 45 < collapsedHeight);
        qInfo() << "Attachment tray transcript heights (collapsed / expanded)" << collapsedHeight << transcript->height();
        QVERIFY(toggle->accessibleName().contains("收起附件"));
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(toggle));
        if (!preview.isEmpty()) {
            const QFileInfo info(preview);
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + "-expanded.png")));
            window.resize(1120, 630);
            QTRY_COMPARE(window.size(), QSize(1120, 630));
            QCoreApplication::processEvents();
            QVERIFY(window.grab().save(info.dir().filePath(info.completeBaseName() + "-wide.png")));
            window.resize(850, 630);
            QTRY_COMPARE(window.size(), QSize(850, 630));
        }
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_COMPARE(visible(), 4);
        // Font/style polish can round a few pixels; do not allow a whole row to remain reserved.
        QTRY_VERIFY(qAbs(transcript->height() - collapsedHeight) <= 8);
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(toggle));
        QCOMPARE(controller.thread(id)->draft.files, staged);
        QCOMPARE(controller.thread(id)->draft.text, "保留这段未发送的草稿");
        QCOMPARE(controller.thread(id)->messages.size(), 2);
        QCOMPARE(controller.thread(id)->messages.last().text, recent.messages.last().text);
    }

    void clipboardScreenshotPersistsWithDraft()
    {
        QTemporaryDir temp;
        const auto root = QDir(temp.path()).canonicalPath();
        Profile profile(root + "/profile");
        Controller controller(profile);
        Window window(controller);
        window.show();
        window.openPath(root);
        const auto id = window.currentId();
        QStringList staged;
        for (int i = 0; i < 15; ++i) {
            QFile file(root + QString("/preview-%1.txt").arg(i));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("fixture"), 7);
            file.close();
            staged << QFileInfo(file).canonicalFilePath();
        }
        const auto folder = root + "/notes";
        QVERIFY(QDir().mkdir(folder));
        const auto folderPath = QFileInfo(folder).canonicalFilePath();
        const auto overflow = root + "/overflow.txt";
        QFile extra(overflow);
        QVERIFY(extra.open(QIODevice::WriteOnly));
        extra.close();
        const QString text = "Keep the unsent draft";
        controller.setDraft(id, {text, staged});
        auto *frame = window.findChild<QWidget *>("composerCard");
        QVERIFY(frame);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(staged.first()), QUrl::fromLocalFile(folderPath),
                      QUrl::fromLocalFile(overflow)});
        QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(frame, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(frame, &drop);
        QVERIFY(drop.isAccepted());
        const auto full = staged + QStringList{folderPath};
        QCOMPARE(controller.thread(id)->draft.files, full);
        QVERIFY(window.statusBar()->currentMessage().contains("已添加 1 项附件"));
        QVERIFY(window.statusBar()->currentMessage().contains("其余附件未加入"));

        QImage image(24, 18, QImage::Format_RGB32);
        image.fill(Qt::green);
        qApp->clipboard()->setImage(image);
        auto *input = window.findChild<QPlainTextEdit *>("composerEdit");
        QVERIFY(input);
        const auto cache = profile.directory() + "/clipboard";
        QVERIFY(!QFileInfo::exists(cache));
        input->paste();
        QCOMPARE(controller.thread(id)->draft.files, full);
        QCOMPARE(controller.thread(id)->draft.text, text);
        QVERIFY(window.statusBar()->currentMessage().contains("截图未加入"));
        QVERIFY(!QFileInfo::exists(cache));

        const auto almostFull = root + "/almost-full.bin";
        {
            QFile file(almostFull);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.resize(AttachmentByteLimit - 1));
        }
        const QStringList nearlyFull{QFileInfo(almostFull).canonicalFilePath()};
        controller.setDraft(id, {text, nearlyFull});
        input->paste();
        QCOMPARE(controller.thread(id)->draft.files, nearlyFull);
        QCOMPARE(controller.thread(id)->draft.text, text);
        auto *notice = window.findChild<QLabel *>("attachmentIntakeNoticeText");
        QVERIFY(notice && notice->isVisible());
        QVERIFY(notice->text().contains("截图未加入"));
        QVERIFY(notice->text().contains("64 MiB"));
        QVERIFY(QDir(cache).entryList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty());

        controller.setDraft(id, {text, staged});
        input->paste();
        QVERIFY(!notice->isVisible());
        const auto files = controller.thread(id)->draft.files;
        QCOMPARE(files.size(), 16);
        QCOMPARE(files.mid(0, 15), staged);
        QVERIFY(QFileInfo(files.last()).isFile());
        QCOMPARE(QImage(files.last()).size(), image.size());
        QVERIFY(window.statusBar()->currentMessage().contains("已添加 1 项附件"));
        QCOMPARE(controller.thread(id)->draft.text, text);
        QVERIFY(controller.thread(id)->messages.isEmpty());
        window.close();
        QCOMPARE(profile.threads().value(id).draft.files, files);
    }
};

QTEST_MAIN(DesktopTests)
#include "desktop_tests.moc"

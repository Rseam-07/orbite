#include "question_dialog.h"
#include "window.h"
#include "theme.h"

#include <QDir>
#include <QTemporaryDir>

#include <QCheckBox>
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QtTest>

using namespace orbite;

namespace {

ElicitationForm validForm()
{
    const auto document = QJsonDocument::fromJson(R"({
        "sessionId":"test-session", "mode":"form",
        "message":"<a href='https://example.test'>Plain text example</a>",
        "requestedSchema":{
            "type":"object",
            "properties":{
                "count":{"type":"integer","title":"Number of copies","minimum":1,"maximum":3},
                "details":{"type":"string","title":"Details","maxLength":40},
                "draft":{"type":"string","title":"Draft","default":"original"},
                "enabled":{"type":"boolean","title":"Retain example","default":false},
                "layout":{"type":"string","title":"Layout","enum":["compact","full"],"default":"compact"}
            },
            "required":["count"]
        }
    })").object();
    return parseElicitationForm(document, "test-session").value();
}

template<class Widget>
Widget *input(QuestionDialog &dialog, const ElicitationForm &form, const QString &key)
{
    for (qsizetype i = 0; i < form.fields.size(); ++i) {
        if (form.fields.at(i).key == key)
            return dialog.findChild<Widget *>(QString("agentQuestionField%1").arg(i));
    }
    return nullptr;
}

}

class QuestionDialogTests : public QObject {
    Q_OBJECT

private slots:
    void defaultsAreEditableAndNeverSentWithoutSubmit()
    {
        const auto form = validForm();
        QuestionDialog dialog(form);
        QSignalSpy finished(&dialog, &QDialog::finished);
        dialog.show();
        auto *message = dialog.findChild<QLabel *>("agentQuestionMessage");
        auto *error = dialog.findChild<QLabel *>("agentQuestionError");
        auto *count = input<QLineEdit>(dialog, form, "count");
        auto *details = input<QPlainTextEdit>(dialog, form, "details");
        auto *draft = input<QPlainTextEdit>(dialog, form, "draft");
        auto *enabled = input<QComboBox>(dialog, form, "enabled");
        auto *layout = input<QComboBox>(dialog, form, "layout");
        auto *submit = dialog.findChild<QPushButton *>("agentQuestionSubmit");
        QVERIFY(message && error && count && details && draft && enabled && layout && submit);
        QCOMPARE(message->text(), form.message);
        QCOMPARE(message->textFormat(), Qt::PlainText);
        QVERIFY(!(message->textInteractionFlags() & Qt::LinksAccessibleByMouse));
        QVERIFY(!details->isEnabled());
        QCOMPARE(draft->toPlainText(), "original");
        QCOMPARE(enabled->currentIndex(), 2);
        QCOMPARE(layout->currentData().toString(), "compact");
        QCOMPARE(finished.size(), 0);
        QVERIFY(dialog.answers().isEmpty());

        count->setText("4");
        submit->click();
        QVERIFY(error->isVisible());
        QVERIFY(error->text().contains("Number of copies"));
        QCOMPARE(finished.size(), 0);
        QVERIFY(dialog.answers().isEmpty());

        count->setText("2");
        draft->setPlainText("edited");
        layout->setCurrentIndex(layout->findData(QStringLiteral("full")));
        QTest::keyClick(count, Qt::Key_Return);
        QCOMPARE(finished.size(), 0);
        submit->click();
        QCOMPARE(finished.size(), 1);
        QVERIFY(dialog.decision() == QuestionDialog::Decision::Submit);
        const QJsonObject expected{{"count", 2}, {"draft", "edited"}, {"enabled", false}, {"layout", "full"}};
        QCOMPARE(dialog.answers(), expected);
    }

    void questionOnlySubmitsFromItsCurrentSession()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto first = temp.filePath("first");
        const auto second = temp.filePath("second");
        QVERIFY(QDir().mkpath(first) && QDir().mkpath(second));
        auto fixture = QCoreApplication::applicationDirPath() + "/orbite_fixture";
#ifdef Q_OS_WIN
        fixture += ".exe";
#endif
        Profile profile(temp.filePath("profile"));
        Controller controller(profile, fixture);
        controller.setSetting("reduceMotion", "true");
        const auto preview = qEnvironmentVariable("ORBITE_QUESTION_PREVIEW_PREFIX");
        if (!preview.isEmpty())
            applyTheme(qEnvironmentVariable("ORBITE_PREVIEW_THEME"));
        Window window(controller);
        if (!preview.isEmpty())
            window.resize(850, 630);
        window.show();
        window.openPath(first);
        const auto firstId = window.currentId();
        QVERIFY(!firstId.isEmpty());
        auto *card = window.findChild<QWidget *>("agentQuestionCard");
        auto *review = window.findChild<QPushButton *>("reviewAgentQuestion");
        auto *nav = window.findChild<QTreeWidget *>("navigation");
        auto *status = window.findChild<QLabel *>("engineStatus");
        auto *transcript = window.findChild<QTextBrowser *>("transcript");
        QVERIFY(card);
        QVERIFY(review);
        QVERIFY(nav);
        QVERIFY(status);
        QVERIFY(transcript);
        QVERIFY(!card->isVisible());
        const auto firstBadge = [nav, firstId] {
            for (QTreeWidgetItemIterator it(nav); *it; ++it) {
                if ((*it)->data(0, Qt::UserRole + 1).toString() == firstId)
                    return (*it)->text(1);
            }
            return QString();
        };

        controller.setDraft(firstId, {"fixture question:review", {}});
        controller.send(firstId);
        QTRY_VERIFY_WITH_TIMEOUT(card->isVisible(), 5000);
        QCOMPARE(firstBadge(), "待回答");
        QVERIFY(status->text().contains("待回答"));
        QTRY_VERIFY(transcript->toPlainText().contains("Antigravity 等待你的回答"));
        QVERIFY(!window.findChild<QDialog *>("agentQuestionDialog"));
        if (!preview.isEmpty()) {
            QTest::qWait(100); // Let the synthetic transcript finish its scheduled render.
            QVERIFY(window.grab().save(preview + "-question-pending.png"));
        }
        controller.setDraft(firstId, {"Leave this draft alone", {}});
        review->click();
        const QPointer<QDialog> old(window.findChild<QDialog *>("agentQuestionDialog"));
        QVERIFY(old && old->isVisible());
        auto *oldCount = old->findChild<QLineEdit *>("agentQuestionField0");
        QVERIFY(oldCount);
        oldCount->setText("3");

        window.openPath(second);
        const auto secondId = window.currentId();
        QVERIFY(!secondId.isEmpty() && secondId != firstId);
        controller.setDraft(secondId, {"Second session draft", {}});
        QVERIFY(!card->isVisible());
        QCOMPARE(firstBadge(), "待回答");
        QVERIFY(!status->text().contains("待回答"));
        QTRY_VERIFY(old.isNull());
        const auto firstRun = controller.runtime(firstId);
        QVERIFY(firstRun.client && firstRun.client->question());
        QCOMPARE(firstRun.phase, Phase::Running);

        window.openPath(first);
        QCOMPARE(window.currentId(), firstId);
        QVERIFY(card->isVisible());
        review->click();
        auto *dialog = window.findChild<QDialog *>("agentQuestionDialog");
        QVERIFY(dialog && dialog->isVisible());
        auto *count = dialog->findChild<QLineEdit *>("agentQuestionField0");
        auto *submit = dialog->findChild<QPushButton *>("agentQuestionSubmit");
        QVERIFY(count && submit && count->text().isEmpty());
        if (!preview.isEmpty())
            QVERIFY(dialog->grab().save(preview + "-question-review.png"));
        count->setText("2");
        submit->click();

        QTRY_COMPARE_WITH_TIMEOUT(controller.runtime(firstId).phase, Phase::Ready, 5000);
        QVERIFY(!card->isVisible());
        QVERIFY(firstBadge() != "待回答");
        QVERIFY(!status->text().contains("待回答"));
        const auto *resolved = controller.thread(firstId);
        QVERIFY(resolved && resolved->messages.size() == 2);
        QCOMPARE(resolved->messages.last().text, "accepted:2");
        QCOMPARE(resolved->draft.text, "Leave this draft alone");
        const auto *untouched = controller.thread(secondId);
        QVERIFY(untouched && untouched->messages.isEmpty());
        QCOMPARE(untouched->draft.text, "Second session draft");
    }

    void declineCancelAndEscapeNeverReturnValues()
    {
        const auto form = validForm();
        for (const auto &action : {QString("agentQuestionDecline"), QString("agentQuestionCancel"), QString("escape")}) {
            QuestionDialog dialog(form);
            QSignalSpy finished(&dialog, &QDialog::finished);
            dialog.show();
            if (action == "escape") {
                QTest::keyClick(&dialog, Qt::Key_Escape);
            } else {
                auto *button = dialog.findChild<QPushButton *>(action);
                QVERIFY(button);
                button->click();
            }
            QCOMPARE(finished.size(), 1);
            const auto expected = action == "agentQuestionDecline" ? QuestionDialog::Decision::Decline
                                                                   : QuestionDialog::Decision::Cancel;
            QVERIFY(dialog.decision() == expected);
            QVERIFY(dialog.answers().isEmpty());
        }
    }
};

QTEST_MAIN(QuestionDialogTests)
#include "question_dialog_tests.moc"

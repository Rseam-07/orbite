#include "question_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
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

#include "question_dialog.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVariant>
#include <QVBoxLayout>
#include <utility>

namespace orbite {
namespace {

QLabel *plainLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

QString numberText(double value)
{
    return QString::number(value, 'g', 17);
}

}

QuestionDialog::QuestionDialog(ElicitationForm form, QWidget *parent)
    : QDialog(parent), form_(std::move(form))
{
    setObjectName("agentQuestionDialog");
    setWindowTitle("Antigravity 的提问");
    resize(530, 500);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 18);
    layout->setSpacing(12);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget(scroll);
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 10, 0);
    bodyLayout->setSpacing(12);

    auto *source = plainLabel("Antigravity 请求你补充信息", body);
    auto font = source->font();
    font.setBold(true);
    source->setFont(font);
    bodyLayout->addWidget(source);

    auto *message = plainLabel(form_.message, body);
    message->setObjectName("agentQuestionMessage");
    bodyLayout->addWidget(message);
    bodyLayout->addWidget(plainLabel("回答会发送给 Antigravity。请勿填写密码、验证码或密钥。", body));

    for (qsizetype index = 0; index < form_.fields.size(); ++index) {
        const auto &field = form_.fields.at(index);
        const auto heading = field.title.isEmpty() ? field.key : field.title;
        auto *row = new QWidget(body);
        auto *rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(0, 5, 0, 1);
        rowLayout->setSpacing(4);
        auto *title = plainLabel(heading + (field.required ? "（必填）" : "（选填）"), row);
        title->setFont(font);
        rowLayout->addWidget(title);
        if (!field.description.isEmpty())
            rowLayout->addWidget(plainLabel(field.description, row));

        QWidget *input = nullptr;
        std::function<QJsonValue()> read;
        if (field.kind == ElicitationField::Boolean || field.kind == ElicitationField::Choice) {
            auto *choices = new QComboBox(row);
            choices->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            choices->setMinimumContentsLength(14);
            choices->addItem(field.required ? "请选择" : "不提供");
            if (field.kind == ElicitationField::Boolean) {
                choices->addItem("是", true);
                choices->addItem("否", false);
            } else {
                for (const auto &choice : field.choices)
                    choices->addItem(choice.title, choice.value);
            }
            if (!field.defaultValue.isUndefined())
                choices->setCurrentIndex(qMax(0, choices->findData(field.defaultValue.toVariant())));
            input = choices;
            read = [choices] {
                return choices->currentIndex() > 0 ? QJsonValue::fromVariant(choices->currentData())
                                                   : QJsonValue(QJsonValue::Undefined);
            };
        } else if (field.kind == ElicitationField::Text) {
            auto *text = new QPlainTextEdit(row);
            text->setTabChangesFocus(true);
            text->setFixedHeight(76);
            text->setPlainText(field.defaultValue.toString());
            QCheckBox *include = nullptr;
            if (!field.required) {
                include = new QCheckBox("提供此项", row);
                include->setAccessibleName("提供：" + heading);
                include->setChecked(!field.defaultValue.isUndefined());
                text->setEnabled(include->isChecked());
                connect(include, &QCheckBox::toggled, text, &QWidget::setEnabled);
                rowLayout->addWidget(include);
            }
            input = text;
            read = [text, include] {
                return include && !include->isChecked() ? QJsonValue(QJsonValue::Undefined)
                                                        : QJsonValue(text->toPlainText());
            };
        } else {
            auto *number = new QLineEdit(row);
            number->setMaxLength(64);
            number->setPlaceholderText(field.kind == ElicitationField::Integer ? "输入整数" : "输入数字（小数点用 .）");
            if (!field.defaultValue.isUndefined())
                number->setText(numberText(field.defaultValue.toDouble()));
            input = number;
            read = [number] {
                const auto value = number->text().trimmed();
                if (value.isEmpty())
                    return QJsonValue(QJsonValue::Undefined);
                bool ok = false;
                const auto parsed = value.toDouble(&ok);
                return ok ? QJsonValue(parsed) : QJsonValue(QJsonValue::Null);
            };
        }
        input->setObjectName(QString("agentQuestionField%1").arg(index));
        input->setAccessibleName(title->text());
        input->setAccessibleDescription(field.description);
        rowLayout->addWidget(input);
        bodyLayout->addWidget(row);
        editors_.append({input, std::move(read)});
    }

    bodyLayout->addStretch();
    scroll->setWidget(body);
    layout->addWidget(scroll, 1);

    error_ = plainLabel({}, this);
    error_->setObjectName("agentQuestionError");
    error_->hide();
    layout->addWidget(error_);

    auto *footer = new QHBoxLayout;
    auto *decline = new QPushButton("不提供", this);
    decline->setObjectName("agentQuestionDecline");
    auto *cancel = new QPushButton("取消", this);
    cancel->setObjectName("agentQuestionCancel");
    auto *submit = new QPushButton("提交回答", this);
    submit->setObjectName("agentQuestionSubmit");
    submit->setProperty("primary", true);
    for (auto *button : {decline, cancel, submit}) {
        button->setAutoDefault(false);
        button->setDefault(false);
    }
    footer->addWidget(decline);
    footer->addStretch();
    footer->addWidget(cancel);
    footer->addWidget(submit);
    layout->addLayout(footer);
    connect(decline, &QPushButton::clicked, this, [this] {
        answers_ = {};
        decision_ = Decision::Decline;
        done(QDialog::Rejected);
    });
    connect(cancel, &QPushButton::clicked, this, &QuestionDialog::reject);
    connect(submit, &QPushButton::clicked, this, &QuestionDialog::accept);
}

void QuestionDialog::accept()
{
    QJsonObject candidate;
    for (qsizetype i = 0; i < editors_.size(); ++i) {
        const auto &field = form_.fields.at(i);
        const auto &editor = editors_.at(i);
        const auto value = editor.value();
        if (value.isUndefined() ? field.required : !field.accepts(value)) {
            const auto name = field.title.isEmpty() ? field.key : field.title;
            auto detail = QString("请检查「%1」的回答。").arg(name);
            if (field.minimum)
                detail += " 最小值：" + numberText(*field.minimum);
            if (field.maximum)
                detail += " 最大值：" + numberText(*field.maximum);
            if (field.kind == ElicitationField::Text) {
                if (field.minLength > 0)
                    detail += QString(" 至少 %1 个字符。").arg(field.minLength);
                detail += QString(" 最多 %1 个字符。").arg(field.maxLength);
            }
            error_->setText(detail);
            error_->show();
            if (auto *area = findChild<QScrollArea *>())
                area->ensureWidgetVisible(editor.input);
            editor.input->setFocus();
            return;
        }
        if (!value.isUndefined())
            candidate.insert(field.key, value);
    }
    if (!form_.accepts(candidate))
        return;
    answers_ = candidate;
    decision_ = Decision::Submit;
    QDialog::accept();
}

void QuestionDialog::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        // Unhandled Enter from an editor is not consent to send a form.
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

void QuestionDialog::reject()
{
    answers_ = {};
    decision_ = Decision::Cancel;
    QDialog::reject();
}

}

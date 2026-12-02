#pragma once

#include "elicitation.h"

#include <QDialog>
#include <functional>

class QKeyEvent;
class QLabel;
class QWidget;

namespace orbite {

// This dialog does not own a connection or dispatch responses. Its caller
// must still validate the current session, client identity and question serial.
class QuestionDialog final : public QDialog {
public:
    enum class Decision { Cancel, Decline, Submit };

    explicit QuestionDialog(ElicitationForm form, QWidget *parent = nullptr);
    Decision decision() const { return decision_; }
    const QJsonObject &answers() const { return answers_; }
    void accept() override;
    void reject() override;

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    struct Editor {
        QWidget *input;
        std::function<QJsonValue()> value;
    };

    ElicitationForm form_;
    QList<Editor> editors_;
    QLabel *error_ = nullptr;
    Decision decision_ = Decision::Cancel;
    QJsonObject answers_;
};

}

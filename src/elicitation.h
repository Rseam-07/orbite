#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <optional>

namespace orbite {

struct ElicitationChoice {
    QString value;
    QString title;
};

struct ElicitationField {
    enum Kind { Text, Boolean, Integer, Number, Choice };
    QString key;
    QString title;
    QString description;
    Kind kind = Text;
    bool required = false;
    QList<ElicitationChoice> choices;
    std::optional<double> minimum;
    std::optional<double> maximum;
    qsizetype minLength = 0;
    qsizetype maxLength = 2048;
    QJsonValue defaultValue = QJsonValue(QJsonValue::Undefined);

    bool accepts(const QJsonValue &value) const;
};

struct ElicitationForm {
    QString message;
    QList<ElicitationField> fields;

    bool accepts(const QJsonObject &answers) const;
};

// Only non-sensitive, session-scoped ACP forms. The caller supplies the
// exact remote session currently active on the receiving connection.
std::optional<ElicitationForm> parseElicitationForm(const QJsonObject &params, const QString &activeSession);

}

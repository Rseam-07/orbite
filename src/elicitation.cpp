#include "elicitation.h"

#include <QJsonArray>
#include <QSet>
#include <QStringList>
#include <cmath>

namespace orbite {
namespace {

constexpr double MaxSafeInteger = 9007199254740991.0;

bool keysAre(const QJsonObject &value, const QSet<QString> &supported)
{
    for (auto it = value.constBegin(); it != value.constEnd(); ++it) {
        if (!supported.contains(it.key()))
            return false;
    }
    return true;
}

// Match JSON Schema's Unicode code point length, not UTF-16 code units.
qsizetype textLength(const QString &value, qsizetype limit)
{
    if (value.size() > 2 * limit)
        return -1;
    qsizetype count = 0;
    for (qsizetype i = 0; i < value.size(); ++i) {
        const auto c = value.at(i);
        if (c.isHighSurrogate()) {
            if (++i >= value.size() || !value.at(i).isLowSurrogate())
                return -1;
        } else if (c.isLowSurrogate() || (c.category() == QChar::Other_Control &&
                   c != u'\n' && c != u'\r' && c != u'\t') || c.category() == QChar::Other_Format) {
            return -1;
        }
        if (++count > limit)
            return -1;
    }
    return count;
}

bool textValid(const QJsonValue &value, qsizetype limit)
{
    return value.isString() && textLength(value.toString(), limit) >= 0;
}

bool displayValid(const QJsonValue &value, qsizetype limit)
{
    return textValid(value, limit) && !value.toString().trimmed().isEmpty();
}

bool mayAskForSecret(const QString &description)
{
    const auto lower = description.toLower();
    // Conservative rejection of common secret labels. Not an authorization
    // boundary: UI must still identify the untrusted requester and warn users.
    static const QStringList sensitive{
        "password", "passphrase", "passwd", "apikey", "api key", "api_key", "api-key",
        "secret", "access token", "refresh token", "access_token", "refresh_token",
        "private key", "private_key", "recovery code", "recovery_code", "one-time code", "totp",
        "credit card", "card number", "cvv", "cvc", "密码", "口令", "密钥", "验证码", "令牌", "银行卡"
    };
    if (lower.split(u'\n').contains("otp"))
        return true;
    for (const auto &term : sensitive) {
        if (lower.contains(term))
            return true;
    }
    return false;
}

bool setLength(const QJsonObject &schema, const QString &key, qsizetype &length)
{
    if (!schema.contains(key))
        return true;
    const auto value = schema.value(key);
    const double n = value.toDouble(-1);
    if (!value.isDouble() || !std::isfinite(n) || n < 0 || n > 2048 || std::floor(n) != n)
        return false;
    length = qsizetype(n);
    return true;
}

bool setBound(const QJsonObject &schema, const QString &key, std::optional<double> &bound)
{
    if (!schema.contains(key))
        return true;
    const auto value = schema.value(key);
    const double n = value.toDouble();
    if (!value.isDouble() || !std::isfinite(n))
        return false;
    bound = n;
    return true;
}

std::optional<ElicitationField> parseField(const QString &key, const QJsonObject &schema, bool required)
{
    const auto type = schema.value("type").toString();
    QSet<QString> supported{"type", "title", "description", "default"};
    ElicitationField field;
    field.key = key;
    field.required = required;
    if (schema.contains("title") && !displayValid(schema.value("title"), 120))
        return std::nullopt;
    if (schema.contains("description") && !textValid(schema.value("description"), 400))
        return std::nullopt;
    field.title = schema.value("title").toString(key);
    field.description = schema.value("description").toString();
    if (mayAskForSecret(key + "\n" + field.title + "\n" + field.description))
        return std::nullopt;
    if (type == "string") {
        supported << "enum" << "oneOf" << "minLength" << "maxLength";
        if (!setLength(schema, "minLength", field.minLength) ||
            !setLength(schema, "maxLength", field.maxLength) || field.minLength > field.maxLength)
            return std::nullopt;
        const bool enumMode = schema.contains("enum");
        const bool titledMode = schema.contains("oneOf");
        if (enumMode || titledMode) {
            if (enumMode && titledMode)
                return std::nullopt;
            const auto list = schema.value(enumMode ? "enum" : "oneOf").toArray();
            if (list.isEmpty() || list.size() > 24)
                return std::nullopt;
            QSet<QString> seen;
            field.kind = ElicitationField::Choice;
            for (const QJsonValue choice : list) {
                const auto item = choice.toObject();
                const auto value = enumMode ? choice : item.value("const");
                const auto title = enumMode ? choice : item.value("title");
                if ((!enumMode && (!choice.isObject() || !keysAre(item, {"const", "title"}))) ||
                    !textValid(value, 240) || !displayValid(title, 160))
                    return std::nullopt;
                const auto scalar = value.toString();
                const auto length = textLength(scalar, field.maxLength);
                if (length < field.minLength || seen.contains(scalar))
                    return std::nullopt;
                seen.insert(scalar);
                field.choices.append({scalar, title.toString()});
            }
        }
    } else if (type == "boolean") {
        field.kind = ElicitationField::Boolean;
    } else if (type == "integer" || type == "number") {
        supported << "minimum" << "maximum";
        field.kind = type == "integer" ? ElicitationField::Integer : ElicitationField::Number;
        if (!setBound(schema, "minimum", field.minimum) || !setBound(schema, "maximum", field.maximum) ||
            (field.minimum && field.maximum && *field.minimum > *field.maximum))
            return std::nullopt;
        if (field.kind == ElicitationField::Integer &&
            std::ceil(field.minimum.value_or(-MaxSafeInteger)) > std::floor(field.maximum.value_or(MaxSafeInteger)))
            return std::nullopt;
    } else {
        return std::nullopt;
    }
    field.defaultValue = schema.value("default");
    if (!keysAre(schema, supported) || (!field.defaultValue.isUndefined() && !field.accepts(field.defaultValue)))
        return std::nullopt;
    return field;
}

}

bool ElicitationField::accepts(const QJsonValue &value) const
{
    if (kind == Boolean)
        return value.isBool();
    if (kind == Text)
        return value.isString() && textLength(value.toString(), maxLength) >= minLength;
    if (kind == Choice) {
        if (!value.isString())
            return false;
        for (const auto &choice : choices) {
            if (choice.value == value.toString())
                return true;
        }
        return false;
    }
    const double n = value.toDouble();
    if (!value.isDouble() || !std::isfinite(n) ||
        (kind == Integer && (std::abs(n) > MaxSafeInteger || std::floor(n) != n)))
        return false;
    return (!minimum || n >= *minimum) && (!maximum || n <= *maximum);
}

bool ElicitationForm::accepts(const QJsonObject &answers) const
{
    QSet<QString> supported;
    for (const auto &field : fields) {
        supported.insert(field.key);
        const auto value = answers.value(field.key);
        if (value.isUndefined() ? field.required : !field.accepts(value))
            return false;
    }
    return keysAre(answers, supported);
}

std::optional<ElicitationForm> parseElicitationForm(const QJsonObject &params, const QString &activeSession)
{
    if (activeSession.isEmpty() || params.value("sessionId").toString() != activeSession ||
        params.value("mode").toString() != "form" || params.contains("requestId") ||
        params.contains("url") || !displayValid(params.value("message"), 1500))
        return std::nullopt;
    const auto message = params.value("message").toString();
    if (mayAskForSecret(message))
        return std::nullopt;
    const auto schema = params.value("requestedSchema").toObject();
    if (schema.value("type").toString() != "object" ||
        !keysAre(schema, {"$schema", "type", "properties", "required", "additionalProperties"}) ||
        (schema.contains("$schema") && !displayValid(schema.value("$schema"), 180)) ||
        (schema.contains("additionalProperties") && !schema.value("additionalProperties").isBool()))
        return std::nullopt;
    const auto properties = schema.value("properties").toObject();
    if (properties.isEmpty() || properties.size() > 12 ||
        (schema.contains("required") && !schema.value("required").isArray()))
        return std::nullopt;
    const auto required = schema.value("required").toArray();
    if (required.size() > properties.size())
        return std::nullopt;
    QSet<QString> requiredKeys;
    for (const QJsonValue item : required) {
        const auto key = item.toString();
        if (!item.isString() || !properties.contains(key) || requiredKeys.contains(key))
            return std::nullopt;
        requiredKeys.insert(key);
    }
    ElicitationForm form{message, {}};
    for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
        const auto key = it.key();
        if (key.trimmed().isEmpty() || textLength(key, 64) < 0 || !it.value().isObject())
            return std::nullopt;
        const auto field = parseField(key, it.value().toObject(), requiredKeys.contains(key));
        if (!field)
            return std::nullopt;
        form.fields.append(*field);
    }
    return form;
}

}

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QUrl>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <iostream>
#include <utility>

namespace {

void write(const QJsonObject &object, bool split = false)
{
    auto message = object;
    message.insert("jsonrpc", "2.0");
    auto bytes = QJsonDocument(message).toJson(QJsonDocument::Compact);
    bytes += "\r\n";
    if (split) {
        const auto position = bytes.indexOf(QString("完").toUtf8());
        if (position >= 0) {
            std::cout.write(bytes.constData(), position + 1).flush();
            QThread::msleep(15);
            bytes.remove(0, position + 1);
        }
    }
    std::cout.write(bytes.constData(), bytes.size()).flush();
}

void result(const QJsonValue &id, const QJsonObject &value = {})
{
    write({{"id", id}, {"result", value}});
}

void update(const QString &session, QJsonObject message)
{
    write({{"method", "session/update"}, {"params", QJsonObject{{"sessionId", session}, {"update", message}}}},
          message.value("sessionUpdate") == "agent_message_chunk");
}

void say(const QString &session, const QString &text, const QString &role = "agent")
{
    update(session, {{"sessionUpdate", role + "_message_chunk"}, {"content", QJsonObject{{"type", "text"}, {"text", text}}}});
}

QJsonObject options(const QString &selected = "test", const QString &effort = "medium")
{
    const QJsonArray choices{QJsonObject{{"value", "test"}, {"name", "Fixture"}},
                             QJsonObject{{"value", "reasoning"}, {"name", "Reasoning"}},
                             QJsonObject{{"value", "danger"}, {"name", "Danger"}}};
    const QJsonArray levels{QJsonObject{{"value", "low"}, {"name", "低"}},
                            QJsonObject{{"value", "medium"}, {"name", "中等"}},
                            QJsonObject{{"value", "high"}, {"name", "高"}}};
    const QJsonArray config{
        QJsonObject{{"type", "select"}, {"id", "model"}, {"name", "模型"},
                    {"category", "model"}, {"currentValue", selected}, {"options", choices}},
        QJsonObject{{"type", "select"}, {"id", "effort"}, {"name", "思考强度"},
                    {"category", "thought_level"}, {"currentValue", effort}, {"options", levels}}};
    return {{"configOptions", config}};
}

}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto arguments = app.arguments();
    const auto cwd = QDir::currentPath();
    if (arguments.contains("--version")) {
        std::cout << "cua-driver 0.62.1\n";
        return 0;
    }
#ifdef Q_OS_WIN
    const QString endpoint = QStringLiteral(R"(\\.\pipe\orbite fixture)");
#else
    const QString endpoint = "/tmp/orbite fixture.sock";
#endif
    const auto driverStatus = qEnvironmentVariable("ORBITE_TEST_DRIVER_STATUS");
    if (arguments.value(1) == "status") {
        if (driverStatus == "delayed-ready" && arguments.size() == 2) {
            QFile started(qEnvironmentVariable("ORBITE_TEST_DRIVER_PROBE_MARKER"));
            if (started.open(QIODevice::WriteOnly))
                started.write("checking");
            started.close();
            const auto release = started.fileName() + ".resume";
            for (int i = 0; i < 100 && !QFileInfo::exists(release); ++i)
                QThread::msleep(25);
            if (!QFileInfo::exists(release))
                return 2;
        }
        if (driverStatus == "stopped") {
            std::cerr << "Cua Driver daemon is not running\n";
            return 1;
        }
        if (driverStatus == "unknown") {
            std::cerr << "Another failure\n";
            return 1;
        }
        if (arguments.size() > 2 &&
            (arguments.mid(2) != QStringList{"--socket", endpoint} || driverStatus == "pinned-rejected")) {
            std::cerr << "Endpoint unavailable\n";
            return 1;
        }
        std::cout << "Cua Driver daemon is running\n";
        if (driverStatus != "no-socket")
            std::cout << "  socket: " << endpoint.toStdString() << '\n';
        return 0;
    }
    if ((arguments.value(1) == "mcp" || arguments.value(1) == "permissions") && !driverStatus.isEmpty()) {
        QFile marker(qEnvironmentVariable("ORBITE_TEST_DRIVER_PROBE_MARKER"));
        if (marker.open(QIODevice::WriteOnly))
            marker.write("Unexpected desktop probe");
        return 1;
    }
    if (arguments.contains("permissions")) {
        std::cout << R"({"permissions":{"accessibility":true,"screen_recording":false,"source":{"attribution":"fixture"}}})" << '\n';
        return 0;
    }

    const auto mcp = arguments.contains("mcp");
    if (mcp && arguments.mid(2) != QStringList{"--socket", endpoint}) {
        std::cerr << "Fixture requires its exact endpoint";
        return 2;
    }
    const auto projectName = QFileInfo(cwd).fileName();
    const bool terminalHistory = projectName == "history-terminal-login";
    const bool terminalOnly = projectName == "auth-terminal" || terminalHistory;
    bool authenticated = (projectName != "auth" && !terminalOnly) ||
                         (terminalOnly && QFileInfo::exists(cwd + "/fixture-signed-in"));
    QString session = "fixture-session";
    QString model = "test";
    QString effort = "medium";
    QJsonValue running;
    bool wait = false;
    bool waitActivity = false;
    bool finishDuringCancel = false;
    QStringList syntheticDecisions;
    bool questionForms = false;
    bool questionCapabilityAdvertised = false;
    bool questionStopsWithSession = false;
    bool checkQuestionRejections = false;
    bool rejectedAdditionalQuestion = false;
    bool rejectedOtherSession = false;
    for (std::string line; std::getline(std::cin, line);) {
        const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const auto method = request.value("method").toString();
        const auto id = request.value("id");
        const auto params = request.value("params").toObject();
        if (method.startsWith("session/") && !mcp && cwd.endsWith("/cua-linked") &&
            (method == "session/new" || method == "session/load" || method == "session/resume")) {
            const auto servers = params.value("mcpServers").toArray();
            const auto registration = servers.isEmpty() ? QJsonObject{} : servers.at(0).toObject();
            if (servers.size() != 1 || registration.value("name") != "cua-driver" ||
                registration.value("command") != QFileInfo(app.applicationFilePath()).canonicalFilePath() ||
                registration.value("args").toArray() != QJsonArray{"mcp", "--socket", endpoint}) {
                write({{"id", id}, {"error", QJsonObject{{"code", -32602}, {"message", "Unexpected driver registration"}}}});
                continue;
            }
        }
        if (projectName == "cua-detach" && (method == "session/new" || method == "session/load") &&
            !params.value("mcpServers").toArray().isEmpty()) {
            write({{"id", id}, {"error", QJsonObject{{"code", -32602}, {"message", "Revoked driver was attached"}}}});
            continue;
        }
        if (method == "initialize") {
            const auto capabilities = params.value("clientCapabilities").toObject();
            questionCapabilityAdvertised = capabilities.contains("elicitation");
            const auto elicitation = capabilities.value("elicitation").toObject();
            questionForms = elicitation.value("form").isObject() && !elicitation.contains("url");
            if (mcp) {
                result(id, {{"protocolVersion", "2025-11-25"}, {"capabilities", QJsonObject{{"tools", QJsonObject{}}}}});
            } else {
                result(id, {{"protocolVersion", 1},
                            {"authMethods", terminalOnly ? QJsonArray{} :
                                QJsonArray{QJsonObject{{"id", "oauth-personal"}}}},
                            {"agentCapabilities", QJsonObject{{"loadSession", true},
                                {"promptCapabilities", QJsonObject{{"image", projectName != "image-links-only"}}},
                                {"sessionCapabilities", QJsonObject{{"list", QJsonObject{}}, {"resume", QJsonObject{}}}}}}});
            }
        } else if (method == "tools/list") {
            const auto toolListMode = qgetenv("ORBITE_TEST_DRIVER_TOOL_LIST");
            const QJsonObject check{
                {"name", "check_permissions"},
                {"inputSchema", QJsonObject{{"properties", QJsonObject{{"prompt", QJsonObject{{"type", "boolean"}}}}}}}};
            if (toolListMode == "incomplete" || toolListMode == "invalid-cursor") {
                if (params.contains("cursor"))
                    result(id, {{"tools", QJsonObject{}}});
                else
                    result(id, {{"tools", QJsonArray{check}},
                                {"nextCursor", toolListMode == "incomplete" ? QJsonValue("tool-page-2") : QJsonValue(42)}});
            } else if (!params.contains("cursor")) {
                result(id, {{"tools", QJsonArray{QJsonObject{{"name", "list_windows"}}, QJsonObject{{"name", "get_window_state"}}}},
                            {"nextCursor", "tool-page-2"}});
            } else {
                result(id, {{"tools", QJsonArray{QJsonObject{{"name", "click"}}, QJsonObject{{"name", "type_text"}}, check}}});
            }
        } else if (method == "malformed") {
            std::cout << "{bad\n" << std::flush;
        } else if (method == "overflow") {
            std::cout << std::string(4096, 'X') << "\n" << std::flush;
        } else if (method == "hang") {
            continue;
        } else if (method == "authenticate") {
            authenticated = true;
            result(id);
        } else if ((method == "session/new" || method == "session/load" || method == "session/list" ||
                    method == "session/resume") && !authenticated) {
            write({{"id", id}, {"error", QJsonObject{{"code", -32000}, {"message", "Authentication required"}}}});
        } else if (method == "session/list") {
            const auto page = params.contains("cursor") ? QString("two") : QString("one");
            QJsonObject value{{"sessions", QJsonArray{QJsonObject{{"sessionId", page}, {"title", "测试会话 " + page}, {"cwd", cwd},
                                                                  {"updatedAt", "2026-11-26T00:00:00Z"}}}}};
            if (projectName == "import-history-request" && page == "one") {
                QThread::msleep(225);
                auto rows = value.value("sessions").toArray();
                rows.append(rows.first());
                rows.append(QJsonObject{{"sessionId", "foreign"}, {"title", "Foreign project"}, {"cwd", cwd + "/other"}});
                rows.append(QJsonObject{{"sessionId", ""}, {"title", "Missing ID"}, {"cwd", cwd}});
                value.insert("sessions", rows);
            }
            if (page == "one")
                value.insert("nextCursor", "page-2");
            result(id, value);
        } else if (method == "session/resume") {
            session = params.value("sessionId").toString();
            if (session == "load-only") {
                write({{"id", id}, {"error", QJsonObject{{"code", -32601}, {"message", "Resume unavailable"}}}});
            } else {
                result(id, options("reasoning", effort));
            }
        } else if (method == "session/new" || method == "session/load") {
            if (method == "session/load") {
                session = params.value("sessionId").toString();
                const auto image = [&] {
                    update(session, {{"sessionUpdate", "agent_message_chunk"},
                                     {"content", QJsonObject{{"type", "image"}, {"mimeType", "image/png"},
                                                              {"data", "fixture-opaque-payload"}}}});
                };
                if (session == "image-only") {
                    image();
                } else if (session == "mixed-history") {
                    say(session, "旧问题", "user");
                    say(session, "前半段");
                    image();
                    say(session, "后半段");
                } else if (session == "long-history") {
                    const QString chunk(512 * 1024, QLatin1Char('a'));
                    for (int i = 0; i < 15; ++i)
                        say(session, chunk);
                    say(session, chunk.chopped(1));
                    say(session, QString::fromUtf8("\xf0\x9f\x8c\x8c"));
                    say(session, "z");
                } else {
                    say(session, "旧问题", "user");
                    say(session, "旧回复");
                }
            }
            update(session, {{"sessionUpdate", "available_commands_update"},
                             {"availableCommands", QJsonArray{
                                  QJsonObject{{"name", "plan"}, {"description", "Make a plan"}},
                                  QJsonObject{{"name", "plan"}, {"description", "Duplicate plan"}}}}});
            update(session, {{"sessionUpdate", "available_commands_update"},
                             {"availableCommands", QJsonObject{}}});
            auto value = options(model, effort);
            value.insert("sessionId", session);
            result(id, value);
        } else if (method == "session/set_config_option") {
            if (params.value("configId") == "effort")
                effort = params.value("value").toString();
            else
                model = params.value("value").toString();
            result(id, options(model, effort));
        } else if (method == "session/prompt") {
            const auto blocks = params.value("prompt").toArray();
            const auto text = blocks.first().toObject().value("text").toString();
            if (wait) {
                if (text == "Fixture supplement exits without ACK")
                    return 19;
                if (text == "Fixture supplement with no ACK")
                    continue;
                if (text == "Fixture supplement with a quiet ACK") {
                    const auto gate = cwd + "/fixture-supplement-ack";
                    for (int i = 0; i < 600 && !QFileInfo::exists(gate); ++i)
                        QThread::msleep(15);
                    if (!QFileInfo::exists(gate))
                        return 23;
                    result(id, {{"stopReason", "end_turn"}});
                    continue; // No assistant delta can accidentally schedule a save.
                }
                if (text == "Fixture rejects this supplement") {
                    write({{"id", id}, {"error", QJsonObject{{"code", -32602},
                                                            {"message", "Fixture supplement request rejected"}}}});
                    continue;
                }
                say(session, "收到补充");
                result(id, {{"stopReason", "end_turn"}});
                if (waitActivity)
                    update(session, {{"sessionUpdate", "tool_call_update"}, {"toolCallId", "later"},
                                     {"status", "completed"}});
            } else if (text.startsWith("fixture question:")) {
                const auto mode = text.mid(QString("fixture question:").size());
                if (questionCapabilityAdvertised != (mode != "disabled") ||
                    questionForms != (mode != "disabled"))
                    return 24;
                running = id;
                questionStopsWithSession = mode == "stop";
                checkQuestionRejections = mode == "accept";
                rejectedAdditionalQuestion = rejectedOtherSession = false;
                const auto form = [&](const QString &remote, const QString &requestId) {
                    QJsonObject field{{"type", "integer"}, {"minimum", 1}, {"maximum", 3}};
                    auto message = QString("Choose a fixture count");
                    QJsonObject properties;
                    if (mode == "review") {
                        message = "我准备整理示例项目的文档。请确认要生成几份，以及希望采用的排版。";
                        field.insert("title", "生成份数");
                        field.insert("description", "输入 1 到 3 之间的整数。");
                        properties.insert("layout", QJsonObject{{"type", "string"}, {"title", "文档排版"},
                            {"oneOf", QJsonArray{QJsonObject{{"const", "compact"}, {"title", "紧凑"}},
                                                 QJsonObject{{"const", "full"}, {"title", "完整"}}}}});
                        properties.insert("retain", QJsonObject{{"type", "boolean"}, {"title", "保留现有示例"},
                                                                 {"default", true}});
                    }
                    properties.insert("count", field);
                    const QJsonObject schema{{"type", "object"}, {"required", QJsonArray{"count"}},
                                             {"properties", properties}};
                    write({{"id", requestId}, {"method", "elicitation/create"},
                           {"params", QJsonObject{{"mode", "form"}, {"sessionId", remote},
                                                  {"message", message}, {"requestedSchema", schema}}}});
                };
                if (mode == "accept")
                    form("other-session", "form-other");
                form(session, "form-fixture"); // Deliberately reused only after the previous request ends.
                if (mode == "accept")
                    form(session, "form-additional");
                if (mode == "finish") {
                    result(running, {{"stopReason", "end_turn"}});
                    running = {};
                }
            } else if (text == "wait for queue release fixture") {
                say(session, "fixture queue gate ready");
                const auto release = cwd + "/fixture-release";
                for (int i = 0; i < 400 && !QFileInfo::exists(release); ++i)
                    QThread::msleep(15);
                if (!QFileInfo::exists(release))
                    return 22;
                result(id, {{"stopReason", "end_turn"}});
            } else if (text == "activity first") {
                update(session, {{"sessionUpdate", "tool_call"}, {"toolCallId", "earlier"},
                                 {"title", "Earlier fixture tool"}, {"status", "completed"}});
                update(session, {{"sessionUpdate", "tool_call"}, {"toolCallId", "earlier-check"},
                                 {"title", "Earlier fixture check"}, {"status", "failed"}});
                say(session, "Earlier fixture answer");
                result(id, {{"stopReason", "end_turn"}});
            } else if (text == "activity wait") {
                running = id;
                wait = true;
                waitActivity = true;
                update(session, {{"sessionUpdate", "plan"},
                                 {"entries", QJsonArray{QJsonObject{{"content", "Current session plan"},
                                                                     {"status", "in_progress"}}}}});
                update(session, {{"sessionUpdate", "tool_call"}, {"toolCallId", "later"},
                                 {"title", "Later fixture tool"}, {"status", "in_progress"}});
                say(session, "Later fixture answer");
            } else if (text.startsWith("wait")) {
                running = id;
                wait = true;
                finishDuringCancel = text == "wait finish during cancel";
                say(session, "等待中");
            } else if (text.startsWith("disconnect")) {
                say(session, "部分结果");
                return 17;
            } else if (text.startsWith("Read both staged fixture documents")) {
                // Do not echo the prompt or use the original folder: resolve the
                // copied attachment only from this ACP child's working directory.
                const auto entries = text.split('\n');
                QString folder;
                if (entries.size() == 4)
                    folder = QJsonDocument::fromJson(entries.last().toUtf8()).object().value("path").toString();
                const auto descriptor = QJsonDocument::fromJson(entries.last().toUtf8()).object();
                const auto directory = QFileInfo(QDir(cwd).filePath(folder)).canonicalFilePath();
                const auto staging = QDir(cwd).canonicalPath() + "/.orbit-attachments/";
                if (blocks.size() != 1 || descriptor.value("kind") != "folder" ||
                    !folder.startsWith(".orbit-attachments/turn-") ||
                    !directory.startsWith(staging) || !QFileInfo::exists(cwd + "/.git")) {
                    write({{"id", id}, {"error", QJsonObject{{"code", -32602},
                           {"message", "Expected one worktree-relative staged folder"}}}});
                    continue;
                }
                QFile first(directory + "/左边/说明.txt");
                QFile second(directory + "/右边/说明.txt");
                if (!first.open(QIODevice::ReadOnly) || !second.open(QIODevice::ReadOnly)) {
                    write({{"id", id}, {"error", QJsonObject{{"code", -32602},
                           {"message", "Both staged documents must be readable"}}}});
                    continue;
                }
                say(session, QString::fromUtf8(first.read(64)) + " | " + QString::fromUtf8(second.read(64)));
                result(id, {{"stopReason", "end_turn"}});
            } else if (text.startsWith("Inspect fixture image delivery")) {
                if (blocks.size() != 2 || blocks.at(1).toObject().value("type") !=
                    (projectName == "image-links-only" ? "resource_link" : "image")) {
                    write({{"id", id}, {"error", QJsonObject{{"code", -32602},
                           {"message", "Unexpected fixture image delivery"}}}});
                    continue;
                }
                say(session, "Fixture image delivery verified");
                result(id, {{"stopReason", "end_turn"}});
            } else if (text.startsWith("Read recovered fixture attachments")) {
                const auto stage = QDir(cwd).canonicalPath() + "/.orbit-attachments/";
                QStringList values;
                for (qsizetype i = 1; i < blocks.size(); ++i) {
                    const auto block = blocks.at(i).toObject();
                    const QUrl uri(block.value("uri").toString());
                    const auto path = QFileInfo(uri.toLocalFile()).canonicalFilePath();
                    QFile file(path);
                    if (block.value("type") != "resource_link" || !uri.isLocalFile() ||
                        !path.startsWith(stage) || !file.open(QIODevice::ReadOnly))
                        break;
                    values << QString::fromUtf8(file.read(64));
                }
                if (blocks.size() != 3 || values.size() != 2) {
                    write({{"id", id}, {"error", QJsonObject{{"code", -32602},
                           {"message", "Expected two readable staged resource links"}}}});
                    continue;
                }
                say(session, values.join(" | "));
                result(id, {{"stopReason", "end_turn"}});
            } else if (text == "two synthetic approvals") {
                running = id;
                syntheticDecisions.clear();
                for (const auto &tag : {QString("alpha"), QString("beta")}) {
                    QJsonObject detail{{"detail", tag + " details"}};
                    if (tag == "beta") {
                        QJsonArray steps;
                        for (int i = 1; i <= 25; ++i)
                            steps.append(QString("Synthetic review line %1").arg(i));
                        detail.insert("steps", steps);
                    }
                    write({{"id", "two-" + tag}, {"method", "session/request_permission"},
                           {"params", QJsonObject{{"sessionId", session},
                             {"toolCall", QJsonObject{{"title", tag + " fixture request"},
                                 {"rawInput", detail}}},
                             {"options", QJsonArray{QJsonObject{{"kind", "reject_once"},
                                                               {"optionId", "decline-" + tag}}}}}}});
                }
            } else if (text.startsWith("为 Atlas")) {
                running = id;
                update(session, {{"sessionUpdate", "plan"},
                                 {"entries", QJsonArray{QJsonObject{{"content", "添加测试文件"}, {"status", "in_progress"}}}}});
                write({{"id", "approve"}, {"method", "session/request_permission"},
                       {"params", QJsonObject{{"sessionId", session},
                         {"toolCall", QJsonObject{{"title", "写入 review-notes.txt"},
                             {"rawInput", QJsonObject{{"path", "review-notes.txt"}}}}},
                         {"options", QJsonArray{QJsonObject{{"kind", "allow_once"}, {"optionId", "yes"}},
                                                QJsonObject{{"kind", "allow_always"}, {"optionId", "always"}},
                                                QJsonObject{{"kind", "reject_once"}, {"optionId", "no"}}}}}}});
            } else {
                say(session, "完成。");
                result(id, {{"stopReason", "end_turn"}});
            }
        } else if (method == "session/cancel") {
            wait = false;
            waitActivity = false;
            if (!running.isNull() && !running.isUndefined()) {
                if (!syntheticDecisions.isEmpty())
                    say(session, std::exchange(syntheticDecisions, {}).join("\n"));
                result(running, {{"stopReason", finishDuringCancel ? "end_turn" : "cancelled"}});
            }
            finishDuringCancel = false;
            running = {};
        } else if (id.toString() == "form-other" || id.toString() == "form-additional") {
            const bool rejected = request.value("error").toObject().value("code").toInt() == -32602;
            if (id.toString() == "form-other")
                rejectedOtherSession = rejected;
            else
                rejectedAdditionalQuestion = rejected;
            if (rejectedOtherSession && rejectedAdditionalQuestion)
                say(session, "other forms rejected");
        } else if (id.toString() == "form-fixture") {
            const auto response = request.value("result").toObject();
            const auto action = response.value("action").toString();
            if (!questionForms) {
                say(session, request.value("error").toObject().value("code").toInt() == -32602
                    ? "form unsupported" : "unexpected form response");
            } else if (action == "accept") {
                if (checkQuestionRejections && (!rejectedOtherSession || !rejectedAdditionalQuestion))
                    return 25;
                say(session, QString("accepted:%1").arg(response.value("content").toObject().value("count").toInt()));
            } else {
                if (response.contains("content"))
                    return 26;
                say(session, action);
            }
            if (!questionStopsWithSession && !running.isNull() && !running.isUndefined()) {
                result(running, {{"stopReason", "end_turn"}});
                running = {};
            }
        } else if (id.toString().startsWith("two-")) {
            const auto selected = request.value("result").toObject().value("outcome").toObject().value("optionId").toString();
            if (!selected.isEmpty())
                syntheticDecisions << selected;
            // Deliberately no text or prompt completion until explicit stop.
            // The transcript must redraw solely from approval state transitions.
        } else if (id.toString() == "approve") {
            const auto selected = request.value("result").toObject().value("outcome").toObject().value("optionId").toString();
            if (selected == "yes") {
                QFile out(cwd + "/review-notes.txt");
                if (!out.open(QIODevice::WriteOnly))
                    return 21;
                out.write("Qt 工作树验收\n");
                out.close();
                update(session, {{"sessionUpdate", "tool_call_update"}, {"toolCallId", "write-1"},
                                 {"title", "写入 review-notes.txt"}, {"status", "completed"},
                                 {"content", QJsonArray{QJsonObject{{"type", "diff"}, {"path", out.fileName()},
                                                                     {"oldText", ""}, {"newText", "Qt 工作树验收\n"}}}}});
                update(session, {{"sessionUpdate", "plan"},
                                 {"entries", QJsonArray{QJsonObject{{"content", "添加测试文件"}, {"status", "completed"}}}}});
                say(session, "完成。已写入 `review-notes.txt`。\n\n- 笔记保存在当前独立工作树。\n- 在右侧审阅新增文件，可导出补丁或应用到项目。");
                result(running, {{"stopReason", "end_turn"}});
            } else {
                result(running, {{"stopReason", "refusal"}});
            }
            running = {};
        }
    }
    return 0;
}

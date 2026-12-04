#include "acp.h"
#include "attachments.h"
#include "computer_use.h"
#include "elicitation.h"
#include "workspace.h"

#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>

using namespace orbite;

namespace {

QString fixture()
{
    return QCoreApplication::applicationDirPath() + "/orbite_fixture"
#ifdef Q_OS_WIN
           ".exe"
#endif
           ;
}

void createFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size())
        throw Failure("Cannot write fixture file");
}

QByteArray git(const QString &root, const QStringList &args)
{
    const auto result = runCommand(findTool("git"), args, root, 10000, 1024 * 1024);
    if (result.code)
        throw Failure(QString::fromUtf8(result.error));
    return result.output;
}

QJsonArray textPrompt(const QString &text)
{
    return QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}};
}

}

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    void acpQuestionsAreOffWithoutAReviewUi()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        AcpClient client(fixture(), tmp.path());
        QSignalSpy changed(&client, &AcpClient::questionChanged);
        QSignalSpy delta(&client, &AcpClient::delta);
        QSignalSpy done(&client, &AcpClient::turnEnded);
        client.open({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(client.ready(), 3000);
        client.prompt(textPrompt("fixture question:disabled"));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(delta.size(), 1);
        QCOMPARE(delta.at(0).at(0).toString(), "form unsupported");
        QCOMPARE(changed.size(), 0);
        QVERIFY(!client.question());
    }

    void acpQuestionAnswersAreExplicitAndBoundToThePendingTurn()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        using Decision = AcpClient::QuestionDecision;
        AcpClient client(fixture(), tmp.path(), nullptr, AcpClient::QuestionSupport::Form);
        QSignalSpy changed(&client, &AcpClient::questionChanged);
        QSignalSpy delta(&client, &AcpClient::delta);
        QSignalSpy done(&client, &AcpClient::turnEnded);
        client.open({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(client.ready(), 3000);
        client.prompt(textPrompt("fixture question:accept"));
        QTRY_VERIFY_WITH_TIMEOUT(client.question().has_value(), 3000);
        const auto first = client.question()->serial;
        QCOMPARE(changed.size(), 1);
        QCOMPARE(client.question()->form.message, "Choose a fixture count");
        QVERIFY(!client.answerQuestion(first, Decision::Accept, {{"count", 5}}));
        QVERIFY(!client.answerQuestion(first, Decision::Decline, {{"count", 2}}));
        QTRY_COMPARE_WITH_TIMEOUT(delta.size(), 1, 3000);
        QCOMPARE(delta.at(0).at(0).toString(), "other forms rejected");
        QVERIFY(client.answerQuestion(first, Decision::Accept, {{"count", 2}}));
        QVERIFY(!client.question());
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 3000);
        QCOMPARE(delta.at(1).at(0).toString(), "accepted:2");

        client.prompt(textPrompt("fixture question:decline"));
        QTRY_VERIFY_WITH_TIMEOUT(client.question().has_value(), 3000);
        const auto second = client.question()->serial;
        QVERIFY(second > first);
        QVERIFY(!client.answerQuestion(first, Decision::Accept, {{"count", 1}}));
        QVERIFY(client.answerQuestion(second, Decision::Decline));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 3000);
        QCOMPARE(delta.at(2).at(0).toString(), "decline");

        client.prompt(textPrompt("fixture question:stop"));
        QTRY_VERIFY_WITH_TIMEOUT(client.question().has_value(), 3000);
        const auto stopped = client.question()->serial;
        client.cancel();
        QVERIFY(!client.question());
        QVERIFY(!client.answerQuestion(stopped, Decision::Accept, {{"count", 1}}));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 3, 3000);
        QCOMPARE(done.at(2).at(0).toString(), "cancelled");
        QCOMPARE(delta.at(3).at(0).toString(), "cancel");

        client.prompt(textPrompt("fixture question:finish"));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 4, 3000);
        QVERIFY(!client.question());
        QCOMPARE(changed.size(), 8);

        client.prompt(textPrompt("fixture question:decline"));
        QTRY_VERIFY_WITH_TIMEOUT(client.question().has_value(), 3000);
        const auto disconnected = client.question()->serial;
        client.close();
        QVERIFY(!client.question());
        QVERIFY(!client.answerQuestion(disconnected, Decision::Accept, {{"count", 1}}));
        QCOMPARE(changed.size(), 10);
    }

    void acpSessionElicitationValidatesChoicesAndNonSensitiveInput()
    {
        const auto params = QJsonDocument::fromJson(R"({
            "sessionId":"remote-test", "mode":"form", "message":"How should the project be organized?",
            "requestedSchema":{"type":"object","additionalProperties":false,
                "properties":{
                    "layout":{"type":"string","title":"Project layout","oneOf":[
                        {"const":"flat","title":"Flat"}, {"const":"modules","title":"Modules"}],"default":"modules"},
                    "notes":{"type":"string","minLength":1,"maxLength":1},
                    "count":{"type":"integer","minimum":1,"maximum":3},
                    "ratio":{"type":"number","minimum":0.01,"maximum":0.9},
                    "docs":{"type":"boolean"}
                }, "required":["layout","notes","count"]}
        })").object();
        QVERIFY(!parseElicitationForm(params, "another-session").has_value());
        QVERIFY(!parseElicitationForm(params, {}).has_value());
        const auto form = parseElicitationForm(params, "remote-test");
        QVERIFY(form.has_value());
        QCOMPARE(form->fields.size(), 5);
        const auto layout = std::find_if(form->fields.cbegin(), form->fields.cend(), [](const auto &f) {
            return f.key == "layout";
        });
        QVERIFY(layout != form->fields.cend());
        QCOMPARE(layout->choices.at(1).title, QString("Modules"));
        QCOMPARE(layout->defaultValue.toString(), QString("modules"));
        const QJsonObject valid{{"layout", "flat"}, {"notes", QString::fromUtf8("😀")}, {"count", 2}};
        QVERIFY(form->accepts(valid));
        auto answers = valid;
        answers.insert("docs", false);
        answers.insert("ratio", 0.2);
        QVERIFY(form->accepts(answers));
        answers.insert("ratio", 1.2);
        QVERIFY(!form->accepts(answers));
        answers = valid;
        answers.insert("unexpected", "value");
        QVERIFY(!form->accepts(answers));
        answers = valid;
        answers.insert("count", 2.5);
        QVERIFY(!form->accepts(answers));
        answers = valid;
        answers.remove("layout"); // A default does not implicitly answer a required field.
        QVERIFY(!form->accepts(answers));
        answers = valid;
        answers.insert("notes", QStringLiteral("two"));
        QVERIFY(!form->accepts(answers));
        answers = valid;
        answers.insert("notes", QJsonValue(QJsonValue::Null));
        QVERIFY(!form->accepts(answers));

        auto changed = params;
        changed.insert("mode", "url");
        QVERIFY(!parseElicitationForm(changed, "remote-test"));
        changed = params;
        changed.insert("requestId", 7);
        QVERIFY(!parseElicitationForm(changed, "remote-test"));
        changed = params;
        changed.insert("message", "Enter your API key in the notes field");
        QVERIFY(!parseElicitationForm(changed, "remote-test"));
        changed = params;
        const auto originalSchema = params.value("requestedSchema").toObject();
        auto schema = originalSchema;
        schema.insert("required", QJsonArray{"not_a_field"});
        changed.insert("requestedSchema", schema);
        QVERIFY(!parseElicitationForm(changed, "remote-test"));

        const auto rejectField = [&](const QJsonObject &field) {
            auto schema = originalSchema;
            auto fields = schema.value("properties").toObject();
            fields.insert("notes", field);
            schema.insert("properties", fields);
            auto request = params;
            request.insert("requestedSchema", schema);
            return !parseElicitationForm(request, "remote-test");
        };
        QVERIFY(rejectField({{"type", "object"}}));
        QVERIFY(rejectField({{"type", "string"}, {"title", "Password"}}));
        QVERIFY(rejectField({{"type", "string"}, {"enum", QJsonArray{"same", "same"}}}));
        QVERIFY(rejectField({{"type", "string"}, {"enum", QJsonArray{"yes"}}, {"default", "no"}}));
        QVERIFY(rejectField({{"type", "string"}, {"minLength", 2}, {"maxLength", 1}}));
        QVERIFY(rejectField({{"type", "integer"}, {"minimum", 1.2}, {"maximum", 1.7}}));
    }

    void profileMigrationAndDurability()
    {
        QTemporaryDir directory;
        QString project, thread;
        {
            Profile profile(directory.path());
            project = newId();
            thread = newId();
            profile.save(Project{project, directory.path()});
            Thread state;
            state.id = thread;
            state.project = project;
            state.pinned = state.isolated = state.interrupted = true;
            state.draft = {"草稿", {"/tmp/附件.png"}};
            state.queued = {"下一条", {}};
            state.messages.append({"assistant", "原来的回复", {}, {}});
            profile.save(state);
            const QByteArray legacy = R"({"projects":[{"path":"/tmp/旧项目"}],"threads":[
                {"id":"legacy-1","folder":"/tmp/旧项目","title":"旧会话","remote":"remote-1","isolated":true,
                 "messages":[{"role":"user","text":"旧正文","files":[{"name":"附件.txt"}]}]}]})";
            QCOMPARE(profile.importOrbit07(legacy), 1);
            QCOMPARE(profile.importOrbit07(legacy), 0);
        }
        Profile reopened(directory.path());
        const auto threads = reopened.threads();
        QVERIFY(threads.value(thread).pinned);
        QVERIFY(threads.value(thread).interrupted);
        QCOMPARE(threads.value(thread).draft.files.value(0), "/tmp/附件.png");
        QCOMPARE(threads.value(thread).queued.text, "下一条");
        QCOMPARE(threads.value("legacy-1").remote, "remote-1");
        QCOMPARE(threads.value("legacy-1").messages.at(0).attachments.at(0), "附件.txt");
        QCOMPARE(reopened.setting("unconfirmedProject/" + threads.value("legacy-1").project), "yes");
    }

    void worktreeDeliversNewFilesWithoutChangingIndex()
    {
        QTemporaryDir directory;
        const auto parent = QDir(directory.path()).canonicalPath();
        const auto root = parent + "/repo";
        const auto profile = parent + "/profile";
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QDir().mkpath(profile));
        git(root, {"init", "-q"});
        createFile(root + "/existing.txt", "old\n");
        createFile(root + "/unrelated.txt", "old\n");
        git(root, {"add", "."});
        git(root, {"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test", "commit", "-qm", "base"});
        const auto first = openScope(root, profile, "task-1", true, true);
        const auto second = openScope(root, profile, "task-2", true, true);
        QVERIFY(first.cwd != second.cwd);
        QCOMPARE(openScope(root, profile, "task-1", true, false).base, first.base);
        createFile(root + "/unrelated.txt", "user draft\n");
        createFile(first.cwd + "/existing.txt", "updated\n");
        createFile(first.cwd + "/测试 new.txt", "new\n");
#ifndef Q_OS_WIN
        createFile(first.cwd + "/line\nbreak.txt", "odd\n");
#endif
        const auto binary = QByteArray::fromHex("00deadbeef00");
        createFile(first.cwd + "/sample.bin", binary);
        QVERIFY(QDir().mkpath(first.cwd + "/.orbit-attachments"));
        createFile(first.cwd + "/.orbit-attachments/secret.txt", "private\n");
        const auto diff = readReview(first);
        const auto n = std::find_if(diff.files.begin(), diff.files.end(), [](const auto &file) { return file.path == "测试 new.txt"; });
        QVERIFY(n != diff.files.end());
        QVERIFY(readPatch(first, *n).contains("+new"));
        const auto statusBefore = git(first.cwd, {"status", "--porcelain=v1", "-z"});
        const auto patch = buildPatch(first);
        QVERIFY(patch.paths.contains("existing.txt"));
        QVERIFY(patch.paths.contains("测试 new.txt"));
        QVERIFY(patch.paths.contains("sample.bin"));
#ifndef Q_OS_WIN
        QVERIFY(patch.paths.contains("line\nbreak.txt"));
#endif
        QVERIFY(!patch.data.contains("secret.txt"));
        QCOMPARE(statusBefore, git(first.cwd, {"status", "--porcelain=v1", "-z"}));
        QVERIFY(git(root, {"diff", "--cached"}).isEmpty());
        createFile(root + "/existing.txt", "user change\n");
        QVERIFY_THROWS_EXCEPTION(Failure, checkApply(root, patch));
        createFile(root + "/existing.txt", "old\n");
        applyPatch(root, patch);
        QVERIFY(QFileInfo::exists(root + "/测试 new.txt"));
        QFile actual(root + "/sample.bin");
        QVERIFY(actual.open(QIODevice::ReadOnly));
        QCOMPARE(actual.readAll(), binary);
        QVERIFY(git(root, {"diff", "--cached"}).isEmpty());
        QVERIFY(git(root, {"diff", "--", "unrelated.txt"}).contains("user draft"));
    }

    void gitAttachmentCueChecksTheActualBatchAndWorktree()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto project = root + "/repo";
        const auto linked = root + "/linked";
        const QString batch = ".orbit-attachments/turn-TestQA";
        const QString file = batch + "/nested/probe.txt";
        QVERIFY(QDir().mkpath(project + "/" + batch + "/nested"));
        createFile(project + "/" + file, "synthetic");
        QVERIFY(!gitListsAttachmentCopies(project, project + "/" + batch));

        git(project, {"init", "-q"});
        git(project, {"-c", "user.name=Orbite", "-c", "user.email=orbite@example.test",
                      "commit", "--allow-empty", "-qm", "base"});
        createFile(root + "/empty-ignore", {});
        git(project, {"config", "--local", "core.excludesFile", root + "/empty-ignore"});
        QVERIFY(gitListsAttachmentCopies(project, project + "/" + batch));
        QVERIFY(!gitListsAttachmentCopies(project, root + "/" + batch));
        QVERIFY(git(project, {"diff", "--cached", "--name-only"}).isEmpty());

        createFile(project + "/.git/info/exclude", "/.orbit-attachments/\n");
        QVERIFY(!gitListsAttachmentCopies(project, project + "/" + batch));
        git(project, {"worktree", "add", "-q", "--detach", linked, "HEAD"});
        QVERIFY(QDir().mkpath(linked + "/" + batch + "/nested"));
        createFile(linked + "/" + file, "synthetic");
        QVERIFY(!gitListsAttachmentCopies(linked, linked + "/" + batch));
        QVERIFY(git(linked, {"diff", "--cached", "--name-only"}).isEmpty());
        git(linked, {"add", "-f", "--", file});
        QVERIFY(gitListsAttachmentCopies(linked, linked + "/" + batch));
        QVERIFY(!gitListsAttachmentCopies(project, project + "/" + batch));
    }

    void attachmentsProtectTheSource()
    {
        QTemporaryDir directory;
        const auto root = QDir(directory.path()).canonicalPath();
        QVERIFY(QDir().mkdir(root + "/incoming"));
        createFile(root + "/incoming/图.txt", "资料\n");
        createFile(root + "/incoming/.env", "secret");
#ifndef Q_OS_WIN
        QVERIFY(QFile::link(root + "/incoming/图.txt", root + "/incoming/link"));
#endif
        std::atomic_bool cancelled(true);
        QVERIFY_THROWS_EXCEPTION(Failure, stageAttachments(root, {root + "/incoming"}, &cancelled));
        QVERIFY(!QFileInfo::exists(root + "/.orbit-attachments"));
        const auto batch = stageAttachments(root, {root + "/incoming"});
        const auto staged = batch.files.first().path;
        QVERIFY(QFileInfo::exists(staged + "/图.txt"));
        QVERIFY(!QFileInfo::exists(staged + "/.env"));
        QVERIFY(!QFileInfo::exists(staged + "/link"));
        QVERIFY(QFileInfo::exists(root + "/incoming/.env"));
        QVERIFY(promptContent("检查资料", root, batch, true).first().toObject().value("text").toString()
                .contains(".orbit-attachments/turn-"));
    }

    void imageDeliveryMatchesWireWhenBudgetRunsOut()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = QDir(temp.path()).canonicalPath();
        const auto first = root + "/first.png";
        const auto second = root + "/second.jpg";
        const auto notes = root + "/notes.txt";
        // The packer budgets actual bytes, independently of image decoding.
        createFile(first, QByteArray(5 * 1024 * 1024, 'p'));
        createFile(second, QByteArray(4 * 1024 * 1024, 'j'));
        createFile(notes, "fixture");
        const auto batch = stageAttachments(root, {first, second, notes});
        PromptImageDelivery delivery;
        const auto blocks = promptContent("image budget", root, batch, true, &delivery);
        QCOMPARE(blocks.size(), 4);
        QCOMPARE(blocks.at(1).toObject().value("type").toString(), "image");
        QCOMPARE(blocks.at(2).toObject().value("type").toString(), "resource_link");
        QCOMPARE(blocks.at(3).toObject().value("type").toString(), "resource_link");
        QCOMPARE(delivery.embedded, 1);
        QCOMPARE(delivery.linked, 1);
        const auto onlyLinks = promptContent("image budget", root, batch, false, &delivery);
        QCOMPARE(onlyLinks.at(1).toObject().value("type").toString(), "resource_link");
        QCOMPARE(delivery.embedded, 0);
        QCOMPARE(delivery.linked, 2);
    }

    void folderBudgetErrorNamesTheRelativeFileAndDiscardsOnlyTheNewBatch()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto root = QDir(tmp.path()).canonicalPath();
        const auto first = root + "/notes.txt";
        const auto folder = root + "/资料";
        const auto oversized = folder + "/图片/原稿.bin";
        createFile(first, "draft notes");
        QVERIFY(QDir().mkpath(folder + "/图片"));
        QFile file(oversized);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(AttachmentByteLimit + 1));
        file.close();

        const auto history = stageAttachments(root, {first});
        history.retain();
        QString error;
        try {
            stageAttachments(root, {first, folder});
        } catch (const Failure &failure) {
            error = failure.text;
        }
        QVERIFY(error.contains("「资料/图片/原稿.bin」"));
        QVERIFY(error.contains("64 MiB"));
        QVERIFY(!error.contains(root));
        const QDir batches(root + "/.orbit-attachments");
        QCOMPARE(batches.entryList({"turn-*"}, QDir::Dirs), QStringList{QFileInfo(history.directory).fileName()});
        QVERIFY(QFileInfo::exists(history.files.constFirst().path));
        QCOMPARE(QFileInfo(oversized).size(), AttachmentByteLimit + 1);
    }

    void abandonedAttachmentBatchesCleanUpWithoutTouchingHistory()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto root = QDir(directory.path()).canonicalPath();
        const auto original = root + "/source.txt";
        const QByteArray content(512 * 1024, 'o');
        createFile(original, content);
        const auto entries = [&] {
            return QDir(root + "/.orbit-attachments").entryList({"turn-*"}, QDir::Dirs);
        };

        QString sentPath;
        {
            const auto sent = stageAttachments(root, {original});
            sentPath = sent.directory;
            sent.retain();
        }
        const QStringList sentDirs{QFileInfo(sentPath).fileName()};
        QCOMPARE(entries(), sentDirs);

        std::atomic_bool cancelled{false};
        qint64 copied = 0;
        int batchesDuringCopy = 0;
        QString failure;
        try {
            const auto unused = stageAttachments(root, {original}, &cancelled, [&](qint64 bytes) {
                copied = bytes;
                batchesDuringCopy = entries().size();
                cancelled.store(true, std::memory_order_relaxed);
            });
        } catch (const Failure &error) {
            failure = error.text;
        }
        QCOMPARE(failure, QString("附件准备已取消。"));
        QVERIFY(copied > 0 && copied < content.size());
        QCOMPARE(batchesDuringCopy, 2);
        const auto afterCancel = entries();
        for (const auto &entry : afterCancel) {
            if (sentDirs.contains(entry))
                continue;
            const QDir residue(root + "/.orbit-attachments/" + entry);
            const QFileInfo partial(residue.filePath("1/source.txt"));
            qWarning() << "Cancelled batch still present:" << entry
                       << residue.entryList(QDir::AllEntries | QDir::NoDotAndDotDot)
                       << "partial file exists" << partial.exists() << "size" << partial.size();
        }
        QCOMPARE(afterCancel, sentDirs);

        AttachmentBatch survivingResult;
        {
            const auto prepared = stageAttachments(root, {original});
            survivingResult = prepared;
            QCOMPARE(entries().size(), 2);
        }
        // A discarded async result might be the last owner; it was never committed.
        QVERIFY(QFileInfo::exists(survivingResult.files.first().path));
        survivingResult = {};
        QCOMPARE(entries(), sentDirs);

        QFile input(original);
        QFile sent(sentPath + "/1/source.txt");
        QVERIFY(input.open(QIODevice::ReadOnly) && sent.open(QIODevice::ReadOnly));
        QCOMPARE(input.readAll(), content);
        QCOMPARE(sent.readAll(), content);
    }

    void rpcRejectsBadFramesAndExpiresRequests()
    {
        QTemporaryDir tmp;
        for (const auto &method : QStringList{"malformed", "overflow", "hang"}) {
            RpcProcess rpc(nullptr, 1024);
            int callbacks = 0;
            QString error;
            QSignalSpy closed(&rpc, &RpcProcess::disconnected);
            connect(&rpc, &RpcProcess::started, &rpc, [&] {
                rpc.request(method, {}, [&](const auto &, const RpcError &result) {
                    ++callbacks;
                    error = result.text;
                }, method == "hang" ? 160 : 2500);
            });
            rpc.start(fixture(), {"acp", "--sandbox"}, tmp.path());
            QTRY_COMPARE_WITH_TIMEOUT(callbacks, 1, 3000);
            QVERIFY(!error.isEmpty());
            QCOMPARE(closed.size(), method == "hang" ? 0 : 1);
            rpc.close("test");
            QCOMPARE(callbacks, 1);
        }
    }

    void authenticationAndHistory()
    {
        QTemporaryDir tmp;
        QVERIFY(QDir(tmp.path()).mkdir("auth"));
        AcpClient client(fixture(), tmp.filePath("auth"));
        QSignalSpy auth(&client, &AcpClient::needsAuthentication);
        QList<Message> messages;
        connect(&client, &AcpClient::connected, &client, [&](const auto &, const auto &history) { messages = history; });
        client.open("legacy", true);
        QTRY_COMPARE_WITH_TIMEOUT(auth.size(), 1, 4000);
        QVERIFY(auth.first().first().toBool());
        client.authenticate();
        QTRY_VERIFY_WITH_TIMEOUT(client.ready(), 4000);
        QCOMPARE(messages.size(), 2);
        QCOMPARE(messages.first().text, "旧问题");
        QCOMPARE(client.options().first().choices.size(), 2);
        QCOMPARE(client.commands().size(), 1);
        QCOMPARE(client.commands().first().first, "plan");
        QCOMPARE(client.commands().first().second, "Make a plan");
        client.configure("model", "reasoning");
        QTRY_COMPARE_WITH_TIMEOUT(client.options().first().value, "reasoning", 2000);
    }

    void restoresSavedSessionsWithoutReplay()
    {
        QTemporaryDir tmp;
        for (const auto &remote : QStringList{"saved-session", "load-only"}) {
            AcpClient client(fixture(), tmp.path());
            QList<Message> replay;
            connect(&client, &AcpClient::connected, &client, [&](const auto &, const auto &history) { replay = history; });
            client.open(remote, false);
            QTRY_VERIFY_WITH_TIMEOUT(client.ready(), 4000);
            QCOMPARE(client.options().first().value, remote == "load-only" ? "test" : "reasoning");
            QVERIFY(replay.isEmpty());
        }
    }

    void reviewBeforeFirstCommit()
    {
        QTemporaryDir directory;
        const auto root = QDir(directory.path()).canonicalPath();
        git(root, {"init", "-q"});
        createFile(root + "/staged.txt", "first change\n");
        git(root, {"add", "staged.txt"});
        QVERIFY(QDir().mkdir(root + "/.orbit-attachments"));
        createFile(root + "/.orbit-attachments/staged.txt", "copied attachment");
        const auto scope = openScope(root, root, "initial", false, false);
        const auto review = readReview(scope);
        QCOMPARE(review.files.size(), 1);
        QCOMPARE(review.files.first().path, "staged.txt");
        QVERIFY(readPatch(scope, review.files.first()).contains("+first change"));
        QVERIFY(QDir().mkpath(root + "/sub/.orbit-attachments"));
        createFile(root + "/sub/staged.txt", "nested change\n");
        createFile(root + "/sub/.orbit-attachments/skip.txt", "private\n");
        git(root, {"add", "sub"});
        const auto sub = openScope(root + "/sub", root, "sub", false, false);
        const auto children = readReview(sub);
        QCOMPARE(children.files.size(), 1);
        QCOMPARE(children.files.first().path, "staged.txt");
        QVERIFY(readPatch(sub, children.files.first()).contains("+nested change"));
    }

    void historyReplayPreservesTextAndReportsOmissions()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        for (const QString remote : {"ordinary-history", "mixed-history", "image-only", "long-history"}) {
            AcpClient client(fixture(), tmp.path());
            QList<Message> replay;
            connect(&client, &AcpClient::connected, &client, [&](const auto &, const auto &history) { replay = history; });
            client.open(remote, true);
            QTRY_VERIFY_WITH_TIMEOUT(client.ready(), 10000);
            if (remote == "ordinary-history") {
                QCOMPARE(replay.size(), 2);
                QCOMPARE(replay.last().text, "旧回复");
            } else if (remote == "long-history") {
                QCOMPARE(replay.size(), 2);
                QCOMPARE(replay.first().role, "assistant");
                QCOMPARE(replay.first().text.size(), 8 * 1024 * 1024 - 1);
                QVERIFY(replay.first().text.endsWith(QLatin1Char('a')));
                QCOMPARE(replay.last().role, "system");
                QVERIFY(replay.last().text.contains("只导入了开头"));
            } else {
                QCOMPARE(replay.size(), remote == "image-only" ? 1 : 3);
                if (remote == "mixed-history") {
                    QCOMPARE(replay.first().role, "user");
                    QCOMPARE(replay.at(1).role, "assistant");
                    QCOMPARE(replay.at(1).text, "前半段后半段");
                }
                QCOMPARE(replay.last().role, "system");
                QVERIFY(replay.last().text.contains("非文本内容未导入"));
                QVERIFY(!replay.last().text.contains("fixture-opaque-payload"));
            }
        }
    }

    void historyPagination()
    {
        QTemporaryDir tmp;
        AcpClient client(fixture(), tmp.path());
        QList<RemoteThread> sessions;
        connect(&client, &AcpClient::sessionsListed, &client, [&](const auto &rows) { sessions = rows; });
        client.listSessions();
        QTRY_COMPARE_WITH_TIMEOUT(sessions.size(), 2, 4000);
        QCOMPARE(sessions.last().id, "two");
    }

    void isolatedCallbacksSteeringAndCancel()
    {
        QTemporaryDir tmp;
        AcpClient first(fixture(), tmp.path()), second(fixture(), tmp.path());
        QSignalSpy a(&first, &AcpClient::delta), b(&second, &AcpClient::delta);
        QSignalSpy done(&first, &AcpClient::turnEnded), secondDone(&second, &AcpClient::turnEnded);
        QSignalSpy steered(&first, &AcpClient::steeringEnded);
        first.open({}, false);
        second.open({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(first.ready() && second.ready(), 4000);
        first.prompt(textPrompt("wait"));
        second.prompt(textPrompt("hi"));
        QTRY_COMPARE_WITH_TIMEOUT(secondDone.size(), 1, 4000);
        QCOMPARE(b.first().first().toString(), "完成。");
        QVERIFY(first.active());
        first.steer("补充");
        QTRY_COMPARE_WITH_TIMEOUT(steered.size(), 1, 4000);
        QVERIFY(first.active());
        first.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 4000);
        QCOMPARE(done.first().first().toString(), "cancelled");
        QCOMPARE(a.size(), 2);
    }

    void liveAntigravityRoundTrip()
    {
        const auto live = qEnvironmentVariable("ORBITE_LIVE_AGY");
        if (live.isEmpty())
            QSKIP("Set ORBITE_LIVE_AGY to enable the live ACP smoke test.");
        QTemporaryDir workspace;
        AcpClient client(live, workspace.path());
        QSignalSpy auth(&client, &AcpClient::needsAuthentication);
        QSignalSpy connected(&client, &AcpClient::connected);
        QSignalSpy failed(&client, &AcpClient::connectionError);
        QSignalSpy offline(&client, &AcpClient::disconnected);
        QSignalSpy done(&client, &AcpClient::turnEnded);
        QString reply;
        connect(&client, &AcpClient::delta, &client, [&](const auto &text) { reply += text; });
        connect(&client, &AcpClient::permissionsChanged, &client, [&] {
            for (const auto &key : client.permissions().keys())
                client.decide(key, false);
        });
        client.open({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(client.ready() || !auth.isEmpty() || !failed.isEmpty() || !offline.isEmpty(), 30000);
        if (!auth.isEmpty())
            QSKIP("Antigravity CLI needs Google login in this environment.");
        if (!failed.isEmpty())
            QFAIL(qPrintable(failed.first().first().toString()));
        if (!offline.isEmpty())
            QFAIL(qPrintable(offline.first().first().toString()));
        QVERIFY(client.ready());
        QVERIFY(!client.options().isEmpty());
        client.prompt(textPrompt("仅用纯文本回复 ORBITE_QT_OK。无需调用工具。"));
        QTRY_VERIFY_WITH_TIMEOUT(!done.isEmpty() || !offline.isEmpty(), 90000);
        QVERIFY2(offline.isEmpty(), "Antigravity exited during live prompt.");
        QVERIFY2(done.first().at(1).toString().isEmpty(), qPrintable(done.first().at(1).toString()));
        QVERIFY2(reply.contains("ORBITE_QT_OK"), "Antigravity did not return the expected marker.");
        const auto session = connected.first().first().toString();
        client.close();
        AcpClient resumed(live, workspace.path());
        QList<Message> replay;
        connect(&resumed, &AcpClient::connected, &resumed, [&](const auto &, const auto &history) { replay = history; });
        resumed.open(session, true);
        QTRY_VERIFY_WITH_TIMEOUT(resumed.ready(), 50000);
        QVERIFY(std::any_of(replay.begin(), replay.end(), [](const auto &message) {
            return message.role == "assistant" && message.text.contains("ORBITE_QT_OK");
        }));
        resumed.close();
        AcpClient quiet(live, workspace.path());
        QList<Message> quietHistory;
        connect(&quiet, &AcpClient::connected, &quiet, [&](const auto &, const auto &history) { quietHistory = history; });
        quiet.open(session, false);
        QTRY_VERIFY_WITH_TIMEOUT(quiet.ready(), 50000);
        QVERIFY(quietHistory.isEmpty());
    }

    void liveDriverDiagnostics()
    {
        const auto driver = qEnvironmentVariable("ORBITE_LIVE_CUA");
        if (driver.isEmpty())
            QSKIP("Set ORBITE_LIVE_CUA to run read-only local Cua Driver diagnostics.");
        const auto report = inspectDriver(driver);
        qInfo().noquote() << "Cua Driver" << report.version << report.protocol << report.toolCount
                          << "tools;" << report.issues.join(" ");
        QVERIFY(!report.version.isEmpty());
        QVERIFY(!report.protocol.isEmpty());
        QVERIFY(report.toolListComplete);
        QVERIFY(report.missingTools.isEmpty());
    }

    void driverDoesNotStartMcpWhenDaemonCannotBeConfirmed()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto marker = temp.filePath("probe-started");
        const auto restore = qScopeGuard([] {
            qunsetenv("ORBITE_TEST_DRIVER_STATUS");
            qunsetenv("ORBITE_TEST_DRIVER_PROBE_MARKER");
        });
        QVERIFY(qputenv("ORBITE_TEST_DRIVER_PROBE_MARKER", QFile::encodeName(marker)));
        for (const auto &status : {QByteArray("stopped"), QByteArray("unknown"), QByteArray("no-socket"),
                                   QByteArray("pinned-rejected")}) {
            QVERIFY(qputenv("ORBITE_TEST_DRIVER_STATUS", status));
            const auto report = inspectDriver(fixture());
            QCOMPARE(report.daemon, status == "stopped" ? DriverDaemon::Stopped : DriverDaemon::Unconfirmed);
            QVERIFY(report.protocol.isEmpty() && report.permissions.isEmpty() && !report.issues.isEmpty());
            QVERIFY(!report.readOnlyPermissionCheck);
            QVERIFY(!QFileInfo::exists(marker));
        }
    }

    void driverDoesNotTrustAnIncompleteToolList()
    {
        const auto restore = qScopeGuard([] { qunsetenv("ORBITE_TEST_DRIVER_TOOL_LIST"); });
        for (const auto &mode : {QByteArray("incomplete"), QByteArray("invalid-cursor")}) {
            QVERIFY(qputenv("ORBITE_TEST_DRIVER_TOOL_LIST", mode));
            const auto report = inspectDriver(fixture());
            QCOMPARE(report.daemon, DriverDaemon::Reachable);
            QVERIFY(!report.protocol.isEmpty());
            QVERIFY(!report.toolListComplete);
            QVERIFY(!report.readOnlyPermissionCheck);
            QCOMPARE(report.toolCount, 0);
            QVERIFY(report.issues.join(" ").contains("工具列表"));
        }
    }

    void driverChecksToolPagination()
    {
        const auto report = inspectDriver(fixture());
        QCOMPARE(report.version, "0.62.1");
        QCOMPARE(report.daemon, DriverDaemon::Reachable);
        QVERIFY(report.toolListComplete);
        QCOMPARE(report.toolCount, 5);
        QVERIFY(report.missingTools.isEmpty());
        QVERIFY(report.readOnlyPermissionCheck);
#ifdef Q_OS_MACOS
        QVERIFY(report.permissions.value("accessibility").toBool());
        QCOMPARE(report.permissionSource, "fixture");
#endif
    }
};

QTEST_GUILESS_MAIN(CoreTests)
#include "core_tests.moc"

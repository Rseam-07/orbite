#include "controller.h"
#include "jobs.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

namespace orbite {
namespace {

QString titleFor(const QString &text)
{
    const auto title = text.simplified().left(62);
    return title.isEmpty() ? QString("附件任务") : title;
}

bool sameDraft(const Draft &a, const Draft &b)
{
    return a.text == b.text && a.files == b.files;
}

bool preserveUnconfirmedSupplement(Thread &thread, const QString &text, qsizetype beforeReply = -1)
{
    if (thread.draft.text == text)
        return false;
    // The editor may now contain a different message, or have been cleared.
    // Keep the exact supplement in history without inserting it into the next send.
    const Message note{"system", QStringLiteral("补充未确认（仅本地保留，未自动重发）\n") +
                       text, {}, {}};
    if (beforeReply >= 0)
        thread.messages.insert(beforeReply, note);
    else
        thread.messages.append(note);
    return true;
}

QString terminalLoginCommand(const QString &program)
{
    auto path = QDir::toNativeSeparators(program);
    for (const auto ch : path) {
        const auto category = ch.category();
        if (category == QChar::Other_Control || category == QChar::Other_Format ||
            category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
            return {};
    }
#ifdef Q_OS_WIN
    // PowerShell also treats typographic single quotes as delimiters.
    for (const auto quote : QStringLiteral("'‘’‚‛"))
        path.replace(quote, QString(2, quote));
    return QStringLiteral("& '%1' acp --login").arg(path);
#else
    path.replace("'", "'\\''");
    return QStringLiteral("'%1' acp --login").arg(path);
#endif
}

struct PreparedConnection {
    Scope scope;
    DriverTarget target;
    QString driverIssue;
};

struct PreparedPrompt {
    AttachmentBatch batch;
    QJsonArray blocks;
    bool gitListsCopies = false;
    PromptImageDelivery images;
};

}

Controller::Controller(Profile &profile, QString executableOverride, QObject *parent)
    : QObject(parent), profile_(profile), executableOverride_(std::move(executableOverride)),
      projects_(profile.projects()), threads_(profile.threads())
{
    saveTimer_.setSingleShot(true);
    connect(&saveTimer_, &QTimer::timeout, this, &Controller::flushAutosave);
}

Controller::~Controller()
{
    stopAll();
}

const Thread *Controller::thread(const QString &id) const
{
    const auto found = threads_.constFind(id);
    return found != threads_.cend() ? &found.value() : nullptr;
}

QString Controller::setting(const QString &key)
{
    return profile_.setting(key);
}

void Controller::setSetting(const QString &key, const QString &value)
{
    const bool changedDriver = key == "driver" && profile_.setting(key) != value;
    profile_.setSetting(key, value);
    if (changedDriver) {
        ++driverConfigurationRevision_;
        QStringList pending;
        for (auto run = runtime_.cbegin(); run != runtime_.cend(); ++run) {
            const auto *session = thread(run.key());
            if (session && session->useCua &&
                (run->phase == Phase::Connecting || run->phase == Phase::NeedAuth))
                pending << run.key();
        }
        // These attempts can carry a pending send. Never attach the previous
        // driver or resume that send after the configured path has changed.
        for (const auto &id : pending)
            abortConnection(id, "驱动路径已更改，本次连接已取消。草稿和排队消息已保留，请手动重新连接。",
                            ConnectionRecovery::DriverUnavailable);
        emit driverConfigurationChanged();
    }
}

QString Controller::executable()
{
    return findTool("agy", executableOverride_.isEmpty() ? setting("agy") : executableOverride_);
}

QString Controller::driver()
{
    return findTool("cua-driver", setting("driver"));
}

QString Controller::openProject(const QString &directory)
{
    const auto root = canonicalDirectory(directory);
    if (root.isEmpty() || root == QDir::rootPath() || root == QDir::homePath())
        throw Failure("请选择一个具体的项目目录。");
    for (const auto &project : std::as_const(projects_)) {
        if (project.root == root) {
            if (setting("unconfirmedProject/" + project.id) == "yes")
                confirmImportedProject(project.id);
            return project.id;
        }
    }
    const Project project{newId(), root};
    profile_.save(project);
    projects_.insert(project.id, project);
    emit navigationChanged();
    return project.id;
}

void Controller::confirmImportedProject(const QString &project)
{
    const auto key = "unconfirmedProject/" + project;
    if (!projects_.contains(project) || setting(key) != "yes")
        return;

    const auto original = projects_.value(project).root;
    if (original.isEmpty() || original == QDir::rootPath() || original == QDir::homePath() ||
        canonicalDirectory(original) != original)
        throw Failure("原项目目录仍不可用。请恢复原路径；打开其他目录只会创建或打开另一个项目。");

    setSetting(key, "");
    QStringList recovered;
    for (auto it = runtime_.begin(); it != runtime_.end(); ++it) {
        const auto *session = thread(it.key());
        if (it->recovery != ConnectionRecovery::ImportedProject || !session || session->project != project)
            continue;
        it->recovery = ConnectionRecovery::None;
        it->status.clear();
        recovered.append(it.key());
    }
    emit navigationChanged();
    for (const auto &id : recovered)
        emit threadChanged(id);
}

QString Controller::newThread(const QString &project, bool isolated)
{
    if (!projects_.contains(project))
        throw Failure("请先打开项目。");
    Thread created;
    created.id = newId();
    created.project = project;
    created.isolated = isolated;
    profile_.save(created);
    threads_.insert(created.id, created);
    emit navigationChanged();
    return created.id;
}

void Controller::rename(const QString &id, const QString &title)
{
    if (!threads_.contains(id) || title.trimmed().isEmpty())
        return;
    threads_[id].title = title.trimmed().left(120);
    saveLater(id);
    emit navigationChanged();
    emit threadChanged(id);
}

void Controller::setPinned(const QString &id, bool pinned)
{
    if (!threads_.contains(id))
        return;
    threads_[id].pinned = pinned;
    saveLater(id);
    emit navigationChanged();
    emit threadChanged(id);
}

void Controller::setArchived(const QString &id, bool archived)
{
    if (!threads_.contains(id) || runtime_.value(id).busy())
        return;
    if (archived)
        closeClient(id);
    threads_[id].archived = archived;
    saveNow(id);
    emit navigationChanged();
    emit threadChanged(id);
}

void Controller::setIsolated(const QString &id, bool isolated)
{
    if (!threads_.contains(id) || !threads_[id].remote.isEmpty() || runtime_.value(id).busy() ||
        runtime_.value(id).client)
        return;
    threads_[id].isolated = isolated;
    runtime_[id].scope = {};
    saveNow(id);
    emit threadChanged(id);
}

void Controller::setCua(const QString &id, bool use)
{
    if (!threads_.contains(id) || threads_[id].archived || threads_[id].useCua == use)
        return;
    auto &run = runtime_[id];
    const bool interrupt = !use && run.phase == Phase::Running;
    const bool cancelPreparation = !use && (run.phase == Phase::Connecting || run.phase == Phase::Preparing);
    if (use && run.busy())
        return;
    if (use && driver().isEmpty())
        throw Failure("请先在设置中指定已安装的 Cua Driver。");
    closeClient(id);
    auto &thread = threads_[id];
    thread.useCua = use;
    if (interrupt) {
        // We closed this session's ACP link, not the system-wide driver.
        // An action already handed to that driver may have completed.
        thread.interrupted = true;
        run.status = "已停用本会话的 Computer Use。本轮结果未确认，排队消息未发送。";
    } else if (cancelPreparation) {
        run.status = "已停用本会话的 Computer Use。已取消连接或准备，草稿和排队消息保留。";
    }
    if (!saveNow(id)) {
        // The local detach above must take effect even when storage is busy.
        // Retry persisting the current mode independently of engine output.
        saveLater(id);
    }
    emit navigationChanged();
    emit threadChanged(id);
    if (interrupt)
        emit transcriptChanged(id);
    if (interrupt || cancelPreparation)
        emit statusMessage(run.status);
}

void Controller::setDraft(const QString &id, const Draft &draft)
{
    if (!threads_.contains(id) || threads_[id].archived || sameDraft(threads_[id].draft, draft))
        return;
    threads_[id].draft = draft;
    saveLater(id);
    emit threadChanged(id);
}

void Controller::queueDraft(const QString &id)
{
    const auto runtime = runtime_.constFind(id);
    if (!threads_.contains(id) || runtime == runtime_.cend() || runtime->phase != Phase::Running ||
        runtime->cancelPending || !runtime->steering.isEmpty())
        return; // The draft still contains the in-flight supplement until its acknowledgement.
    auto &thread = threads_[id];
    if (thread.draft.empty() || !thread.queued.empty())
        return;
    thread.queued = std::exchange(thread.draft, {});
    auto &run = runtime_[id];
    run.autoRunQueued = saveNow(id, false);
    if (!run.autoRunQueued) {
        thread.draft = std::exchange(thread.queued, {});
        saveLater(id);
        emit statusMessage("未能保存排队消息，内容仍在草稿中。");
    } else {
        ++run.draftTransfer;
    }
    emit threadChanged(id);
}

void Controller::restoreQueue(const QString &id)
{
    if (!threads_.contains(id) || runtime_.value(id).source == SendSource::Queue ||
        runtime_.value(id).queueInFlight)
        return;
    auto &thread = threads_[id];
    if (thread.queued.empty())
        return;
    // Withdraw automatic execution even if the editor is occupied, a write
    // fails, or this turn's follow-up is already headed for the event loop.
    auto &run = runtime_[id];
    run.autoRunQueued = false;
    ++run.queueWithdrawal;
    if (!thread.draft.empty()) {
        emit threadChanged(id);
        emit statusMessage("已暂停排队消息，两条草稿均保留。编辑框空出后可取回。");
        return;
    }
    thread.draft = std::exchange(thread.queued, {});
    if (!saveNow(id, false)) {
        thread.queued = std::exchange(thread.draft, {});
        saveLater(id);
        emit statusMessage("未能取回排队消息，内容仍在队列中，不会自动运行。");
    } else {
        ++run.draftTransfer;
    }
    emit threadChanged(id);
}

void Controller::saveLater(const QString &id)
{
    dirty_.insert(id);
    if (!shuttingDown_ && !saveTimer_.isActive()) {
        autosaveRetries_ = 0;
        saveTimer_.start(350);
    }
}

bool Controller::saveNow(const QString &id, bool reportError)
{
    try {
        profile_.save(threads_.value(id));
        dirty_.remove(id);
        if (failedAutosaves_.remove(id))
            emit autosaveStateChanged(id);
        return true;
    } catch (const Failure &error) {
        dirty_.insert(id);
        if (reportError)
            emit statusMessage(error.text);
        return false;
    }
}

bool Controller::retryAutosave(const QString &id)
{
    if (shuttingDown_ || !failedAutosaves_.contains(id) || !dirty_.contains(id))
        return false;
    if (saveNow(id, false))
        return true;
    emit statusMessage("会话仍未保存，请检查存储空间或写入权限后重试。");
    return false;
}

void Controller::flushAutosave()
{
    if (shuttingDown_)
        return;
    const auto changed = dirty_;
    for (const auto &id : changed)
        saveNow(id, false);
    if (dirty_.isEmpty()) {
        autosaveRetries_ = 0;
        return;
    }
    // Retry the current dirty state, not a snapshot of any earlier revision.
    if (autosaveRetries_ < 2) {
        saveTimer_.start(600 * (1 + autosaveRetries_++));
        return;
    }
    const auto failed = dirty_;
    for (const auto &id : failed) {
        if (!failedAutosaves_.contains(id)) {
            failedAutosaves_.insert(id);
            emit autosaveStateChanged(id);
        }
    }
}

bool Controller::flush()
{
    saveTimer_.stop();
    autosaveRetries_ = 0;
    const auto changed = dirty_;
    for (const auto &id : changed)
        saveNow(id);
    if (!dirty_.isEmpty() && !shuttingDown_)
        saveTimer_.start(600);
    return dirty_.isEmpty();
}

QString Controller::projectRoot(const QString &project)
{
    if (!projects_.contains(project))
        throw Failure("请先打开项目。");
    const auto path = projects_.value(project).root;
    if (setting("unconfirmedProject/" + project) == "yes")
        throw Failure("这是从 0.7 导入的项目。首次使用前，请通过「打开项目」打开导入前的原目录。");
    if (path.isEmpty() || canonicalDirectory(path) != path)
        throw Failure("项目目录不可用，请重新选择。");
    return path;
}

bool Controller::busy() const
{
    if (applying() || driverTesting_)
        return true;
    for (const auto &run : runtime_) {
        if (run.busy())
            return true;
    }
    return false;
}

bool Controller::conflicting(const QString &id, const QString &path) const
{
    if (pathsOverlap(mutationTarget_, path))
        return true;
    for (auto other = runtime_.cbegin(); other != runtime_.cend(); ++other) {
        if (other.key() != id && (other->phase == Phase::Preparing || other->phase == Phase::Running) &&
            pathsOverlap(other->scope.cwd, path))
            return true;
    }
    return false;
}

void Controller::connectThread(const QString &id)
{
    if (!threads_.contains(id) || threads_[id].archived || runtime_.value(id).phase != Phase::Offline)
        return;
    try {
        const auto &thread = threads_[id];
        if (setting("unconfirmedProject/" + thread.project) == "yes") {
            abortConnection(id, QString("这是 0.7 导入的会话，请确认原项目目录：%1。确认不会连接或发送草稿。")
                                    .arg(QDir::toNativeSeparators(projects_.value(thread.project).root)),
                            ConnectionRecovery::ImportedProject);
            return;
        }
        const auto root = projectRoot(thread.project);
        const auto program = executable();
        const auto extension = thread.useCua ? driver() : QString();
        if (program.isEmpty()) {
            abortConnection(id, "找不到 Antigravity CLI（agy）。装好后可以重试，或手动指定路径。",
                            ConnectionRecovery::MissingCli);
            return;
        }
        if (thread.useCua && extension.isEmpty()) {
            abortConnection(id, "找不到此会话启用的 Cua Driver。请在设置中指定驱动，或停用后重连。",
                            ConnectionRecovery::DriverUnavailable);
            return;
        }
        auto &run = runtime_[id];
        run.phase = Phase::Connecting;
        const auto attempt = std::make_shared<std::atomic_bool>(false);
        run.connectionAttempt = attempt;
        run.recovery = ConnectionRecovery::None;
        run.terminalLogin.clear();
        run.status = thread.useCua ? "正在检查 Computer Use 桌面服务…" :
                     thread.isolated ? "正在准备独立工作树…" : "正在连接 Antigravity…";
        run.cancelPending = false;
        emit navigationChanged();
        emit threadChanged(id);
        runJob(this, [root, directory = profile_.directory(), id, isolated = thread.isolated, extension, attempt] {
            const auto checkCancelled = [&] {
                if (attempt->load(std::memory_order_relaxed))
                    throw Failure("已取消连接。");
            };
            checkCancelled();
            DriverTarget target;
            if (!extension.isEmpty()) {
                try {
                    target = resolveDriverTarget(extension);
                } catch (const Failure &error) {
                    return PreparedConnection{{}, {}, error.text};
                }
            }
            // A detached probe may still finish. Do not start Git preparation
            // for a conversation that has stopped waiting for it.
            checkCancelled();
            return PreparedConnection{openScope(root, directory, id, isolated, true), target, {}};
        }, [this, id, program, attempt](const JobResult<PreparedConnection> &result) {
            const auto run = runtime_.constFind(id);
            if (shuttingDown_ || run == runtime_.cend() || run->phase != Phase::Connecting ||
                run->connectionAttempt != attempt)
                return;
            if (runtime_[id].cancelPending) {
                abortConnection(id, "已取消连接。", ConnectionRecovery::None);
            } else if (!result.value) {
                abortConnection(id, result.error);
            } else if (!result.value->driverIssue.isEmpty()) {
                abortConnection(id, result.value->driverIssue, ConnectionRecovery::DriverUnavailable);
            } else {
                attachClient(id, result.value->scope, program, result.value->target);
            }
        });
    } catch (const Failure &error) {
        abortConnection(id, error.text);
    }
}

void Controller::attachClient(const QString &id, const Scope &scope, const QString &program, const DriverTarget &driver)
{
    auto &run = runtime_[id];
    run.scope = scope;
    run.status = "正在连接 Antigravity…";
    auto *client = new AcpClient(program, scope.cwd, this, AcpClient::QuestionSupport::Form);
    run.client = client;
    emit threadChanged(id);

    connect(client, &AcpClient::connectionError, this, [this, id](const auto &error) { abortConnection(id, error); });
    connect(client, &AcpClient::disconnected, this, [this, id](const auto &error) { disconnected(id, error); });
    connect(client, &AcpClient::needsAuthentication, this, [this, id, program](bool available) {
        auto &run = runtime_[id];
        run.phase = Phase::NeedAuth;
        run.authAvailable = available;
        if (!available) {
            const auto command = terminalLoginCommand(program);
            abortConnection(id, command.isEmpty()
                ? "此 CLI 需要在终端登录，但其路径含不可显示字符。请在设置中选择常规路径。草稿已保留。"
                : "此 CLI 需要在终端登录。草稿已保留。", ConnectionRecovery::TerminalLogin, command);
            return;
        }
        run.status = "等待 Google 登录";
        emit threadChanged(id);
        emit navigationChanged();
    });
    connect(client, &AcpClient::connected, this, [this, id](const QString &remote, const QList<Message> &history) {
        auto &thread = threads_[id];
        auto &run = runtime_[id];
        thread.remote = remote;
        // Do not replace a local transcript: its displayed assistant-turn
        // ordinals remain valid across reconnects.
        if (thread.messages.isEmpty() && !history.isEmpty())
            thread.messages = history;
        run.status = "已连接";
        run.phase = Phase::Ready;
        run.authAvailable = false;
        saveNow(id);
        emit threadChanged(id);
        emit transcriptChanged(id);
        emit navigationChanged();
        if (run.source != SendSource::None)
            beginSend(id);
    });
    const auto changed = [this, id] { emit threadChanged(id); };
    connect(client, &AcpClient::optionsChanged, this, changed);
    connect(client, &AcpClient::permissionsChanged, this, [this, id] {
        emit navigationChanged();
        emit threadChanged(id);
    });
    connect(client, &AcpClient::questionChanged, this, [this, id, client] {
        if (shuttingDown_ || runtime_.value(id).client.data() != client)
            return;
        emit navigationChanged();
        emit threadChanged(id);
        emit transcriptChanged(id);
    });
    connect(client, &AcpClient::delta, this, [this, id](const QString &text) {
        auto &thread = threads_[id];
        const auto index = runtime_[id].replyIndex;
        if (index >= 0 && index < thread.messages.size()) {
            thread.messages[index].text += text;
            saveLater(id);
            emit transcriptChanged(id);
        }
    });
    connect(client, &AcpClient::plan, this, [this, id](const QJsonArray &entries) {
        auto &thread = threads_[id];
        thread.plan = {};
        for (const auto &entry : entries) {
            if (thread.plan.size() == 128)
                break;
            const auto row = entry.toObject();
            thread.plan.append(QJsonObject{{"content", row.value("content").toString().left(1000)},
                                           {"status", row.value("status").toString().left(80)}});
        }
        saveLater(id);
        emit transcriptChanged(id);
    });
    connect(client, &AcpClient::tool, this, [this, id](const QJsonObject &tool) {
        auto &thread = threads_[id];
        const auto index = runtime_[id].replyIndex;
        if (index < 0 || index >= thread.messages.size())
            return;
        const auto toolId = tool.value("toolCallId").toString();
        auto &log = thread.messages[index].tools;
        QJsonObject row{{"id", toolId}, {"title", tool.value("title").toString("工具操作").left(600)},
                        {"status", tool.value("status").toString().left(80)}};
        bool found = false;
        for (qsizetype i = 0; i < log.size(); ++i) {
            const auto old = log.at(i).toObject();
            if (old.value("id").toString() != toolId || toolId.isEmpty())
                continue;
            if (!tool.contains("title"))
                row.insert("title", old.value("title"));
            if (!tool.contains("status"))
                row.insert("status", old.value("status"));
            log.replace(i, row);
            found = true;
            break;
        }
        if (!found) {
            if (log.size() == 250)
                log.removeFirst();
            log.append(row);
        }
        saveLater(id);
        emit transcriptChanged(id);
    });
    connect(client, &AcpClient::fileChange, this, [this, id](const QString &path, const QString &before, const QString &after) {
        auto &diffs = threads_[id].diffs;
        if (diffs.size() >= 64 && !diffs.contains(path))
            return;
        const auto earlier = diffs.value(path).toObject();
        diffs.insert(path, QJsonObject{{"before", earlier.value("before").toString(before)}, {"after", after}});
        saveLater(id);
        emit transcriptChanged(id);
    });
    connect(client, &AcpClient::notice, this, &Controller::statusMessage);
    connect(client, &AcpClient::turnEnded, this, [this, id](const auto &reason, const auto &error) { endTurn(id, reason, error); });
    connect(client, &AcpClient::steeringEnded, this, [this, id](const QString &text, const QString &error) {
        auto &run = runtime_[id];
        auto &thread = threads_[id];
        run.steering.clear();
        if (error.isEmpty()) {
            const Message note{"steer", text, {}, {}};
            const auto position = run.replyIndex;
            if (position >= 0) {
                thread.messages.insert(position, note);
                ++run.replyIndex;
            } else {
                thread.messages.append(note);
            }
            if (thread.draft.text == text)
                thread.draft.text.clear();
        } else {
            if (preserveUnconfirmedSupplement(thread, text, run.replyIndex) && run.replyIndex >= 0)
                ++run.replyIndex;
            emit statusMessage(error);
        }
        // The engine may stay quiet after acknowledging a supplement. Keep
        // local retry independent of further output or resending the request.
        if (!saveNow(id))
            saveLater(id);
        emit threadChanged(id);
        emit transcriptChanged(id);
    });
    const auto &thread = threads_[id];
    client->open(thread.remote, thread.messages.isEmpty(), driver);
}

void Controller::authenticate(const QString &id)
{
    auto &run = runtime_[id];
    if (run.phase != Phase::NeedAuth || !run.client || !run.authAvailable)
        return;
    run.phase = Phase::Connecting;
    run.status = "正在等待浏览器确认登录…";
    emit threadChanged(id);
    emit navigationChanged();
    run.client->authenticate();
}

void Controller::send(const QString &id, SendSource source)
{
    if (!threads_.contains(id) || threads_[id].archived || runtime_.value(id).busy())
        return;
    const auto &thread = threads_[id];
    auto &run = runtime_[id];
    const auto draft = source == SendSource::Queue ? thread.queued : thread.draft;
    if (draft.empty())
        return;
    if (draft.text.size() > 100000) {
        emit statusMessage("消息超过 100,000 个字符。");
        return;
    }
    run.outbound = draft;
    run.source = source;
    if (run.phase == Phase::Ready)
        beginSend(id);
    else if (run.phase == Phase::Offline)
        connectThread(id);
    else
        emit threadChanged(id);
}

QString Controller::retainedAttachmentDirectory(const QString &id, const QString &batch) const
{
    const auto *session = thread(id);
    if (!session || batch.isEmpty())
        return {};
    static const QRegularExpression turnName(QStringLiteral("^turn-[A-Za-z0-9]{6}$"));
    const QFileInfo turn(batch);
    if (!turn.isAbsolute() || !turnName.match(turn.fileName()).hasMatch())
        return {};
    const auto container = turn.absolutePath();
    const QFileInfo containerInfo(container);
    if (containerInfo.fileName() != QStringLiteral(".orbit-attachments"))
        return {};

    // Persisted paths do not grant access to arbitrary directories. Recognize only the
    // project's own staging tree or this session's worktree (including the legacy Mac location).
    const auto cwd = containerInfo.absolutePath();
    const auto project = projects_.value(session->project).root;
    bool recognized = !project.isEmpty() && cwd == project;
    if (!recognized && validId(id)) {
        const auto storage = canonicalDirectory(profile_.directory());
        recognized = !storage.isEmpty() && cwd == storage + "/worktrees/" + id + "/checkout";
#ifdef Q_OS_MACOS
        recognized = recognized || cwd == QDir::homePath() +
            "/Library/Application Support/orbit-antigravity/worktrees/" + id + "/checkout";
#endif
    }
    if (!recognized || turn.isSymLink() || containerInfo.isSymLink() || canonicalDirectory(batch) != batch)
        return {};
    return batch;
}

void Controller::beginSend(const QString &id)
{
    auto &run = runtime_[id];
    auto &thread = threads_[id];
    if (!run.client || run.phase != Phase::Ready || run.source == SendSource::None)
        return;
    // Connection or browser sign-in can finish long after Send was clicked.
    // Never stage or dispatch the old snapshot if the user revised its source.
    const auto &confirmedSource = run.source == SendSource::Queue ? thread.queued : thread.draft;
    if (!sameDraft(confirmedSource, run.outbound)) {
        resetPending(run);
        run.autoRunQueued = false;
        emit threadChanged(id);
        emit navigationChanged();
        emit statusMessage("连接期间草稿已更改，未发送。请确认内容后重新发送。");
        return;
    }
    const bool cuaBusy = thread.useCua && !driverCheckAllowed();
    if (conflicting(id, run.scope.cwd) || cuaBusy) {
        run.status = cuaBusy ? "桌面控制正在被另一项操作使用。" : "项目目录正由另一会话或交付操作使用。";
        resetPending(run);
        run.autoRunQueued = false;
        emit threadChanged(id);
        emit statusMessage(run.status);
        return;
    }
    run.phase = Phase::Preparing;
    run.preparationError.clear();
    run.status = "正在准备消息…";
    run.cancelPending = false;
    run.cancelStaging = std::make_shared<std::atomic_bool>(false);
    const auto cancelStaging = run.cancelStaging;
    const auto outbound = run.outbound;
    const auto cwd = run.scope.cwd;
    const auto images = run.client->supportsImages();
    emit navigationChanged();
    emit threadChanged(id);
    runJob(this, [outbound, cwd, images, cancelStaging] {
        auto batch = stageAttachments(cwd, outbound.files, cancelStaging.get());
        const auto text = outbound.text.trimmed().isEmpty() ? QString("请查看我附带的资料。") : outbound.text;
        PromptImageDelivery delivery;
        auto blocks = promptContent(text, cwd, batch, images, &delivery);
        if (cancelStaging->load(std::memory_order_relaxed))
            throw Failure("附件准备已取消。");
        const bool gitListsCopies = gitListsAttachmentCopies(cwd, batch.directory);
        if (cancelStaging->load(std::memory_order_relaxed))
            throw Failure("附件准备已取消。");
        return PreparedPrompt{std::move(batch), std::move(blocks), gitListsCopies, delivery};
    }, [this, id, outbound, cancelStaging](const JobResult<PreparedPrompt> &result) {
        auto &run = runtime_[id];
        const bool current = run.cancelStaging == cancelStaging;
        if (!current || shuttingDown_ || run.phase != Phase::Preparing || !run.client || run.cancelPending || !result.value) {
            if (current && run.phase == Phase::Preparing) {
                run.phase = run.client && run.client->ready() ? Phase::Ready : Phase::Offline;
                run.status = run.cancelPending ? "已取消发送，草稿已保留。" : result.error;
                if (!run.cancelPending && !outbound.files.isEmpty() && !result.error.isEmpty()) {
                    const auto retained = run.source == SendSource::Queue ? QString("排队消息") : QString("草稿");
                    run.preparationError = QString("附件准备失败，%1已保留，未发送。%2")
                                               .arg(retained, result.error);
                }
                resetPending(run);
                run.autoRunQueued = false;
                emit threadChanged(id);
                emit navigationChanged();
                // Show a file-specific error beside its own draft, not in another
                // conversation's shared status bar.
                if (run.preparationError.isEmpty() && !run.status.isEmpty())
                    emit statusMessage(run.status);
            }
            return;
        }
        run.cancelStaging.reset();
        auto &thread = threads_[id];
        const bool queued = run.source == SendSource::Queue;
        Message message{"user", outbound.text, {}, {}, result.value->batch.directory,
                        result.value->batch.skipped, result.value->images.embedded,
                        result.value->images.linked};
        for (const auto &file : result.value->batch.files)
            message.attachments << file.name;
        const auto oldTitle = thread.title;
        if (thread.title == "新会话")
            thread.title = titleFor(outbound.text);
        thread.messages.append(message);
        thread.messages.append({"assistant", {}, {}, {}});
        run.replyIndex = thread.messages.size() - 1;
        const auto previousDraft = queued ? thread.queued : thread.draft;
        auto &sourceDraft = queued ? thread.queued : thread.draft;
        if (sameDraft(sourceDraft, outbound))
            sourceDraft = {};
        const auto previousPlan = std::exchange(thread.plan, {});
        const bool previouslyInterrupted = thread.interrupted;
        thread.interrupted = true;
        thread.updated = QDateTime::currentDateTimeUtc();
        if (!saveNow(id)) {
            thread.title = oldTitle;
            thread.messages.removeLast();
            thread.messages.removeLast();
            sourceDraft = previousDraft;
            thread.plan = previousPlan;
            thread.interrupted = previouslyInterrupted;
            run.replyIndex = -1;
            run.phase = Phase::Ready;
            run.status = "未能保存会话，消息保留在草稿中。";
            resetPending(run);
            run.autoRunQueued = false;
            emit navigationChanged();
            emit threadChanged(id);
            return;
        }
        result.value->batch.retain();
        run.queueInFlight = queued;
        run.phase = Phase::Running;
        run.status = "运行中";
        QStringList attachmentNotices;
        if (result.value->gitListsCopies)
            attachmentNotices << "Git 可看到本轮的附件副本（.orbit-attachments），提交前请确认没有误选。";
        if (result.value->batch.skipped)
            attachmentNotices << QString("附件已跳过 %1 个链接、依赖或常见凭据条目。").arg(result.value->batch.skipped);
        if (!attachmentNotices.isEmpty())
            emit statusMessage(attachmentNotices.join(" "));
        run.client->prompt(result.value->blocks);
        emit navigationChanged();
        emit threadChanged(id);
        emit transcriptChanged(id);
    });
}

void Controller::steer(const QString &id)
{
    if (!threads_.contains(id))
        return;
    auto &run = runtime_[id];
    const auto &draft = threads_[id].draft;
    if (run.phase != Phase::Running || run.cancelPending || !run.client || !run.client->canSteer() ||
        !draft.files.isEmpty() || draft.text.trimmed().isEmpty() || draft.text.size() > 100000)
        return;
    run.steering = draft.text;
    run.client->steer(draft.text);
    emit threadChanged(id);
}

void Controller::stop(const QString &id)
{
    if (!runtime_.contains(id))
        return;
    auto &run = runtime_[id];
    if (run.cancelPending)
        return;
    run.autoRunQueued = false;
    if (run.phase == Phase::Running && run.client) {
        run.cancelPending = true;
        run.status = "正在停止…";
        run.client->cancel();
        emit threadChanged(id);
    } else if (run.phase == Phase::Preparing || (run.phase == Phase::Connecting && !run.client)) {
        run.cancelPending = true;
        if (run.connectionAttempt)
            run.connectionAttempt->store(true, std::memory_order_relaxed);
        if (run.cancelStaging)
            run.cancelStaging->store(true, std::memory_order_relaxed);
        run.status = "正在取消准备…";
        emit threadChanged(id);
    } else if (run.phase == Phase::Connecting || run.phase == Phase::NeedAuth) {
        abortConnection(id, "连接已取消，草稿已保留。", ConnectionRecovery::None);
    }
}

void Controller::decide(const QString &id, const QString &key, bool allow)
{
    auto client = runtime_.value(id).client;
    if (client)
        client->decide(key, allow);
}

bool Controller::answerQuestion(const QString &id, AcpClient *expected, quint64 serial,
                                AcpClient::QuestionDecision decision, const QJsonObject &answers)
{
    const auto *target = thread(id);
    const auto run = runtime_.value(id);
    return target && !target->archived && run.phase == Phase::Running && !run.cancelPending &&
        expected && run.client.data() == expected && run.client->answerQuestion(serial, decision, answers);
}

void Controller::configure(const QString &id, const QString &option, const QString &value)
{
    const auto run = runtime_.value(id);
    if (run.phase == Phase::Ready && run.client)
        run.client->configure(option, value);
}

void Controller::resetPending(Runtime &run)
{
    run.source = SendSource::None;
    run.outbound = {};
    run.cancelPending = false;
    if (run.cancelStaging) {
        run.cancelStaging->store(true, std::memory_order_relaxed);
        run.cancelStaging.reset();
    }
    run.queueInFlight = false;
    run.authAvailable = false;
}

void Controller::abortConnection(const QString &id, const QString &error,
                                 ConnectionRecovery recovery, const QString &terminalLogin)
{
    closeClient(id);
    auto &run = runtime_[id];
    run.status = error;
    run.terminalLogin = terminalLogin;
    run.recovery = recovery;
    // Recovery belongs to this session; never replace another pane's help
    // with an unscoped toast from a background connection.
    emit navigationChanged();
    emit threadChanged(id);
}

void Controller::disconnected(const QString &id, const QString &error)
{
    auto &run = runtime_[id];
    if (run.phase != Phase::Running) {
        abortConnection(id, error);
        return;
    }
    closeClient(id);
    run.status = "连接中断，本轮结果未确认。";
    threads_[id].interrupted = true;
    saveNow(id);
    emit transcriptChanged(id);
    emit navigationChanged();
    emit threadChanged(id);
    emit statusMessage(error);
}

void Controller::closeClient(const QString &id)
{
    auto &run = runtime_[id];
    if (run.connectionAttempt) {
        run.connectionAttempt->store(true, std::memory_order_relaxed);
        run.connectionAttempt.reset();
    }
    if (!run.steering.isEmpty()) {
        auto thread = threads_.find(id);
        if (thread != threads_.end() && preserveUnconfirmedSupplement(*thread, run.steering))
            saveLater(id);
    }
    if (run.client) {
        auto *client = run.client.data();
        disconnect(client, nullptr, this, nullptr);
        if (client->active())
            client->cancel();
        client->close();
        client->deleteLater();
        run.client.clear();
    }
    run.phase = Phase::Offline;
    run.status.clear();
    run.terminalLogin.clear();
    run.recovery = ConnectionRecovery::None;
    run.replyIndex = -1;
    run.steering.clear();
    run.autoRunQueued = false;
    resetPending(run);
}

void Controller::endTurn(const QString &id, const QString &reason, const QString &error)
{
    auto &run = runtime_[id];
    auto &thread = threads_[id];
    const bool retryAllowed = !error.isEmpty() && run.replyIndex == thread.messages.size() - 1 &&
                              run.replyIndex >= 0 && thread.messages.last().text.isEmpty() &&
                              thread.messages.last().tools.isEmpty();
    if (run.replyIndex == thread.messages.size() - 1 && run.replyIndex >= 0 &&
        thread.messages.last().text.isEmpty() && thread.messages.last().tools.isEmpty())
        thread.messages.removeLast();
    if (!error.isEmpty()) {
        if (retryAllowed) {
            auto &target = run.queueInFlight ? thread.queued : thread.draft;
            if (target.empty())
                target = run.outbound;
        }
        thread.messages.append({"system", error, {}, {}});
    }
    // The engine may complete normally before its cancel notification arrives.
    const bool next = error.isEmpty() && reason == "end_turn" && !run.cancelPending &&
                      run.autoRunQueued && !thread.queued.empty();
    const QPointer<AcpClient> readyClient = run.client;
    const auto queueWithdrawal = run.queueWithdrawal;
    run.autoRunQueued = false;
    run.phase = Phase::Ready;
    run.replyIndex = -1;
    thread.interrupted = false;
    if (!error.isEmpty())
        run.status = "请求失败，详情已保留。";
    else if (reason == "cancelled")
        run.status = "已停止";
    else if (reason == "end_turn")
        run.status = "本轮完成";
    else
        run.status = "本轮结束 · " + reason;
    resetPending(run);
    const bool saved = saveNow(id, !next);
    if (!saved) {
        saveLater(id);
        if (next)
            emit statusMessage("本轮结果尚未保存，排队消息已暂停。保存恢复后也不会自动发送。");
    }
    emit navigationChanged();
    emit threadChanged(id);
    emit transcriptChanged(id);
    // Don't send a new turn on top of an outcome we couldn't record.
    // A later save retry does not re-arm the queue.
    if (next && saved && !shuttingDown_) {
        const Draft expected = thread.queued;
        QTimer::singleShot(0, this, [this, id, expected, readyClient, queueWithdrawal] {
            const auto &current = runtime_.value(id);
            if (!shuttingDown_ && readyClient && current.client == readyClient && current.phase == Phase::Ready &&
                current.queueWithdrawal == queueWithdrawal && threads_.contains(id) &&
                sameDraft(threads_[id].queued, expected))
                send(id, SendSource::Queue);
        });
    }
}

void Controller::listRemote(const QString &projectId)
{
    if (historyClient_)
        return;
    try {
        const auto program = executable();
        if (program.isEmpty())
            throw Failure("找不到 agy。");
        auto *client = new AcpClient(program, projectRoot(projectId), this);
        historyClient_ = client;
        const auto dispose = [this, client] {
            disconnect(client, nullptr, this, nullptr);
            client->close();
            client->deleteLater();
            historyClient_.clear();
        };
        connect(client, &AcpClient::sessionsListed, this, [this, dispose, projectId](const auto &threads) {
            // The list belongs to the client, which is scheduled for disposal.
            const auto copy = threads;
            dispose();
            emit remoteSessions(projectId, copy);
        });
        const auto failed = [this, dispose](const QString &message) {
            dispose();
            emit remoteFailed(message);
        };
        connect(client, &AcpClient::connectionError, this, failed);
        connect(client, &AcpClient::disconnected, this, failed);
        connect(client, &AcpClient::needsAuthentication, this, [this, failed, dispose, program, projectId](bool available) {
            if (available) {
                emit remoteAuthentication(true);
                return;
            }
            const auto command = terminalLoginCommand(program);
            if (command.isEmpty()) {
                failed("此 CLI 需要在终端登录，但其路径含不可显示字符。请在设置中选择常规路径。");
                return;
            }
            dispose();
            emit remoteTerminalLogin(projectId, command);
        });
        client->listSessions();
    } catch (const Failure &error) {
        emit remoteFailed(error.text);
    }
}

void Controller::authenticateRemote()
{
    if (historyClient_)
        historyClient_->authenticate();
}

void Controller::cancelRemote()
{
    if (!historyClient_)
        return;
    auto *client = historyClient_.data();
    disconnect(client, nullptr, this, nullptr);
    client->close();
    client->deleteLater();
    historyClient_.clear();
}

int Controller::importRemote(const QString &projectId, const QList<RemoteThread> &sessions)
{
    const auto path = projectRoot(projectId);
    QSet<QString> known;
    for (const auto &thread : std::as_const(threads_)) {
        if (thread.project == projectId)
            known.insert(thread.remote);
    }
    QList<Thread> pending;
    for (const auto &session : sessions) {
        if (session.root != path || session.id.isEmpty() || known.contains(session.id))
            continue;
        Thread thread;
        thread.id = newId();
        thread.project = projectId;
        thread.remote = session.id;
        thread.title = session.title.trimmed().isEmpty() ? QString("导入的会话") : session.title.left(120);
        if (session.updated.isValid())
            thread.updated = session.updated;
        pending.append(thread);
        known.insert(session.id);
    }
    if (pending.isEmpty())
        return 0;
    profile_.saveImportedThreads(pending);
    for (const auto &thread : std::as_const(pending))
        threads_.insert(thread.id, thread);
    emit navigationChanged();
    return static_cast<int>(pending.size());
}

int Controller::importLegacy(const QByteArray &json)
{
    flush();
    const auto count = profile_.importOrbit07(json);
    projects_ = profile_.projects();
    const auto loaded = profile_.threads();
    for (const auto &thread : loaded) {
        if (!threads_.contains(thread.id))
            threads_.insert(thread.id, thread);
    }
    emit navigationChanged();
    return count;
}

Scope Controller::scopeFor(const QString &id, bool requireIdle)
{
    if (!threads_.contains(id))
        throw Failure("请先选择会话。");
    const auto run = runtime_.value(id);
    if (requireIdle && (run.busy() || applying()))
        throw Failure("请等当前任务或交付操作完成。");
    const auto &thread = threads_[id];
    const auto root = projectRoot(thread.project);
    return {root, thread.isolated ? run.scope.cwd : root, run.scope.base, run.scope.branch};
}

void Controller::deliver(const QString &id, const Patch &patch)
{
    const auto scope = scopeFor(id, true);
    if (!threads_[id].isolated || conflicting(id, scope.root) ||
        (!scope.cwd.isEmpty() && conflicting(id, scope.cwd)))
        throw Failure("工作树或目标项目正在被其他操作使用。");
    mutationTarget_ = scope.root;
    emit threadChanged(id);
    runJob(this, [target = scope.root, patch] {
        applyPatch(target, patch);
        return patch.paths.size();
    }, [this, id](const JobResult<qsizetype> &result) {
        mutationTarget_.clear();
        emit threadChanged(id);
        emit statusMessage(result.value ? QString("已应用 %1 个文件，改动留在目标项目工作区。").arg(*result.value) :
                           "应用补丁失败：" + result.error);
    });
}

bool Controller::driverCheckAllowed() const
{
    if (driverTesting_)
        return false;
    for (auto run = runtime_.cbegin(); run != runtime_.cend(); ++run) {
        if ((run->phase == Phase::Preparing || run->phase == Phase::Running) && threads_.value(run.key()).useCua)
            return false;
    }
    return true;
}

void Controller::stopAll()
{
    if (shuttingDown_)
        return;
    shuttingDown_ = true;
    for (const auto &id : runtime_.keys())
        closeClient(id);
    if (historyClient_) {
        auto *client = historyClient_.data();
        disconnect(client, nullptr, this, nullptr);
        client->close();
    }
    flush();
}

}

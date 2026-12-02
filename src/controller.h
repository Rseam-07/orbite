#pragma once

#include "acp.h"
#include "attachments.h"
#include "profile.h"
#include "workspace.h"

#include <QPointer>
#include <memory>

namespace orbite {

enum class Phase { Offline, Connecting, NeedAuth, Ready, Preparing, Running };
enum class SendSource { None, Composer, Queue };
enum class ConnectionRecovery { None, Failed, MissingCli, DriverUnavailable, TerminalLogin, ImportedProject };

struct Runtime {
    QPointer<AcpClient> client;
    Scope scope;
    Phase phase = Phase::Offline;
    QString status;
    bool authAvailable = false;
    QString terminalLogin;
    ConnectionRecovery recovery = ConnectionRecovery::None;
    std::shared_ptr<std::atomic_bool> connectionAttempt;
    bool cancelPending = false;
    std::shared_ptr<std::atomic_bool> cancelStaging;
    QString preparationError;
    bool autoRunQueued = false;
    quint64 queueWithdrawal = 0;
    quint64 draftTransfer = 0;
    bool queueInFlight = false;
    SendSource source = SendSource::None;
    Draft outbound;
    QString steering;
    int replyIndex = -1;

    bool waitingForQuestion() const { return phase == Phase::Running && !cancelPending && client && client->hasQuestion(); }
    bool busy() const { return phase == Phase::Connecting || phase == Phase::Preparing || phase == Phase::Running; }
};

class Controller : public QObject {
    Q_OBJECT
public:
    explicit Controller(Profile &profile, QString executableOverride = {}, QObject *parent = nullptr);
    ~Controller() override;

    const QMap<QString, Project> &projects() const { return projects_; }
    const QMap<QString, Thread> &threads() const { return threads_; }
    const Thread *thread(const QString &id) const;
    Runtime runtime(const QString &id) const { return runtime_.value(id); }
    bool busy() const;
    bool applying() const { return !mutationTarget_.isEmpty(); }
    QString profileDirectory() const { return profile_.directory(); }
    QString retainedAttachmentDirectory(const QString &id, const QString &batch) const;
    QString setting(const QString &key);
    void setSetting(const QString &key, const QString &value);
    QString executable();
    QString driver();
    quint64 driverConfigurationRevision() const { return driverConfigurationRevision_; }
    QString openProject(const QString &directory);
    void confirmImportedProject(const QString &project);
    QString newThread(const QString &project, bool isolated = false);
    void rename(const QString &id, const QString &title);
    void setPinned(const QString &id, bool pinned);
    void setArchived(const QString &id, bool archived);
    void setIsolated(const QString &id, bool isolated);
    void setCua(const QString &id, bool use);
    void setDraft(const QString &id, const Draft &draft);
    void queueDraft(const QString &id);
    void restoreQueue(const QString &id);
    bool flush();
    bool retryAutosave(const QString &id);
    bool autosaveFailed(const QString &id) const { return failedAutosaves_.contains(id); }

    void connectThread(const QString &id);
    void authenticate(const QString &id);
    void send(const QString &id, SendSource source = SendSource::Composer);
    void steer(const QString &id);
    void stop(const QString &id);
    void decide(const QString &id, const QString &key, bool allow);
    bool answerQuestion(const QString &id, AcpClient *expected, quint64 serial,
                        AcpClient::QuestionDecision decision, const QJsonObject &answers);
    void configure(const QString &id, const QString &option, const QString &value);
    void listRemote(const QString &projectId);
    void authenticateRemote();
    void cancelRemote();
    int importRemote(const QString &projectId, const QList<RemoteThread> &sessions);
    int importLegacy(const QByteArray &json);
    void stopAll();

    Scope scopeFor(const QString &id, bool requireIdle = false);
    void deliver(const QString &id, const Patch &patch);
    bool driverCheckAllowed() const;
    bool driverTesting() const { return driverTesting_; }
    void setDriverTesting(bool active)
    {
        if (driverTesting_ == active)
            return;
        driverTesting_ = active;
        emit driverTestingChanged();
    }

signals:
    void navigationChanged();
    void driverConfigurationChanged();
    void driverTestingChanged();
    void threadChanged(const QString &id);
    void transcriptChanged(const QString &id);
    void autosaveStateChanged(const QString &id);
    void statusMessage(const QString &message);
    void remoteSessions(const QString &project, const QList<RemoteThread> &sessions);
    void remoteAuthentication(bool available);
    void remoteTerminalLogin(const QString &projectId, const QString &command);
    void remoteFailed(const QString &message);

private:
    QString projectRoot(const QString &project);
    void attachClient(const QString &id, const Scope &scope, const QString &program, const DriverTarget &driver);
    void beginSend(const QString &id);
    void abortConnection(const QString &id, const QString &error,
                         ConnectionRecovery recovery = ConnectionRecovery::Failed, const QString &terminalLogin = {});
    void disconnected(const QString &id, const QString &error);
    void closeClient(const QString &id);
    void endTurn(const QString &id, const QString &reason, const QString &error);
    void resetPending(Runtime &run);
    void saveLater(const QString &id);
    bool saveNow(const QString &id, bool reportError = true);
    void flushAutosave();
    bool conflicting(const QString &id, const QString &path) const;

    Profile &profile_;
    QString executableOverride_;
    QMap<QString, Project> projects_;
    QMap<QString, Thread> threads_;
    QHash<QString, Runtime> runtime_;
    QSet<QString> dirty_;
    QSet<QString> failedAutosaves_;
    int autosaveRetries_ = 0;
    QTimer saveTimer_;
    QPointer<AcpClient> historyClient_;
    QString mutationTarget_;
    bool driverTesting_ = false;
    quint64 driverConfigurationRevision_ = 0;
    bool shuttingDown_ = false;
};

}

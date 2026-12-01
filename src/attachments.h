#pragma once

#include "common.h"

#include <atomic>
#include <functional>
#include <memory>

class QTemporaryDir;

namespace orbite {

inline constexpr qint64 AttachmentByteLimit = 64 * 1024 * 1024;

struct Attachment {
    QString name;
    QString path;
    bool directory = false;
    qint64 size = 0;
};

struct AttachmentBatch {
    AttachmentBatch() = default;
    explicit AttachmentBatch(std::shared_ptr<QTemporaryDir> staging);

    // Keep only the batch whose turn is now committed to local history.
    void retain() const;

    QString directory;
    QList<Attachment> files;
    int skipped = 0;

private:
    // QtConcurrent copies results even when the UI receiver has gone away.
    // The last reference cleans up a batch that was never retained.
    std::shared_ptr<QTemporaryDir> staging_;
};

using AttachmentProgress = std::function<void(qint64 copiedBytes)>;

Attachment describeAttachment(const QString &path);
AttachmentBatch stageAttachments(const QString &root, const QStringList &inputs,
                                 const std::atomic_bool *cancelled = nullptr,
                                 const AttachmentProgress &progress = {});
struct PromptImageDelivery {
    int embedded = 0;
    int linked = 0;
};

QJsonArray promptContent(QString text, const QString &root, const AttachmentBatch &attachments,
                         bool allowImages, PromptImageDelivery *delivery = nullptr);

}

#pragma once

#include "base/basic_types.h"
#include "base/flat_set.h"
#include "secret_chats/secret_chats_encryption.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <optional>

namespace SecretChats {

struct UploadResumeContext {
	QString cachePath;
	QByteArray cacheKey;
	QString sourcePath;
	int64 sourceSize = 0;
	int64 sourceMtimeMs = 0;
	int32 mediaType = 0;

	UploadResumeContext() = default;
	UploadResumeContext(const UploadResumeContext &) = default;
	UploadResumeContext(UploadResumeContext &&) noexcept = default;
	UploadResumeContext &operator=(const UploadResumeContext &) = default;
	UploadResumeContext &operator=(UploadResumeContext &&) noexcept = default;
	~UploadResumeContext();

	[[nodiscard]] bool valid() const {
		return !cachePath.isEmpty()
			&& (cacheKey.size() == 64)
			&& !sourcePath.isEmpty()
			&& (sourceSize > 0);
	}
};

struct UploadResumeCheckpoint {
	uint64 fileId = 0;
	int64 plaintextSize = 0;
	int64 encryptedSize = 0;
	int32 partSize = 0;
	int32 sentParts = 0;
	int32 fingerprint = 0;
	int32 mediaType = 0;
	int64 sourceSize = 0;
	int64 sourceMtimeMs = 0;
	int64 updatedAt = 0;
	QString sourcePath;
	QByteArray sourceSha256;
	FileSecret secret;

	UploadResumeCheckpoint() = default;
	UploadResumeCheckpoint(const UploadResumeCheckpoint &) = default;
	UploadResumeCheckpoint(UploadResumeCheckpoint &&) noexcept = default;
	UploadResumeCheckpoint &operator=(
		const UploadResumeCheckpoint &) = default;
	UploadResumeCheckpoint &operator=(
		UploadResumeCheckpoint &&) noexcept = default;
	~UploadResumeCheckpoint();

	[[nodiscard]] bool valid() const;
};

class UploadPartTracker final {
public:
	explicit UploadPartTracker(int initialParts = 0);

	[[nodiscard]] int acknowledgedParts() const {
		return _prefix;
	}
	bool markAcknowledged(int partIndex);

private:
	int _prefix = 0;
	base::flat_set<int> _outOfOrder;

};

[[nodiscard]] std::optional<UploadResumeCheckpoint>
LoadUploadResumeCheckpoint(const UploadResumeContext &context);

bool SaveUploadResumeCheckpoint(
	const QString &cachePath,
	const QByteArray &cacheKey,
	const UploadResumeCheckpoint &checkpoint);

void RemoveUploadResumeCheckpoint(
	const QString &cachePath,
	const QByteArray &cacheKey,
	const QString &sourcePath,
	int32 mediaType);

void SweepExpiredUploadResumeCheckpoints(const QString &cachePath);

} // namespace SecretChats

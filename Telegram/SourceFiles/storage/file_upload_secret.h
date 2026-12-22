#pragma once

#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_task.h"
#include "secret_chats/secret_chats_upload_resume.h"

#include <crl/crl_object_on_queue.h>
#include <atomic>

struct FilePrepareResult;

namespace Storage {

class SecretChatQueue;

class SecretFileUpload final {
public:
	struct CheckpointControl;

	explicit SecretFileUpload(
		FnMut<void()> released = nullptr,
		std::shared_ptr<void> resumeSlot = nullptr);
	~SecretFileUpload();

	[[nodiscard]] static auto Reserve(SecretChatQueue &queue)
	-> SecretChats::Task<std::shared_ptr<const QString>>;
	[[nodiscard]] static std::shared_ptr<const QString> ReservePrepared();
	static void CleanStale();
	static void StopAndDrainCheckpoints(
		const QString &basePath,
		FnMut<void()> done);

	[[nodiscard]] SecretChats::Task<SecretChats::FileSecret> prepare(
		SecretChatQueue &queue,
		FilePrepareResult &file,
		SecretChats::UploadResumeContext resume = {});
	[[nodiscard]] int resumedParts(int partSize, int totalParts) const;
	void recordPartAcknowledged(
		int partIndex,
		int partSize,
		int totalParts);
	void flushResume();
	void clearResume();
	void cancel() {
		_cancelled->store(true);
	}
	[[nodiscard]] bool cancelled() const {
		return _cancelled->load();
	}
	[[nodiscard]] QByteArray takePlaybackBytes();
	[[nodiscard]] int playbackSize() const;
	void readPart(
		int64 offset,
		int size,
		FnMut<void(QByteArray)> done);

private:
	class Worker;
	struct ResumeState;
	void persistResume();

	FnMut<void()> _released;
	std::shared_ptr<void> _resumeSlot;
	QByteArray _playback;
	const std::shared_ptr<std::atomic<bool>> _cancelled;
	const std::shared_ptr<CheckpointControl> _control;
	crl::object_on_queue<Worker> _worker;
	std::unique_ptr<ResumeState> _resume;
	SecretChats::UploadPartTracker _partTracker;
	int _resumedParts = 0;
	int _resumedPartSize = 0;
	int _lastPersistedParts = 0;
	bool _resumeDirty = false;
	bool _resumeCleared = false;

};

} // namespace Storage

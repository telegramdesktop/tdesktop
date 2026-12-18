#pragma once

#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_task.h"

#include <crl/crl_object_on_queue.h>
#include <atomic>

struct FilePrepareResult;

namespace Storage {

class SecretChatQueue;

class SecretFileUpload final {
public:
	SecretFileUpload();
	~SecretFileUpload();

	[[nodiscard]] static auto Reserve(SecretChatQueue &queue)
	-> SecretChats::Task<std::shared_ptr<const QString>>;
	[[nodiscard]] static std::shared_ptr<const QString> Temporary(
		QString path);
	static void CleanStale();

	[[nodiscard]] SecretChats::Task<SecretChats::FileSecret> prepare(
		SecretChatQueue &queue,
		FilePrepareResult &file);
	void readPart(
		int64 offset,
		int size,
		FnMut<void(QByteArray)> done);

private:
	class Worker;
	const std::shared_ptr<std::atomic<bool>> _cancelled;
	crl::object_on_queue<Worker> _worker;

};

} // namespace Storage

#pragma once

#include "storage/details/storage_secret_chat_deletion_snapshot.h"
#include "storage/details/storage_secret_chat_file.h"

namespace Storage::details {

class SecretChatMasterKey;

enum class DeletionPublishResult {
	Committed,
	Refused,
	Indeterminate,
};

struct DeletionReadResult {
	FileReadStatus status = FileReadStatus::Missing;
	DeletionSnapshot snapshot;
};

class SecretChatDeletionFile final {
public:
	SecretChatDeletionFile(
		QString path,
		const SecretChatMasterKey &master);
	[[nodiscard]] DeletionReadResult read() const;
	[[nodiscard]] DeletionPublishResult write(
		const DeletionSnapshot &snapshot) const;

private:
	QString _path;
	const SecretChatMasterKey &_master;

};

} // namespace Storage::details

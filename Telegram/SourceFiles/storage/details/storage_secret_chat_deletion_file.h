#pragma once

#include "storage/details/storage_secret_chat_file.h"

#include <array>
#include <optional>
#include <vector>

namespace Storage::details {

class SecretChatMasterKey;

using DeletionToken = std::array<unsigned char, 16>;

enum class DeletionOrigin : unsigned char {
	User,
	Peer,
	Expired,
};

struct DeletionTarget {
	qint64 msgId = 0;
	quint64 randomId = 0;
	auto operator<=>(const DeletionTarget &) const = default;
};

struct InboundDeletionWitness {
	quint64 actionRandomId = 0;
	qint32 sequence = 0;
	auto operator<=>(const InboundDeletionWitness &) const = default;
};

struct PendingDeletion {
	DeletionToken token = {};
	quint64 chatId = 0;
	quint64 historyFileKey = 0;
	DeletionOrigin origin = DeletionOrigin::User;
	std::optional<InboundDeletionWitness> inbound;
	std::vector<DeletionTarget> targets;
	bool operator==(const PendingDeletion &) const = default;
};

struct DeletionSnapshot {
	quint64 generation = 0;
	std::vector<PendingDeletion> operations;
	bool operator==(const DeletionSnapshot &) const = default;
};

enum class DeletionPublishResult {
	Committed,
	Refused,
	Indeterminate,
};

struct DeletionReadResult {
	FileReadStatus status = FileReadStatus::Missing;
	DeletionSnapshot snapshot;
};

[[nodiscard]] QByteArray SerializeDeletionSnapshot(
	const DeletionSnapshot &snapshot);
[[nodiscard]] std::optional<DeletionSnapshot> ParseDeletionSnapshot(
	const QByteArray &payload);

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

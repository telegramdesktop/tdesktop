#pragma once

#include <QtCore/QByteArray>
#include <array>
#include <optional>
#include <vector>

namespace Storage::details {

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

[[nodiscard]] QByteArray SerializeDeletionSnapshot(
	const DeletionSnapshot &snapshot);
[[nodiscard]] std::optional<DeletionSnapshot> ParseDeletionSnapshot(
	const QByteArray &payload);

} // namespace Storage::details

namespace Storage {

enum class DeletionProgress {
	VolatilePending,
	DurablePending,
	Complete,
	StorageUnavailable,
	Invalid,
};

struct DeletionResult {
	details::DeletionToken token = {};
	DeletionProgress progress = DeletionProgress::StorageUnavailable;
	bool advanced = false;
	[[nodiscard]] bool accepted() const {
		return progress == DeletionProgress::DurablePending
			|| progress == DeletionProgress::Complete;
	}
};

} // namespace Storage

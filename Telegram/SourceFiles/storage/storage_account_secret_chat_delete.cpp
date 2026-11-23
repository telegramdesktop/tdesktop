#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/storage_account.h"

#include <QtCore/QtEndian>
#include <algorithm>

namespace Storage {
namespace {

using Collection = details::SecretChatDatabase::Collection;

[[nodiscard]] qint64 PeerDeletionId(const details::DeletionToken &token) {
	return qFromLittleEndian<qint64>(token.data());
}

[[nodiscard]] QByteArray EncodePeerDeletion(
	const details::PendingDeletion &request) {
	return details::SerializeDeletionSnapshot({
		.generation = 1,
		.operations = { request }
	});
}

} // namespace

auto Account::pendingPeerDeletions(SecretChatId id)
-> std::optional<std::vector<details::PendingDeletion>> {
	const auto db = secretChatDatabase();
	const auto rows = db ? db->list(
		id.bare,
		Collection::PeerDeletion) : std::nullopt;
	if (!rows) return std::nullopt;
	auto result = std::vector<details::PendingDeletion>();
	result.reserve(rows->size());
	for (const auto &row : *rows) {
		auto snapshot = details::ParseDeletionSnapshot(row.value);
		if (!snapshot
			|| snapshot->generation != 1
			|| snapshot->operations.size() != 1) {
			return std::nullopt;
		}
		auto &request = snapshot->operations.front();
		if (request.chatId != id.bare
			|| request.origin != details::DeletionOrigin::User
			|| PeerDeletionId(request.token) != row.id) {
			return std::nullopt;
		}
		result.push_back(std::move(request));
	}
	return result;
}

bool Account::consumePeerDeletion(const details::PendingDeletion &request) {
	const auto db = secretChatDatabase();
	if (!db) return false;
	const auto row = PeerDeletionId(request.token);
	const auto episode = db->get(request.chatId, Collection::Account, 0);
	const auto current = db->get(
		request.chatId,
		Collection::PeerDeletion,
		row);
	return episode
		&& *episode == QByteArray::number(request.historyFileKey)
		&& current
		&& !current->isEmpty()
			&& *current == EncodePeerDeletion(request)
		&& db->erase(request.chatId, Collection::PeerDeletion, row);
}


bool Account::loadSecretChatDeletions() {
	auto &state = _secretChatDeletions;
	if (state.load == SecretChatDeletionState::Load::Ready) {
		return true;
	}
	const auto db = secretChatDatabase();
	const auto value = db ? db->get(
		0,
		details::SecretChatDatabase::Collection::Account,
		2) : std::nullopt;
	if (!value) {
		state.load = SecretChatDeletionState::Load::Unavailable;
		return false;
	}
	if (!value->isEmpty()) {
		auto snapshot = details::ParseDeletionSnapshot(*value);
		if (!snapshot) {
			state.load
				= SecretChatDeletionState::Load::Unavailable;
			return false;
		}
		state.generation = snapshot->generation;
		for (auto &request : snapshot->operations) {
			state.operations.push_back({
				.request = std::move(request),
				.durable = true
			});
		}
	}
	state.load = SecretChatDeletionState::Load::Ready;
	return true;
}

bool Account::publishSecretChatDeletions(
		std::optional<details::DeletionToken> retire) {
	auto &state = _secretChatDeletions;
	if (state.publishing
		|| !loadSecretChatDeletions()
		|| !ensureSecretChatMaster()) {
		return false;
	}
	state.publishing = true;
	const auto done = gsl::finally([&] { state.publishing = false; });
	const auto db = secretChatDatabase();
	if (!db) {
		return false;
	}
	const auto kind = details::SecretChatDatabase::Collection::Account;
	if (state.uncertain) {
		const auto value = db->get(0, kind, 2);
		if (!value) {
			return false;
		}
		auto stored = value->isEmpty()
			? std::make_optional(details::DeletionSnapshot())
			: details::ParseDeletionSnapshot(*value);
		if (!stored) {
			return false;
		}
		state.generation = std::max(
			state.generation,
			stored->generation);
		std::erase_if(
			state.operations,
			[&](const auto &op) {
			return op.durable
				&& !ranges::any_of(
				stored->operations,
				[&](const auto &request) {
				return request.token == op.request.token;
			});
		});
		for (auto &request : stored->operations) {
			const auto existing = ranges::find(
				state.operations,
				request.token,
				[](const auto &op) {
					return op.request.token;
				});
			if (existing == state.operations.end()) {
				state.operations.push_back({
					.request = std::move(request),
					.durable = true
				});
			} else if (existing->request != request) {
				return false;
			} else {
				existing->durable = true;
			}
		}
		retire = std::nullopt;
	}
	if (state.generation == std::numeric_limits<quint64>::max()) {
		return false;
	}
	auto snapshot = details::DeletionSnapshot{
		.generation = state.generation + 1 };
	auto targetCount = size_t(0);
	for (const auto &op : state.operations) {
		if (op.durable && (!retire || op.request.token != *retire)) {
			snapshot.operations.push_back(op.request);
			targetCount += op.request.targets.size();
		}
	}
	for (const auto &op : state.operations) {
		if (!op.durable
			&& op.request.historyFileKey
			&& snapshot.operations.size() < 4096
			&& op.request.targets.size() <= 262144
				- targetCount) {
			snapshot.operations.push_back(op.request);
			targetCount += op.request.targets.size();
		}
	}

	ranges::sort(
		snapshot.operations,
		{},
		&details::PendingDeletion::token);
	const auto bytes = details::SerializeDeletionSnapshot(snapshot);
	if (bytes.isEmpty()) {
		return false;
	}
	if (!db->transaction([&] {
		for (const auto &op : state.operations) {
			if (op.durable
				|| !op.notifyPeer
				|| !ranges::binary_search(
					snapshot.operations,
					op.request.token,
					{},
					&details::PendingDeletion::token)) {
				continue;
			}
			const auto value = EncodePeerDeletion(op.request);
			const auto row = PeerDeletionId(op.request.token);
			const auto existing = db->get(
				op.request.chatId,
				Collection::PeerDeletion,
				row);
			if (value.isEmpty()
				|| !existing
				|| (!existing->isEmpty()
					&& *existing != value)
				|| !db->put(
					op.request.chatId,
					Collection::PeerDeletion,
					row,
					value)) {
				return false;
			}
		}
		return db->put(0, kind, 2, bytes);
	})) {
		state.uncertain = true;
		return false;
	}
	state.generation = snapshot.generation;
	state.uncertain = false;
	for (auto &op : state.operations) {
		op.durable = ranges::any_of(
			snapshot.operations,
			[&](const auto &request) {
			return request.token == op.request.token;
		});
	}
	if (retire) {
		std::erase_if(
			state.operations,
			[&](const auto &op) {
			return op.request.token == *retire;
		});
	}
	return true;
}

DeletionResult Account::beginSecretChatDeletion(
	details::PendingDeletion request,
	bool notifyPeer) {
	if (!loadSecretChatDeletions()) {
		return {};
	}
	auto &state = _secretChatDeletions;
	for (const auto &op : state.operations) {
		if (op.request.chatId != request.chatId) {
			continue;
		}
		if (request.inbound
			&& op.request.inbound == request.inbound) {
			if (!request.targets.empty()
				&& request.targets != op.request.targets) {
				return {};
			}
			return secretChatDeletionProgress(op.request.token);
		}
		if (!request.inbound
			&& op.request.origin == request.origin
			&& op.request.targets == request.targets) {
			return secretChatDeletionProgress(op.request.token);
		}
	}
	if (request.targets.empty()) {
		return { .progress = DeletionProgress::Complete };
	}
	const auto id = SecretChatId{ request.chatId };
	const auto db = secretChatDatabase();
	const auto kind = details::SecretChatDatabase::Collection::Account;
	if (!db
		|| !_secretChatsMap.contains(id)
		|| !db->transaction(
			[&] {
		const auto existing = db->get(id.bare, kind, 0);
		if (!existing) {
			return false;
		}
		if (!existing->isEmpty()) {
			auto valid = false;
			request.historyFileKey = existing->toULongLong(
				&valid);
			return valid && request.historyFileKey;
		}
		do {
			bytes::set_random(
				bytes::object_as_span(
				&request.historyFileKey));
		} while (!request.historyFileKey);
		return db->put(
			id.bare,
			kind,
			0,
			QByteArray::number(request.historyFileKey));
	})) {
		return {};
	}
	bytes::set_random(bytes::make_span(request.token));
	const auto token = request.token;
	state.operations.push_back({
		.request = std::move(request),
		.notifyPeer = notifyPeer
	});
	const auto published = publishSecretChatDeletions();
	auto result = secretChatDeletionProgress(token);
	result.advanced = published && result.accepted();
	return result;
}

DeletionResult Account::secretChatDeletionProgress(
		const details::DeletionToken &token) const {
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.token == token) {
			return { token, op.durable
				? DeletionProgress::DurablePending
				: DeletionProgress::VolatilePending };
		}
	}
	return { token, DeletionProgress::Complete };
}

bool Account::secretChatDeletionPending() const {
	return !_secretChatDeletions.operations.empty();
}

bool Account::secretChatRecordDenied(SecretChatId id, int64 msgId) {
	if (!loadSecretChatDeletions()) {
		return true;
	}
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId == id.bare
			&& ranges::find(
				op.request.targets,
				msgId,
				&details::DeletionTarget::msgId)
					!= op.request.targets.end()) {
			return true;
		}
	}
	return false;
}

std::vector<details::PendingDeletion> Account::secretChatDeletions(
		SecretChatId id) const {
	auto result = std::vector<details::PendingDeletion>();
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId == id.bare) {
			result.push_back(op.request);
		}
	}
	return result;
}

bool Account::removeSecretChatDeletionSlice(
		const details::PendingDeletion &request,
		size_t from,
		size_t till) {
	const auto id = SecretChatId{ request.chatId };
	const auto db = secretChatDatabase();
	using Kind = details::SecretChatDatabase::Collection;
	if (!db) {
		return false;
	}
	return db->transaction(
		[&] {
		const auto episode = db->get(id.bare, Kind::Account, 0);
		if (!episode
			|| *episode != QByteArray::number(
				request.historyFileKey)) {
			return false;
		}
		auto ids = std::vector<int64>();
		for (auto index = from; index != till; ++index) {
			const auto &target = request.targets[index];
			const auto stored = db->get(
				id.bare,
				Kind::Head,
				target.msgId);
			if (!stored) {
				return false;
			}
			if (!stored->isEmpty()) {
				const auto head
					= SecretChats::DeserializeHead(
					*stored);
				if (!head
					|| head->msgId != target.msgId
					|| head->randomId
						!= target.randomId) {
					return false;
				}
			} else {
				const auto payload = db->get(
					id.bare,
					Kind::Payload,
					target.msgId);
				if (!payload || !payload->isEmpty()) {
					return false;
				}
			}
			ids.push_back(target.msgId);
		}
		return removeSecretChatHistoryRecords(id, ids);
	});
}

DeletionResult Account::retrySecretChatDeletion() {
	auto &state = _secretChatDeletions;
	if (!loadSecretChatDeletions()) {
		return {};
	}
	if (state.operations.empty()) {
		return { .progress = DeletionProgress::Complete };
	}
	const auto needsPublish = state.uncertain
		|| ranges::any_of(
		state.operations,
		[](const auto &op) { return !op.durable; });
	if (needsPublish) {
		const auto published = publishSecretChatDeletions();
		if (state.uncertain) {
			return {
				.progress = DeletionProgress::VolatilePending
			};
		}
		if (published
			&& ranges::all_of(
			state.operations,
				[](const auto &op) { return op.durable; })) {
			return {
				.progress = state.operations.empty()
				? DeletionProgress::Complete
				: DeletionProgress::DurablePending,
				.advanced = true };
		}
	}
	state.nextOperation %= state.operations.size();
	auto chosen = size_t(0);
	while (chosen < state.operations.size()
		&& !state.operations[state.nextOperation].durable) {
		state.nextOperation = (
			state.nextOperation + 1) % state.operations.size();
		++chosen;
	}
	if (chosen == state.operations.size()) {
		return { .progress = DeletionProgress::VolatilePending };
	}
	auto &op = state.operations[state.nextOperation++];
	const auto token = op.request.token;
	const auto till = std::min(
		op.nextTarget + 4096,
		op.request.targets.size());
	const auto removed = (op.nextTarget == till)
		|| removeSecretChatDeletionSlice(
			op.request,
			op.nextTarget,
			till);
	if (!removed) {
		return { token, DeletionProgress::DurablePending, false };
	}
	op.nextTarget = till;
	if (till < op.request.targets.size()) {
		return { token, DeletionProgress::DurablePending, true };
	}
	const auto retired = publishSecretChatDeletions(token);
	return { token, retired
		? DeletionProgress::Complete
		: DeletionProgress::DurablePending, retired };
}

} // namespace Storage

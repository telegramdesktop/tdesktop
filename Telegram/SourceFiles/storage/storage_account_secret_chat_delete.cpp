#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_account.h"

#include <algorithm>
#include <unordered_map>

namespace Storage {

bool Account::loadSecretChatDeletions() {
	auto &state = _secretChatDeletions;
	if (state.load == SecretChatDeletionState::Load::Ready) {
		return true;
	}
	if (!QFile::exists(_basePath + u"scdel"_q)) {
		state.load = SecretChatDeletionState::Load::Ready;
		return true;
	}
	if (!ensureSecretChatMaster()) {
		return false;
	}
	auto loaded = details::SecretChatDeletionFile(
		_basePath + u"scdel"_q,
		*_secretChatMaster).read();
	if (loaded.status != details::FileReadStatus::Ok
		&& loaded.status != details::FileReadStatus::Missing) {
		state.load = SecretChatDeletionState::Load::Unavailable;
		return false;
	}
	state.generation = loaded.snapshot.generation;
	for (auto &request : loaded.snapshot.operations) {
		state.operations.push_back({
			.request = std::move(request),
			.durable = true
		});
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
	const auto file = details::SecretChatDeletionFile(
		_basePath + u"scdel"_q,
		*_secretChatMaster);
	if (state.uncertain) {
		auto read = file.read();
		if (read.status != details::FileReadStatus::Ok) {
			return false;
		}
		state.generation = std::max(
			state.generation,
			read.snapshot.generation);
		for (auto &request : read.snapshot.operations) {
			const auto existing = ranges::find(
				state.operations,
				request.token,
				[](const auto &op) {
					return op.request.token;
				});
			if (existing == state.operations.end()) {
				state.operations.push_back(
					{ .request = std::move(
					request) });
			} else if (existing->request != request) {
				return false;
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
	const auto result = file.write(snapshot);
	if (result == details::DeletionPublishResult::Indeterminate) {
		state.uncertain = true;
		return false;
	} else if (result != details::DeletionPublishResult::Committed) {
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
	details::PendingDeletion request) {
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
	const auto map = _secretChatsMap.find(id);
	request.historyFileKey = (map != _secretChatsMap.end())
		? map->second.historyLog
		: 0;
	bytes::set_random(bytes::make_span(request.token));
	const auto token = request.token;
	state.operations.push_back({ .request = std::move(request) });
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
	const auto map = _secretChatsMap.find(id);
	if (map == _secretChatsMap.end()
		|| map->second.historyLog != request.historyFileKey
		|| !ensureSecretChatMaster()) {
		return false;
	}
	const auto path = _basePath
		+ details::ToFilePart(
		request.historyFileKey);
	const auto keysMissing = !QFile::exists(path + 'k');
	if ((!keysMissing && secretChatHistoryUnavailable(id))
		|| (keysMissing
			&& (!QFile::exists(path)
				|| !QFile::exists(path + 'h')))) {
		return false;
	}
	const auto payloadLog = keysMissing
		? secretChatLog(id, map->second)
		: nullptr;
	if (keysMissing && !payloadLog) {
		return false;
	}
	auto payloadVerified = false;
	const auto verifyPayload = [&] {
		if (payloadVerified) {
			return true;
		}
		auto replayed = false;
		auto entries = payloadLog->readAllEntries(&replayed);
		for (auto &entry : entries) {
			SecretChats::WipeAndClear(entry.payload);
		}
		payloadVerified = replayed && !payloadLog->detached();
		return payloadVerified;
	};
	if (QFile::exists(path + 'h')) {
		const auto heads = secretChatHeadsLog(id, map->second);
		if (!heads) {
			return false;
		}
		auto replayed = false;
		auto entries = heads->readAllEntries(&replayed);
		const auto wipe = gsl::finally([&] {
			for (auto &entry : entries) {
				SecretChats::WipeAndClear(entry.payload);
			}
		});
		if (!replayed || heads->detached()) {
			return false;
		}
		auto missingHead = false;
		for (auto index = from; index != till; ++index) {
			const auto &target = request.targets[index];
			const auto found = ranges::find(
				entries,
				target.msgId,
				&details::SecretChatLogEntry::key);
			if (found != entries.end()) {
				const auto head
					= SecretChats::DeserializeHead(
					found->payload);
				if (!head
					|| head->msgId != target.msgId
					|| head->randomId
						!= target.randomId) {
					return false;
				}
				if (keysMissing) {
					if (payloadLog->detached()
						&& !verifyPayload()) {
						return false;
					}
					auto raw = payloadLog->readAt(
						{
							head->payloadOffset,
							head->payloadSeq,
							head->payloadMac
						},
						target.msgId);
					if (!raw) {
						return false;
					}
					const auto sealed
						= SecretChats::
							IsSealedRecordPayload(
						*raw);
					SecretChats::WipeAndClear(*raw);
					if (sealed) {
						return false;
					}
				}
			} else {
				missingHead = true;
			}
		}
		if (keysMissing && missingHead && !verifyPayload()) {
			return false;
		}
	}
	auto ids = std::vector<int64>();
	for (auto index = from; index != till; ++index) {
		ids.push_back(request.targets[index].msgId);
	}
	return removeSecretChatHistoryRecords(id, ids);
}

DeletionHistoryRelocations Account::restoreSecretChatDeletionLocations(
		SecretChatId id) {
	auto result = DeletionHistoryRelocations{ .chatId = id.bare };
	const auto map = _secretChatsMap.find(id);
	const auto matches
		= [&](const auto &op) {
		return op.durable
			&& op.request.chatId == id.bare
			&& map != _secretChatsMap.end()
			&& op.request.historyFileKey
				== map->second.historyLog;
	};
	auto &operations = _secretChatDeletions.operations;
	if (!ranges::any_of(operations, matches)) {
		return result;
	}
	result.durable = false;
	const auto path = _basePath
		+ details::ToFilePart(
		map->second.historyLog);
	if (!QFile::exists(path) || !QFile::exists(path + 'h')) {
		return result;
	}
	const auto payloads = secretChatLog(id, map->second);
	const auto heads = secretChatHeadsLog(id, map->second);
	if (!payloads || !heads) {
		return result;
	}
	const auto generation = payloads->locationGeneration();
	if (ranges::all_of(
		operations,
		[&](const auto &op) {
		return !matches(
			op)
			|| op.verifiedLocationGeneration == generation;
	})) {
		result.durable = true;
		return result;
	}
	auto payloadsComplete = false;
	auto headsComplete = false;
	auto entries = payloads->readAllEntries(&payloadsComplete);
	auto headEntries = heads->readAllEntries(&headsComplete);
	auto updates = std::vector<details::SecretChatLogOp>();
	const auto wipe = gsl::finally([&] {
		for (auto &entry : entries) {
			SecretChats::WipeAndClear(entry.payload);
		}
		for (auto &entry : headEntries) {
			SecretChats::WipeAndClear(entry.payload);
		}
		for (auto &update : updates) {
			SecretChats::WipeAndClear(update.payload);
		}
	});
	if (!payloadsComplete
		|| !headsComplete
		|| payloads->detached()
		|| heads->detached()) {
		return result;
	}
	auto locations = std::unordered_map<int64,
		details::SecretChatLogLocation>();
	locations.reserve(entries.size());
	for (const auto &entry : entries) {
		locations.emplace(entry.key, entry.location);
	}
	for (const auto &entry : headEntries) {
		if (secretChatRecordDenied(id, entry.key)) {
			continue;
		}
		auto head = SecretChats::DeserializeHead(entry.payload);
		const auto location = locations.find(entry.key);
		if (!head
			|| head->msgId != entry.key
			|| location == locations.end()) {
			result.records.clear();
			return result;
		}
		result.records.push_back({
			entry.key,
			head->randomId,
			location->second
		});
		if (head->payloadOffset == location->second.offset
			&& head->payloadSeq == location->second.seq
			&& head->payloadMac == location->second.mac) {
			continue;
		}
		head->payloadOffset = location->second.offset;
		head->payloadSeq = location->second.seq;
		head->payloadMac = location->second.mac;
		updates.push_back({ details::SecretChatLogOp::Type::Update,
			entry.key, SecretChats::SerializeHead(*head) });
	}
	auto written = true;
	if (!updates.empty()) {
		heads->setDurable(true);
		(void)heads->write(updates, &written);
	}
	result.durable = written
		&& details::SyncPathToDisk(path + 'h')
		&& details::SyncDirectoryToDisk(path + 'h');
	if (result.durable) {
		for (auto &op : operations) {
			if (matches(op)) {
				op.verifiedLocationGeneration
					= payloads->locationGeneration();
			}
		}
	}
	return result;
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
				.progress = DeletionProgress::DurablePending,
				.advanced = true
			};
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
	auto relocations = restoreSecretChatDeletionLocations(
		SecretChatId{ op.request.chatId });
	if (!removed || !relocations.durable) {
		return {
			token,
			DeletionProgress::DurablePending,
			false,
			std::move(relocations)
		};
	}
	op.nextTarget = till;
	if (till < op.request.targets.size()) {
		return {
			token,
			DeletionProgress::DurablePending,
			true,
			std::move(relocations)
		};
	}
	const auto retired = publishSecretChatDeletions(token);
	return { token, retired
		? DeletionProgress::Complete
		: DeletionProgress::DurablePending, retired, std::move(
			relocations) };
}

} // namespace Storage

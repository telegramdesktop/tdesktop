#include "storage/details/storage_secret_chat_shred.h"

#include "base/flat_set.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_log.h"

namespace Storage::details {

bool ShredSecretChatRecordKeys(
		SecretChatLog &log,
		base::flat_map<int64, QByteArray> &keys,
		const std::vector<int64> &msgIds) {
	auto removed = base::flat_set<int64>();
	for (const auto msgId : msgIds) {
		removed.emplace(msgId);
	}
	if (removed.empty()) {
		return true;
	}
	auto ops = std::vector<SecretChatLogOp>();
	ops.reserve(removed.size());
	for (const auto msgId : removed) {
		ops.push_back({
			.type = SecretChatLogOp::Type::Remove,
			.key = msgId,
		});
	}
	auto written = false;
	const auto locations = log.write(ops, &written);
	if (!written) {
		auto kept = base::flat_map<int64, QByteArray>();
		kept.reserve(keys.size());
		for (auto &[msgId, key] : keys) {
			if (removed.contains(msgId)
				&& !log.contains(msgId)
				&& !log.detached()) {
				SecretChats::WipeAndClear(key);
			} else {
				kept.emplace(msgId, std::move(key));
			}
		}
		keys = std::move(kept);
		return false;
	}
	auto compacted = false;
	auto entries = log.compactNow(true, &compacted);
	for (auto &entry : entries) {
		SecretChats::WipeAndClear(entry.payload);
	}
	if (!compacted) {
		entries = log.compactNow(true, &compacted);
		for (auto &entry : entries) {
			SecretChats::WipeAndClear(entry.payload);
		}
	}
	auto kept = base::flat_map<int64, QByteArray>();
	kept.reserve(keys.size());
	for (auto &[msgId, key] : keys) {
		if (compacted && removed.contains(msgId)) {
			SecretChats::WipeAndClear(key);
		} else {
			kept.emplace(msgId, std::move(key));
		}
	}
	keys = std::move(kept);
	return compacted;
}

} // namespace Storage::details

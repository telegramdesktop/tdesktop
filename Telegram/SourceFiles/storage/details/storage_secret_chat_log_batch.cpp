/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_log_batch.h"

#include "logs.h"
#include "secret_chats/secret_chats_encryption.h"

#include <gsl/gsl>

namespace Storage::details {
namespace {

constexpr auto kBatchMagic = qint32(0x54434253); // "SBCT" little-endian
constexpr auto kBatchVersion = qint32(1);

void WipePayloads(std::vector<SecretChatLogBatchEntry> &entries) {
	for (auto &entry : entries) {
		SecretChats::WipeAndClear(entry.payload);
	}
}

} // namespace

[[nodiscard]] QByteArray EncodeBatch(
		const std::vector<SecretChatLogBatchEntry> &entries) {
	auto size = int64(kBatchHeaderSize);
	for (const auto &entry : entries) {
		size += kBatchRecordSize + entry.payload.size();
	}
	auto result = QByteArray();
	result.reserve(int(size));
	const auto append = [&](const void *data, int length) {
		result.append(static_cast<const char*>(data), length);
	};
	const auto magic = kBatchMagic;
	const auto version = kBatchVersion;
	const auto count = qint32(entries.size());
	append(&magic, sizeof(magic));
	append(&version, sizeof(version));
	append(&count, sizeof(count));
	for (const auto &entry : entries) {
		const auto key = entry.key;
		const auto length = qint32(entry.payload.size());
		append(&key, sizeof(key));
		append(&length, sizeof(length));
		append(entry.payload.constData(), entry.payload.size());
	}
	return result;
}

[[nodiscard]] bool DecodeBatch(
		const QByteArray &payload,
		std::vector<SecretChatLogBatchEntry> *entries) {
	if (payload.size() < kBatchHeaderSize) {
		return false;
	}
	auto magic = qint32();
	auto version = qint32();
	auto count = qint32();
	memcpy(&magic, payload.constData(), sizeof(magic));
	memcpy(
		&version,
		payload.constData() + sizeof(magic),
		sizeof(version));
	memcpy(
		&count,
		payload.constData() + sizeof(magic) + sizeof(version),
		sizeof(count));
	if (magic != kBatchMagic
		|| version != kBatchVersion
		|| count <= 0
		|| count > kMaxBatchRecords) {
		return false;
	}
	auto offset = kBatchHeaderSize;
	const auto size = int64(payload.size());
	const auto wipeDecoded = [&] {
		WipePayloads(*entries);
		entries->clear();
	};
	wipeDecoded();
	entries->reserve(count);
	for (auto i = 0; i != int(count); ++i) {
		if (offset + kBatchRecordSize > size) {
			wipeDecoded();
			return false;
		}
		auto key = qint64();
		auto length = qint32();
		memcpy(&key, payload.constData() + offset, sizeof(key));
		memcpy(
			&length,
			payload.constData() + offset + sizeof(key),
			sizeof(length));
		offset += kBatchRecordSize;
		if (length < 0
			|| length > kMaxPayloadSize
			|| offset + length > size) {
			wipeDecoded();
			return false;
		}
		entries->push_back(
			{
				.key = key,
				.payload = QByteArray(
					payload.constData() + offset,
					length),
			});
		offset += length;
	}
	if (offset != size) {
		wipeDecoded();
		return false;
	}
	return true;
}

[[nodiscard]] bool FrameOpValid(const SecretChatLogOp &op) {
	const auto emptyOp = (op.type == SecretChatLogOp::Type::Remove)
		|| (op.type == SecretChatLogOp::Type::Clear);
	if (op.payload.size() > kMaxPayloadSize
		|| (op.payload.isEmpty() != emptyOp)) {
		return false;
	}
	auto decoded = std::vector<SecretChatLogBatchEntry>();
	const auto wipe = gsl::finally([&] { WipePayloads(decoded); });
	return (op.type != SecretChatLogOp::Type::AppendBatch)
		|| DecodeBatch(op.payload, &decoded);
}

[[nodiscard]] bool ApplyCounters(
		SecretChatLogOp::Type type,
		qint64 key,
		const QByteArray &payload,
		int64 seq,
		std::unordered_map<qint64, int64> &liveSequences,
		int64 &liveCount,
		int64 &recordCount) {
	const auto keyedWrite = [&](
		qint64 recordKey,
		const QByteArray &data) {
		++recordCount;
		if (data.isEmpty()) {
			if (liveSequences.erase(recordKey)) {
				--liveCount;
			}
		} else if (liveSequences.insert_or_assign(
			recordKey,
			seq).second) {
			++liveCount;
		}
	};
	switch (type) {
	case SecretChatLogOp::Type::Append:
	case SecretChatLogOp::Type::Update:
		keyedWrite(key, payload);
		break;
	case SecretChatLogOp::Type::AppendBatch: {
		auto records = std::vector<SecretChatLogBatchEntry>();
		const auto wipe = gsl::finally([&] { WipePayloads(records); });
		if (!DecodeBatch(payload, &records)) {
			return false;
		}
		for (const auto &record : records) {
			keyedWrite(record.key, record.payload);
		}
	} break;
	case SecretChatLogOp::Type::Format:
		break;
	case SecretChatLogOp::Type::Remove:
		if (liveSequences.erase(key)) {
			--liveCount;
		}
		break;
	case SecretChatLogOp::Type::Clear:
		liveSequences.clear();
		liveCount = 0;
		break;
	}
	return true;
}

bool SecretChatLog::writeBatch(
		const std::vector<SecretChatLogBatchEntry> &entries) {
	if (entries.empty()) {
		return true;
	}
	if (entries.size() == 1) {
		const auto &entry = entries.front();
		auto ops = std::vector<SecretChatLogOp>{{
			.type = SecretChatLogOp::Type::Append,
			.key = entry.key,
			.payload = entry.payload,
		}};
		const auto wipe = gsl::finally([&] {
			SecretChats::WipeAndClear(ops.front().payload);
		});
		auto ok = false;
		const auto locations = write(ops, &ok);
		return ok && !locations.empty() && locations.front().valid();
	}
	auto payload = EncodeBatch(entries);
	const auto wipePayload = gsl::finally([&] {
		SecretChats::WipeAndClear(payload);
	});
	if (int(entries.size()) > kMaxBatchRecords
		|| payload.size() > kMaxPayloadSize) {
		LOG(
			("SecretChats Error: history log batch of %1 records "
				"is too "
			"large for '%2'.").arg(
			int(
				entries.size())).arg(
			_path));
		return false;
	}
	auto ops = std::vector<SecretChatLogOp>{{
		.type = SecretChatLogOp::Type::AppendBatch,
		.key = 0,
		.payload = std::move(payload),
	}};
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(ops.front().payload);
	});
	auto ok = false;
	const auto locations = write(ops, &ok);
	return ok && !locations.empty() && locations.front().valid();
}

void SecretChatLog::setBatchSize(int size) {
	_batchSize = (size > 1) ? std::min(size, kMaxBatchRecords) : 0;
}

} // namespace Storage::details

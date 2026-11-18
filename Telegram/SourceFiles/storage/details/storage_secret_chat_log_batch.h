/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/details/storage_secret_chat_log.h"

#include <unordered_map>

namespace Storage::details {

inline constexpr auto kMaxPayloadSize = qint32(4 * 1024 * 1024);
inline constexpr auto kMaxBatchRecords = 4096;
inline constexpr auto kBatchHeaderSize = int64(3 * sizeof(qint32));
inline constexpr auto kBatchRecordSize = int64(
	sizeof(qint64) + sizeof(qint32));

[[nodiscard]] QByteArray EncodeBatch(
		const std::vector<SecretChatLogBatchEntry> &entries);
[[nodiscard]] int64 BatchRecordCount(const QByteArray &payload);
[[nodiscard]] bool DecodeBatch(
		const QByteArray &payload,
		std::vector<SecretChatLogBatchEntry> *entries);
[[nodiscard]] bool FrameOpValid(const SecretChatLogOp &op);
[[nodiscard]] bool ApplyCounters(
		SecretChatLogOp::Type type,
		qint64 key,
		const QByteArray &payload,
		int64 seq,
		std::unordered_map<qint64, int64> &liveSequences,
		int64 &liveCount,
		int64 &recordCount);

} // namespace Storage::details

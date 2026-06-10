/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"
#include "base/expected.h"

namespace SecretChats {

inline constexpr auto kKeySize = 256;
inline constexpr auto kKeyHashSize = 36;
inline constexpr auto kMsgKeySize = 16;

inline constexpr auto kEnvelopeSize = 8 + kMsgKeySize;

void WipeAndClear(QByteArray &secret);

[[nodiscard]] uint64 KeyFingerprint(bytes::const_span key);

[[nodiscard]] QByteArray KeyVisualizationHash(bytes::const_span key);

[[nodiscard]] QByteArray LeftPaddedKey(bytes::vector &&key);

enum class DecryptError {
	BadData,
	BadMsgKey,
	BadLength,
};

[[nodiscard]] QByteArray Encrypt(
	bytes::const_span key,
	uint64 keyFingerprint,
	bytes::const_span object,
	bool byCreator);

[[nodiscard]] auto DecryptV2(
	bytes::const_span key,
	bytes::const_span data,
	bool byCreator)
-> base::expected<QByteArray, DecryptError>;

[[nodiscard]] auto DecryptV1(
	bytes::const_span key,
	bytes::const_span data)
-> base::expected<QByteArray, DecryptError>;

} // namespace SecretChats

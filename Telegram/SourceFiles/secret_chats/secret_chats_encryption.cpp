/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_encryption.h"

#include "base/openssl_help.h"

namespace SecretChats {

uint64 KeyFingerprint(bytes::const_span key) {
	Expects(key.size() == kKeySize);

	const auto sha1 = openssl::Sha1(key);
	auto result = uint64();
	memcpy(&result, sha1.data() + 12, sizeof(result));
	return result;
}

QByteArray KeyVisualizationHash(bytes::const_span key) {
	Expects(key.size() == kKeySize);

	const auto sha1 = openssl::Sha1(key);
	const auto sha256 = openssl::Sha256(key);
	auto result = QByteArray();
	result.reserve(kKeyHashSize);
	result.append(reinterpret_cast<const char*>(sha1.data()), 16);
	result.append(reinterpret_cast<const char*>(sha256.data()), 20);
	return result;
}

QByteArray LeftPaddedKey(bytes::vector &&key) {
	Expects(key.size() <= kKeySize);

	const auto size = int(key.size());
	const auto padding = kKeySize - size;
	auto result = QByteArray(kKeySize, Qt::Uninitialized);
	memset(result.data(), 0, padding);
	memcpy(result.data() + padding, key.data(), size);
	bytes::set_with_const(key, gsl::byte());
	return result;
}

} // namespace SecretChats

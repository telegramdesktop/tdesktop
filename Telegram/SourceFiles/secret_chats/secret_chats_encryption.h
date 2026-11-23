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

inline constexpr auto kFileKeySize = 32;
inline constexpr auto kFileIvSize = 32;

void WipeAndClear(QByteArray &secret);
void WipeAndClear(QString &secret);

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

[[nodiscard]] base::expected<QByteArray, DecryptError> DecryptV2(
	bytes::const_span key,
	bytes::const_span data,
	bool byCreator);

[[nodiscard]] base::expected<QByteArray, DecryptError> DecryptV1(
	bytes::const_span key,
	bytes::const_span data);

struct FileSecret {
	QByteArray key;
	QByteArray iv;
	int64 size = 0;

	[[nodiscard]] bool valid() const {
		return (key.size() == kFileKeySize)
			&& (iv.size() == kFileIvSize)
			&& (size > 0);
	}
};

[[nodiscard]] FileSecret GenerateFileSecret(int64 size);

[[nodiscard]] int32 FileFingerprint(const FileSecret &secret);

class FileEncryptor final {
public:
	explicit FileEncryptor(const FileSecret &secret);
	~FileEncryptor();

	[[nodiscard]] QByteArray feed(bytes::const_span chunk);
	[[nodiscard]] QByteArray finish(bytes::const_span chunk);
	void feedInPlace(bytes::span data);

private:
	void encryptInto(bytes::const_span chunk, bytes::span out);

	bytes::array<kFileKeySize> _key;
	bytes::array<kFileIvSize> _iv;

};

[[nodiscard]] QByteArray EncryptFileContents(
	const FileSecret &secret,
	bytes::const_span data);

void EncryptFileContentsInPlace(const FileSecret &secret, QByteArray &data);

[[nodiscard]] bool DecryptFileContentsInPlace(
	const FileSecret &secret,
	QByteArray &data);

[[nodiscard]] std::optional<QByteArray> DecryptFileContents(
	const FileSecret &secret,
	bytes::const_span data);

} // namespace SecretChats

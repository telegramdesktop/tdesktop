/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_encryption.h"

#include "base/openssl_help.h"
#include "base/random.h"
#include "core/utils.h"
#include "mtproto/mtproto_auth_key.h"

namespace SecretChats {
namespace {

constexpr auto kMaxDataSize = 1024 * 1024;

struct AesParams {
	bytes::array<32> key;
	bytes::array<32> iv;

	~AesParams() {
		bytes::set_with_const(key, gsl::byte());
		bytes::set_with_const(iv, gsl::byte());
	}
};

[[nodiscard]] AesParams PrepareV2(
		bytes::const_span key,
		bytes::const_span msgKey,
		int x) {
	const auto a = openssl::Sha256(msgKey, key.subspan(x, 36));
	const auto b = openssl::Sha256(key.subspan(40 + x, 36), msgKey);
	const auto as = bytes::make_span(a);
	const auto bs = bytes::make_span(b);
	auto result = AesParams();
	const auto key_ = bytes::make_span(result.key);
	const auto iv = bytes::make_span(result.iv);
	bytes::copy(key_.subspan(0, 8), as.subspan(0, 8));
	bytes::copy(key_.subspan(8, 16), bs.subspan(8, 16));
	bytes::copy(key_.subspan(24, 8), as.subspan(24, 8));
	bytes::copy(iv.subspan(0, 8), bs.subspan(0, 8));
	bytes::copy(iv.subspan(8, 16), as.subspan(8, 16));
	bytes::copy(iv.subspan(24, 8), bs.subspan(24, 8));
	return result;
}

[[nodiscard]] AesParams PrepareV1(
		bytes::const_span key,
		bytes::const_span msgKey) {
	const auto a = openssl::Sha1(msgKey, key.subspan(0, 32));
	const auto b = openssl::Sha1(
		key.subspan(32, 16),
		msgKey,
		key.subspan(48, 16));
	const auto c = openssl::Sha1(key.subspan(64, 32), msgKey);
	const auto d = openssl::Sha1(msgKey, key.subspan(96, 32));
	const auto as = bytes::make_span(a);
	const auto bs = bytes::make_span(b);
	const auto cs = bytes::make_span(c);
	const auto ds = bytes::make_span(d);
	auto result = AesParams();
	const auto key_ = bytes::make_span(result.key);
	const auto iv = bytes::make_span(result.iv);
	bytes::copy(key_.subspan(0, 8), as.subspan(0, 8));
	bytes::copy(key_.subspan(8, 12), bs.subspan(8, 12));
	bytes::copy(key_.subspan(20, 12), cs.subspan(4, 12));
	bytes::copy(iv.subspan(0, 12), as.subspan(8, 12));
	bytes::copy(iv.subspan(12, 8), bs.subspan(0, 8));
	bytes::copy(iv.subspan(20, 4), cs.subspan(16, 4));
	bytes::copy(iv.subspan(24, 8), ds.subspan(0, 8));
	return result;
}

} // namespace

void WipeAndClear(QByteArray &secret) {
	if (!secret.isEmpty() && secret.isDetached()) {
		bytes::set_with_const(
			bytes::make_detached_span(secret),
			gsl::byte());
	}
	secret = {};
}

void WipeAndClear(QString &secret) {
	if (!secret.isEmpty() && secret.isDetached()) {
		bytes::set_with_const(
			bytes::make_span(
				reinterpret_cast<gsl::byte*>(secret.data()),
				secret.size() * sizeof(QChar)),
			gsl::byte());
	}
	secret = {};
}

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

QByteArray Encrypt(
		bytes::const_span key,
		uint64 keyFingerprint,
		bytes::const_span object,
		bool byCreator) {
	Expects(key.size() == kKeySize);
	Expects(!object.empty());
	Expects(object.size() % 4 == 0);

	const auto x = byCreator ? 0 : 8;

	const auto unpadded = 4 + int(object.size());
	const auto padding = ((16 - (unpadded % 16)) % 16)
		+ (2 + base::RandomValue<uint8>() % 3) * 16;
	auto plain = QByteArray(unpadded + padding, Qt::Uninitialized);
	const auto length = int32(object.size());
	memcpy(plain.data(), &length, 4);
	memcpy(plain.data() + 4, object.data(), object.size());
	base::RandomFill(plain.data() + unpadded, padding);

	const auto large = openssl::Sha256(
		key.subspan(88 + x, 32),
		bytes::make_span(plain));
	const auto msgKey = bytes::make_span(large).subspan(8, kMsgKeySize);

	auto result = QByteArray(
		kEnvelopeSize + plain.size(),
		Qt::Uninitialized);
	memcpy(result.data(), &keyFingerprint, 8);
	memcpy(result.data() + 8, msgKey.data(), kMsgKeySize);
	{
		const auto params = PrepareV2(key, msgKey, x);
		MTP::aesIgeEncryptRaw(
			plain.constData(),
			result.data() + kEnvelopeSize,
			plain.size(),
			params.key.data(),
			params.iv.data());
	}
	bytes::set_with_const(bytes::make_detached_span(plain), gsl::byte());
	return result;
}

base::expected<QByteArray, DecryptError> DecryptV2(
		bytes::const_span key,
		bytes::const_span data,
		bool byCreator) {
	Expects(key.size() == kKeySize);

	const auto size = int64(data.size()) - kMsgKeySize;
	if (size < 16 || size % 16 != 0 || size > kMaxDataSize) {
		return base::make_unexpected(DecryptError::BadData);
	}
	const auto msgKey = data.subspan(0, kMsgKeySize);
	const auto ciphertext = data.subspan(kMsgKeySize);

	const auto x = byCreator ? 0 : 8;
	auto plain = QByteArray(ciphertext.size(), Qt::Uninitialized);
	{
		const auto params = PrepareV2(key, msgKey, x);
		MTP::aesIgeDecryptRaw(
			ciphertext.data(),
			plain.data(),
			ciphertext.size(),
			params.key.data(),
			params.iv.data());
	}
	const auto fail = [&](DecryptError error) {
		bytes::set_with_const(
			bytes::make_detached_span(plain),
			gsl::byte());
		return base::make_unexpected(error);
	};

	const auto large = openssl::Sha256(
		key.subspan(88 + x, 32),
		bytes::make_span(plain));
	if (CRYPTO_memcmp(large.data() + 8, msgKey.data(), kMsgKeySize)) {
		return fail(DecryptError::BadMsgKey);
	}

	auto length = int32();
	memcpy(&length, plain.constData(), 4);
	const auto padding = int64(plain.size()) - 4 - int64(length);
	if (length <= 0
		|| (length % 4) != 0
		|| padding < 12
		|| padding > 1024) {
		return fail(DecryptError::BadLength);
	}
	auto result = QByteArray(plain.constData() + 4, length);
	bytes::set_with_const(bytes::make_detached_span(plain), gsl::byte());
	return result;
}

FileSecret GenerateFileSecret(int64 size) {
	Expects(size > 0);

	auto result = FileSecret{
		.key = QByteArray(kFileKeySize, Qt::Uninitialized),
		.iv = QByteArray(kFileIvSize, Qt::Uninitialized),
		.size = size,
	};
	base::RandomFill(result.key.data(), result.key.size());
	base::RandomFill(result.iv.data(), result.iv.size());
	return result;
}

int32 FileFingerprint(const FileSecret &secret) {
	Expects(secret.key.size() == kFileKeySize);
	Expects(secret.iv.size() == kFileIvSize);

	auto md5 = HashMd5();
	md5.feed(secret.key.constData(), secret.key.size());
	md5.feed(secret.iv.constData(), secret.iv.size());
	const auto digest = reinterpret_cast<const uchar*>(md5.result());
	auto result = int32();
	for (auto i = 0; i != 4; ++i) {
		result |= int32(digest[i] ^ digest[i + 4]) << (i * 8);
	}
	return result;
}

FileEncryptor::FileEncryptor(const FileSecret &secret) {
	Expects(secret.key.size() == kFileKeySize);
	Expects(secret.iv.size() == kFileIvSize);

	bytes::copy(_key, bytes::make_span(secret.key));
	bytes::copy(_iv, bytes::make_span(secret.iv));
}

FileEncryptor::~FileEncryptor() {
	bytes::set_with_const(_key, gsl::byte());
	bytes::set_with_const(_iv, gsl::byte());
}

QByteArray FileEncryptor::feed(bytes::const_span chunk) {
	Expects(chunk.size() % 16 == 0);

	if (chunk.empty()) {
		return QByteArray();
	}
	auto result = QByteArray(chunk.size(), Qt::Uninitialized);
	MTP::aesIgeEncryptRaw(
		chunk.data(),
		result.data(),
		chunk.size(),
		_key.data(),
		_iv.data());
	const auto iv = bytes::make_span(_iv);
	bytes::copy(
		iv.subspan(0, 16),
		bytes::make_span(result).subspan(result.size() - 16));
	bytes::copy(iv.subspan(16, 16), chunk.subspan(chunk.size() - 16));
	return result;
}

QByteArray FileEncryptor::finish(bytes::const_span chunk) {
	const auto padding = (16 - (chunk.size() % 16)) % 16;
	if (!padding) {
		return feed(chunk);
	}
	auto padded = QByteArray(chunk.size() + padding, Qt::Uninitialized);
	memcpy(padded.data(), chunk.data(), chunk.size());
	memset(padded.data() + chunk.size(), 0, padding);
	auto result = feed(bytes::make_span(padded));
	bytes::set_with_const(bytes::make_detached_span(padded), gsl::byte());
	return result;
}

QByteArray EncryptFile(const FileSecret &secret, bytes::const_span data) {
	Expects(int64(data.size()) == secret.size);

	return FileEncryptor(secret).finish(data);
}

std::optional<QByteArray> DecryptFile(
		const FileSecret &secret,
		bytes::const_span data) {
	const auto padding = int64(data.size()) - secret.size;
	if (!secret.valid()
		|| data.empty()
		|| (data.size() % 16 != 0)
		|| padding < 0
		|| padding >= 16) {
		return std::nullopt;
	}
	auto result = QByteArray(data.size(), Qt::Uninitialized);
	MTP::aesIgeDecryptRaw(
		data.data(),
		result.data(),
		data.size(),
		secret.key.constData(),
		secret.iv.constData());
	result.resize(secret.size);
	return result;
}

base::expected<QByteArray, DecryptError> DecryptV1(
		bytes::const_span key,
		bytes::const_span data) {
	Expects(key.size() == kKeySize);

	const auto size = int64(data.size()) - kMsgKeySize;
	if (size < 16 || size % 16 != 0 || size > kMaxDataSize) {
		return base::make_unexpected(DecryptError::BadData);
	}
	const auto msgKey = data.subspan(0, kMsgKeySize);
	const auto ciphertext = data.subspan(kMsgKeySize);

	auto plain = QByteArray(ciphertext.size(), Qt::Uninitialized);
	{
		const auto params = PrepareV1(key, msgKey);
		MTP::aesIgeDecryptRaw(
			ciphertext.data(),
			plain.data(),
			ciphertext.size(),
			params.key.data(),
			params.iv.data());
	}
	const auto fail = [&](DecryptError error) {
		bytes::set_with_const(
			bytes::make_detached_span(plain),
			gsl::byte());
		return base::make_unexpected(error);
	};

	auto length = int32();
	memcpy(&length, plain.constData(), 4);
	const auto padding = int64(plain.size()) - 4 - int64(length);
	if (length <= 0 || (length % 4) != 0 || padding < 0 || padding > 15) {
		return fail(DecryptError::BadLength);
	}
	const auto sha1 = openssl::Sha1(
		bytes::make_span(plain).subspan(0, 4 + length));
	if (CRYPTO_memcmp(sha1.data() + 4, msgKey.data(), kMsgKeySize)) {
		return fail(DecryptError::BadMsgKey);
	}
	auto result = QByteArray(plain.constData() + 4, length);
	bytes::set_with_const(bytes::make_detached_span(plain), gsl::byte());
	return result;
}

} // namespace SecretChats

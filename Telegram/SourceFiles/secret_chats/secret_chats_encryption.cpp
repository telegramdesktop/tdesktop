/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_encryption.h"

#include "base/openssl_help.h"
#include "base/random.h"

#include <openssl/aes.h>
#include <openssl/md5.h>

namespace SecretChats {
namespace {

constexpr auto kMaxDataSize = 1024 * 1024;
constexpr auto kFileChunkSize = 1024 * 1024;

void SecureWipe(bytes::span data) {
	if (!data.empty()) {
		OPENSSL_cleanse(data.data(), data.size());
	}
}

void IgeEncrypt(
		bytes::const_span src,
		bytes::span dst,
		bytes::const_span key,
		bytes::const_span iv) {
	Expects(src.size() == dst.size());
	Expects(key.size() == 32);
	Expects(iv.size() == 32);

	uchar aesKey[32];
	uchar aesIv[32];
	memcpy(aesKey, key.data(), sizeof(aesKey));
	memcpy(aesIv, iv.data(), sizeof(aesIv));
	AES_KEY aes;
	AES_set_encrypt_key(aesKey, 256, &aes);
	AES_ige_encrypt(
		reinterpret_cast<const uchar*>(src.data()),
		reinterpret_cast<uchar*>(dst.data()),
		src.size(),
		&aes,
		aesIv,
		AES_ENCRYPT);
	OPENSSL_cleanse(aesKey, sizeof(aesKey));
	OPENSSL_cleanse(aesIv, sizeof(aesIv));
	OPENSSL_cleanse(&aes, sizeof(aes));
}

void IgeDecrypt(
		bytes::const_span src,
		bytes::span dst,
		bytes::const_span key,
		bytes::const_span iv) {
	Expects(src.size() == dst.size());
	Expects(key.size() == 32);
	Expects(iv.size() == 32);

	uchar aesKey[32];
	uchar aesIv[32];
	memcpy(aesKey, key.data(), sizeof(aesKey));
	memcpy(aesIv, iv.data(), sizeof(aesIv));
	AES_KEY aes;
	AES_set_decrypt_key(aesKey, 256, &aes);
	AES_ige_encrypt(
		reinterpret_cast<const uchar*>(src.data()),
		reinterpret_cast<uchar*>(dst.data()),
		src.size(),
		&aes,
		aesIv,
		AES_DECRYPT);
	OPENSSL_cleanse(aesKey, sizeof(aesKey));
	OPENSSL_cleanse(aesIv, sizeof(aesIv));
	OPENSSL_cleanse(&aes, sizeof(aes));
}

struct AesParams {
	bytes::array<32> key;
	bytes::array<32> iv;

	~AesParams() {
		SecureWipe(key);
		SecureWipe(iv);
	}
};

[[nodiscard]] AesParams PrepareV2(
		bytes::const_span key,
		bytes::const_span msgKey,
		int x) {
	auto a = openssl::Sha256(msgKey, key.subspan(x, 36));
	auto b = openssl::Sha256(key.subspan(40 + x, 36), msgKey);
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
	SecureWipe(as);
	SecureWipe(bs);
	return result;
}

[[nodiscard]] AesParams PrepareV1(
		bytes::const_span key,
		bytes::const_span msgKey) {
	auto a = openssl::Sha1(msgKey, key.subspan(0, 32));
	auto b = openssl::Sha1(
		key.subspan(32, 16),
		msgKey,
		key.subspan(48, 16));
	auto c = openssl::Sha1(key.subspan(64, 32), msgKey);
	auto d = openssl::Sha1(msgKey, key.subspan(96, 32));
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
	SecureWipe(as);
	SecureWipe(bs);
	SecureWipe(cs);
	SecureWipe(ds);
	return result;
}

} // namespace

void WipeAndClear(QByteArray &secret) {
	secret.detach();
	if (!secret.isEmpty() && secret.isDetached()) {
		SecureWipe(bytes::make_detached_span(secret));
	}
	secret = {};
}

void WipeAndClear(QString &secret) {
	if (!secret.isEmpty() && secret.isDetached()) {
		SecureWipe(
			bytes::make_span(
				reinterpret_cast<gsl::byte*>(secret.data()),
				secret.size() * sizeof(QChar)));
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
	if (size) {
		memcpy(result.data() + padding, key.data(), size);
	}
	SecureWipe(key);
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
		IgeEncrypt(
			bytes::make_span(plain),
			bytes::make_detached_span(result).subspan(kEnvelopeSize),
			params.key,
			params.iv);
	}
	SecureWipe(bytes::make_detached_span(plain));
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
		IgeDecrypt(
			ciphertext,
			bytes::make_detached_span(plain),
			params.key,
			params.iv);
	}
	const auto fail = [&](DecryptError error) {
		SecureWipe(bytes::make_detached_span(plain));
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
	SecureWipe(bytes::make_detached_span(plain));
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

	uchar material[kFileKeySize + kFileIvSize];
	memcpy(material, secret.key.constData(), kFileKeySize);
	memcpy(material + kFileKeySize, secret.iv.constData(), kFileIvSize);
	uchar digest[MD5_DIGEST_LENGTH];
	MD5(material, sizeof(material), digest);
	OPENSSL_cleanse(material, sizeof(material));
	auto result = int32();
	for (auto i = 0; i != 4; ++i) {
		result |= int32(digest[i] ^ digest[i + 4]) << (i * 8);
	}
	OPENSSL_cleanse(digest, sizeof(digest));
	return result;
}

FileEncryptor::FileEncryptor(const FileSecret &secret) {
	Expects(secret.key.size() == kFileKeySize);
	Expects(secret.iv.size() == kFileIvSize);

	bytes::copy(_key, bytes::make_span(secret.key));
	bytes::copy(_iv, bytes::make_span(secret.iv));
}

FileEncryptor::~FileEncryptor() {
	SecureWipe(_key);
	SecureWipe(_iv);
}

void FileEncryptor::encryptInto(bytes::const_span chunk, bytes::span out) {
	Expects(chunk.size() % 16 == 0);
	Expects(!chunk.empty());
	Expects(out.size() == chunk.size());

	IgeEncrypt(chunk, out, _key, _iv);
	const auto iv = bytes::make_span(_iv);
	bytes::copy(iv.subspan(0, 16), out.subspan(out.size() - 16));
	bytes::copy(iv.subspan(16, 16), chunk.subspan(chunk.size() - 16));
}

QByteArray FileEncryptor::feed(bytes::const_span chunk) {
	Expects(chunk.size() % 16 == 0);

	if (chunk.empty()) {
		return QByteArray();
	}
	auto result = QByteArray(chunk.size(), Qt::Uninitialized);
	encryptInto(chunk, bytes::make_detached_span(result));
	return result;
}

void FileEncryptor::feedInPlace(bytes::span data) {
	Expects(data.size() % 16 == 0);

	if (data.empty()) {
		return;
	}
	auto scratch = QByteArray(
		std::min<int64>(data.size(), kFileChunkSize),
		Qt::Uninitialized);
	const auto out = bytes::make_detached_span(scratch);
	for (auto offset = int64(0); offset != data.size();) {
		const auto step = std::min<int64>(
			kFileChunkSize,
			data.size() - offset);
		const auto part = data.subspan(offset, step);
		encryptInto(part, out.subspan(0, step));
		memcpy(part.data(), out.data(), step);
		offset += step;
	}
}

QByteArray FileEncryptor::finish(bytes::const_span chunk) {
	const auto padding = (16 - (chunk.size() % 16)) % 16;
	if (!padding) {
		return feed(chunk);
	}
	const auto aligned = chunk.size() - (16 - padding);
	auto result = QByteArray(chunk.size() + padding, Qt::Uninitialized);
	const auto out = bytes::make_detached_span(result);
	if (aligned) {
		encryptInto(
			chunk.subspan(0, aligned),
			out.subspan(
			0,
			aligned));
	}
	auto tail = bytes::array<16>();
	bytes::copy(tail, chunk.subspan(aligned));
	encryptInto(tail, out.subspan(aligned));
	SecureWipe(tail);
	return result;
}

QByteArray EncryptFileContents(
	const FileSecret &secret,
	bytes::const_span data) {
	Expects(int64(data.size()) == secret.size);

	return FileEncryptor(secret).finish(data);
}

void EncryptFileContentsInPlace(const FileSecret &secret, QByteArray &data) {
	Expects(int64(data.size()) == secret.size);

	const auto size = data.size();
	const auto padding = (16 - (size % 16)) % 16;
	if (padding) {
		auto padded = QByteArray(size + padding, Qt::Uninitialized);
		memcpy(padded.data(), data.constData(), size);
		memset(padded.data() + size, 0, padding);
		WipeAndClear(data);
		data = std::move(padded);
	}
	FileEncryptor(secret).feedInPlace(bytes::make_detached_span(data));
}

namespace {

bool EncryptedFileSizeMatches(const FileSecret &secret, int64 size) {
	const auto padding = size - secret.size;
	return secret.valid()
		&& size > 0
		&& (size % 16 == 0)
		&& padding >= 0
		&& padding < 16;
}

void DecryptFileInPlace(const FileSecret &secret, bytes::span data) {
	auto iv = bytes::array<kFileIvSize>();
	bytes::copy(iv, bytes::make_span(secret.iv));
	auto scratch = QByteArray(
		std::min<int64>(data.size(), kFileChunkSize),
		Qt::Uninitialized);
	const auto out = bytes::make_detached_span(scratch);
	for (auto offset = int64(0); offset != data.size();) {
		const auto step = std::min<int64>(
			kFileChunkSize,
			data.size() - offset);
		const auto part = data.subspan(offset, step);
		IgeDecrypt(
			part,
			out.subspan(0, step),
			bytes::make_span(secret.key),
			iv);
		bytes::copy(
			bytes::span(iv).subspan(0, 16),
			part.subspan(step - 16, 16));
		bytes::copy(
			bytes::span(iv).subspan(16, 16),
			out.subspan(step - 16, 16));
		memcpy(part.data(), out.data(), step);
		offset += step;
	}
	SecureWipe(out);
	SecureWipe(iv);
}

} // namespace

bool DecryptFileContentsInPlace(const FileSecret &secret, QByteArray &data) {
	if (!EncryptedFileSizeMatches(secret, data.size())) {
		return false;
	}
	DecryptFileInPlace(secret, bytes::make_detached_span(data));
	data.resize(secret.size);
	return true;
}

std::optional<QByteArray> DecryptFileContents(
		const FileSecret &secret,
		bytes::const_span data) {
	if (!EncryptedFileSizeMatches(secret, data.size())) {
		return std::nullopt;
	}
	auto result = QByteArray(
		reinterpret_cast<const char*>(data.data()),
		data.size());
	DecryptFileInPlace(secret, bytes::make_detached_span(result));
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
		IgeDecrypt(
			ciphertext,
			bytes::make_detached_span(plain),
			params.key,
			params.iv);
	}
	const auto fail = [&](DecryptError error) {
		SecureWipe(bytes::make_detached_span(plain));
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
	SecureWipe(bytes::make_detached_span(plain));
	return result;
}

} // namespace SecretChats

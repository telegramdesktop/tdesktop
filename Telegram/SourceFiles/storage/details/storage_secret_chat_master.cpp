/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_master.h"

#include "base/assertion.h"
#include "base/openssl_help.h"
#include "logs.h"
#include "storage/storage_encryption.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif // !Q_OS_WIN

#ifdef Q_OS_MAC
#include <Security/Security.h>
#endif // Q_OS_MAC

#ifdef Q_OS_WIN
#include <wincrypt.h>
#include <windows.h>
#endif // Q_OS_WIN

namespace Storage::details {
namespace {

constexpr auto kMagic = "TSCM";
constexpr auto kVersion = qint32(1);
constexpr auto kWrapOsKeystore = qint32(1);
constexpr auto kWrapFallback = qint32(2);
constexpr auto kKeySize = int64(32);
constexpr auto kSaltSize = int64(32);
constexpr auto kIvSize = int64(16);
constexpr auto kTagSize = int64(32);

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] QByteArray Sha256(const QByteArray &data) {
	const auto hash = openssl::Sha256(ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(hash.data()),
		hash.size());
}

[[nodiscard]] QByteArray HmacSha256(
		const QByteArray &key,
		const QByteArray &data) {
	const auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

[[nodiscard]] QByteArray Derive(
		const QByteArray &secret,
		const QByteArray &info,
		int size) {
	auto result = QByteArray();
	result.reserve(size * 2);
	auto block = QByteArray();
	auto counter = char(1);
	while (result.size() < size) {
		auto data = block;
		data.append(info);
		data += counter;
		block = HmacSha256(secret, data);
		result.append(block);
		++counter;
	}
	return result.left(size);
}

[[nodiscard]] QByteArray RandomBytes(int64 size) {
	auto random = bytes::vector(size);
	bytes::set_random(random);
	return QByteArray(
		reinterpret_cast<const char*>(random.data()),
		size);
}

[[nodiscard]] bool SyncPathToDisk(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadWrite)) {
		return false;
	}
#ifdef Q_OS_WIN
	return FlushFileBuffers(reinterpret_cast<HANDLE>(file.handle())) != 0;
#else // Q_OS_WIN
	return ::fsync(file.handle()) == 0;
#endif // Q_OS_WIN
}

[[nodiscard]] bool SyncDirectoryToDisk(const QString &path) {
#ifdef Q_OS_WIN
	return true;
#else // Q_OS_WIN
	const auto dir = QFileInfo(path).absolutePath().toUtf8();
	const auto fd = ::open(dir.constData(), O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		return false;
	}
	const auto result = (::fsync(fd) == 0);
	::close(fd);
	return result;
#endif // Q_OS_WIN
}

[[nodiscard]] bool ReplaceFileAtomic(
		const QString &temp, const QString &target) {
#ifdef Q_OS_WIN
	const auto result = MoveFileExW(
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(temp).utf16()),
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(target).utf16()),
		MOVEFILE_REPLACE_EXISTING);
	return result != 0;
#else // Q_OS_WIN
	return ::rename(
		temp.toUtf8().constData(),
		target.toUtf8().constData())
		== 0;
#endif // Q_OS_WIN
}

} // namespace

#ifdef Q_OS_MAC

class KeychainKeystore final : public SecretChatKeystore {
public:
	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element) override;
};

inline std::optional<QByteArray> KeychainKeystore::loadOrCreate(
		const QByteArray &element) {
	const auto service = QByteArray("tprivate scmk");
	UInt32 length = 0;
	auto data = (void*)nullptr;
	const auto find = SecKeychainFindGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		&length,
		&data,
		nullptr);
	if (find == errSecSuccess) {
		auto result = QByteArray(
			static_cast<const char*>(data),
			int(length));
		SecKeychainItemFreeContent(nullptr, data);
		return result;
	} else if (find != errSecItemNotFound) {
		LOG(("SecretChats Error: keychain find failed (%1)."
			).arg(int(find)));
		return std::nullopt;
	}
	const auto fresh = RandomBytes(kKeySize);
	const auto add = SecKeychainAddGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		UInt32(fresh.size()),
		fresh.constData(),
		nullptr);
	if (add != errSecSuccess) {
		LOG(("SecretChats Error: keychain add failed (%1)."
			).arg(int(add)));
		return std::nullopt;
	}
	return fresh;
}

#endif // Q_OS_MAC

#ifdef Q_OS_WIN

class DpapiKeystore final : public SecretChatKeystore {
public:
	explicit DpapiKeystore(const QString &path);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element) override;

private:
	QString _path;
};

inline DpapiKeystore::DpapiKeystore(const QString &path)
: _path(path + u"keysecret_scmk"_q) {
}

inline std::optional<QByteArray> DpapiKeystore::loadOrCreate(
		const QByteArray &element) {
	auto file = QFile(_path);
	if (file.exists()) {
		if (!file.open(QIODevice::ReadOnly)) {
			LOG(("SecretChats Error: could not read the "
				"DPAPI secret."
				).arg(_path));
			return std::nullopt;
		}
		const auto wrapped = file.readAll();
		file.close();
		const auto in = DATA_BLOB{
			DWORD(wrapped.size()),
			reinterpret_cast<BYTE*>(wrapped.data()),
		};
		auto out = DATA_BLOB{};
		if (!CryptUnprotectData(
				&in,
				nullptr,
				nullptr,
				nullptr,
				nullptr,
				CRYPTPROTECT_UI_FORBIDDEN,
				&out)) {
			LOG(("SecretChats Error: DPAPI unprotect "
				"failed."));
			return std::nullopt;
		}
		auto result = QByteArray(
			reinterpret_cast<const char*>(out.pbData),
			int(out.cbData));
		LocalFree(out.pbData);
		return result;
	}
	const auto fresh = RandomBytes(kKeySize);
	const auto in = DATA_BLOB{
		DWORD(fresh.size()),
		reinterpret_cast<BYTE*>(fresh.data()),
	};
	auto out = DATA_BLOB{};
	if (!CryptProtectData(
			&in,
			L"tprivate scmk",
			nullptr,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&out)) {
		LOG(("SecretChats Error: DPAPI protect failed."));
		return std::nullopt;
	}
	const auto wrapped = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	LocalFree(out.pbData);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
		|| file.write(wrapped) != wrapped.size()) {
		LOG(("SecretChats Error: could not write the DPAPI "
			"secret."));
		return std::nullopt;
	}
	return fresh;
}

#endif // Q_OS_WIN

class FallbackKeystore final : public SecretChatKeystore {
public:
	explicit FallbackKeystore(const QString &basePath);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element) override;

private:
	QByteArray _prefix;
};

inline FallbackKeystore::FallbackKeystore(const QString &basePath)
: _prefix("tprivate scmk fallback " + basePath.toUtf8()) {
}

inline std::optional<QByteArray> FallbackKeystore::loadOrCreate(
		const QByteArray &element) {
	return Sha256(_prefix + element);
}

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &basePath) {
#ifdef Q_OS_MAC
	return std::make_unique<KeychainKeystore>();
#elif defined(Q_OS_WIN)
	return std::make_unique<DpapiKeystore>(basePath);
#else
	return nullptr;
#endif
}

std::unique_ptr<SecretChatKeystore> CreateFallbackKeystore(
		const QString &basePath) {
	return std::make_unique<FallbackKeystore>(basePath);
}

SecretChatMasterKey::SecretChatMasterKey(
	const QString &basePath,
	std::unique_ptr<SecretChatKeystore> keystore,
	bool osKeystore)
: _basePath(basePath)
, _keystore(std::move(keystore))
, _osKeystore(osKeystore) {
	if (!_keystore) {
		_keystore = CreateFallbackKeystore(_basePath);
		_osKeystore = false;
		LOG(("SecretChats Warning: no OS keystore on this platform, "
			"secret chats use the file fallback (protection "
			"degraded)."));
	}
}

QByteArray SecretChatMasterKey::elementId() const {
	return "scmk-" + Sha256(_basePath.toUtf8()).left(8).toHex();
}

QByteArray SecretChatMasterKey::wrapKey(
		const QByteArray &secret,
		const QByteArray &salt) const {
	return Derive(
		secret,
		"tprivate scmk wrap " + elementId() + " " + salt.toHex(),
		32);
}

QByteArray SecretChatMasterKey::macKey(
		const QByteArray &secret,
		const QByteArray &salt) const {
	return Derive(
		secret,
		"tprivate scmk wrap mac " + elementId() + " " + salt.toHex(),
		32);
}

QByteArray SecretChatMasterKey::subkey(const QByteArray &identity) const {
	Expects(_mode != SecretChatMasterMode::Locked);

	return Derive(_key, "tprivate scmk subkey " + identity, 64);
}

SecretChatMasterMode SecretChatMasterKey::mode() const {
	return _mode;
}

bool SecretChatMasterKey::writeWrapped(
		const QByteArray &keystoreSecret,
		bool osKeystore) {
	const auto target = _basePath + u"scmk"_q;
	const auto temp = target + u"t"_q;
	const auto salt = RandomBytes(kSaltSize);
	const auto iv = RandomBytes(kIvSize);
	const auto wrap = wrapKey(keystoreSecret, salt);
	const auto mac = macKey(keystoreSecret, salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(iv));
	auto sealed = _key;
	state.encrypt(bytes::make_detached_span(sealed), 0);

	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(&kVersion),
		sizeof(kVersion));
	const auto wrapType = osKeystore ? kWrapOsKeystore : kWrapFallback;
	out.append(
		reinterpret_cast<const char*>(&wrapType),
		sizeof(wrapType));
	const auto element = elementId();
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	out.append(salt);
	out.append(iv);
	out.append(sealed);
	const auto tag = HmacSha256(mac, out);
	out.append(tag);
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
			|| file.write(out) != out.size()
			|| !SyncPathToDisk(temp)) {
			file.remove();
			LOG(("SecretChats Error: could not write the master "
				"key file."));
			return false;
		}
		file.close();
	}
	if (!ReplaceFileAtomic(temp, target)) {
		QFile::remove(temp);
		LOG(("SecretChats Error: could not swap the master key "
			"file."));
		return false;
	}
	SyncDirectoryToDisk(_basePath);
	return true;
}

bool SecretChatMasterKey::loadOrCreate() {
	const auto target = _basePath + u"scmk"_q;
	const auto element = elementId();
	auto file = QFile(target);
	auto data = QByteArray();
	const auto existed = file.exists();
	if (existed) {
		if (!file.open(QIODevice::ReadOnly)) {
			LOG(("SecretChats Error: could not read the master "
				"key file, "
				"secret chats are locked."));
			return false;
		}
		data = file.readAll();
		file.close();
	}
	if (!existed || data.isEmpty()) {
		auto keystoreSecret = _keystore->loadOrCreate(element);
		auto osKeystore = _osKeystore;
		if (!keystoreSecret) {
			LOG(("SecretChats Warning: OS keystore failed at "
				"creation, "
				"secret chats use the file fallback "
				"(degraded)."));
			_keystore = CreateFallbackKeystore(_basePath);
			_osKeystore = false;
			osKeystore = false;
			keystoreSecret = _keystore->loadOrCreate(element);
		}
		if (!keystoreSecret || keystoreSecret->isEmpty()) {
			return false;
		}
		_key = RandomBytes(kKeySize);
		if (!writeWrapped(*keystoreSecret, osKeystore)) {
			return false;
		}
		_mode = osKeystore
			? SecretChatMasterMode::OsKeystore
			: SecretChatMasterMode::FileFallback;
		return true;
	}
	if (data.size() < 12
		|| memcmp(data.constData(), kMagic, 4) != 0) {
		LOG(("SecretChats Error: master key file is damaged, secret "
			"chats "
			"are locked."));
		return false;
	}
	auto version = qint32();
	memcpy(&version, data.constData() + 4, sizeof(version));
	auto wrapType = qint32();
	memcpy(&wrapType, data.constData() + 8, sizeof(wrapType));
	if (version != kVersion
		|| (wrapType != kWrapOsKeystore
			&& wrapType != kWrapFallback)) {
		LOG(("SecretChats Error: unknown master key file (%1/%2), "
			"secret "
			"chats are locked.").arg(version).arg(wrapType));
		return false;
	}
	auto elementSize = qint32();
	memcpy(&elementSize, data.constData() + 12, sizeof(elementSize));
	if (elementSize <= 0
		|| data.size()
			< 16
				+ elementSize
				+ kSaltSize
				+ kIvSize
				+ kKeySize
				+ kTagSize) {
		LOG(("SecretChats Error: master key file is truncated, "
			"secret "
			"chats are locked."));
		return false;
	}
	auto offset = 16 + elementSize;
	const auto salt = data.mid(offset, kSaltSize);
	offset += kSaltSize;
	const auto iv = data.mid(offset, kIvSize);
	offset += kIvSize;
	const auto sealed = data.mid(offset, kKeySize);
	offset += kKeySize;
	const auto tag = data.mid(offset, kTagSize);

	const auto fallback = (wrapType == kWrapFallback);
	auto keystoreSecret = fallback
		? CreateFallbackKeystore(_basePath)->loadOrCreate(element)
		: _keystore->loadOrCreate(element);
	if (!keystoreSecret || keystoreSecret->isEmpty()) {
		LOG(("SecretChats Error: keystore failed at unlock, secret "
			"chats "
			"are locked."));
		return false;
	}
	const auto mac = macKey(*keystoreSecret, salt);
	const auto expected = HmacSha256(
		mac,
		data.left(offset));
	if (tag != expected) {
		LOG(("SecretChats Error: master key file failed its seal "
			"(wrong "
			"machine or damaged), secret chats are locked."));
		return false;
	}
	const auto wrap = wrapKey(*keystoreSecret, salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(iv));
	auto key = sealed;
	state.decrypt(bytes::make_detached_span(key), 0);
	_key = key;
	if (!fallback) {
		_mode = SecretChatMasterMode::OsKeystore;
	} else {
		_mode = SecretChatMasterMode::FileFallback;
	}
	return true;
}

} // namespace Storage::details

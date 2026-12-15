/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_master.h"

#include "base/assertion.h"
#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_master_file.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>

namespace Storage::details {
namespace {

using namespace SecretChatMasterFile;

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
	auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	const auto wipe = gsl::finally([&] {
		OPENSSL_cleanse(mac.data(), mac.size());
	});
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
		SecretChats::WipeAndClear(block);
		block = HmacSha256(secret, data);
		SecretChats::WipeAndClear(data);
		result.append(block);
		++counter;
	}
	auto out = result.left(size);
	SecretChats::WipeAndClear(result);
	SecretChats::WipeAndClear(block);
	return out;
}

[[nodiscard]] QByteArray RandomBytes(int64 size) {
	auto result = QByteArray(int(size), Qt::Uninitialized);
	bytes::set_random(bytes::make_detached_span(result));
	return result;
}

constexpr auto kKeySize = 32;
constexpr char kRecordPrefix[] = "TSCM\x05";
constexpr auto kTypeOffset = int(sizeof(kRecordPrefix)) - 1;
constexpr auto kHeaderSize = kTypeOffset + 1;
constexpr auto kRecordSize = kHeaderSize + 2 * kKeySize;
constexpr auto kProfile = char(1);
constexpr auto kSystem = char(2);

[[nodiscard]] QString MasterAnchorName(const QString &basePath) {
	return basePath + u"scmkg"_q;
}

[[nodiscard]] char RecordType(const QByteArray &record) {
	return (record.size() == kRecordSize && record.startsWith(kRecordPrefix))
		? record[kTypeOffset]
		: char(0);
}

[[nodiscard]] QByteArray ProtectionKey(
		const QByteArray &profileSecret,
		const QByteArray &osSecret) {
	return HmacSha256(profileSecret, osSecret);
}

[[nodiscard]] QByteArray MasterKey(
		const QByteArray &profileSecret,
		const QByteArray &osSecret,
		const QByteArray &element,
		const QByteArray &header) {
	auto secret = ProtectionKey(profileSecret, osSecret);
	auto result = HmacSha256(secret, "scmk master " + element + header);
	SecretChats::WipeAndClear(secret);
	return result;
}

[[nodiscard]] QByteArray MasterTag(const QByteArray &key) {
	return HmacSha256(key, "scmk authentication");
}

[[nodiscard]] QByteArray MasterAnchor(const QByteArray &key) {
	return HmacSha256(key, "scmk anchor");
}

} // namespace

QByteArray SecretChatKeystoreElement(const QString &basePath) {
	return "scmk-" + Sha256(basePath.toUtf8()).left(8).toHex();
}

bool RemoveSecretChatMasterFiles(const QString &basePath) {
	const auto removeChecked = [](const QString &name) {
		if (!QFile::exists(name)) {
			return true;
		}
		const auto info = QFileInfo(name);
		const auto parent = QFileInfo(info.absolutePath());
		if (info.isSymLink()
			|| parent.isSymLink()
			|| !parent.isDir()) {
			return false;
		}
		return QFile::remove(name);
	};
	const auto removeTemps = [&](const QString &target) {
		const auto dir = QDir(QFileInfo(target).absolutePath());
		const auto pattern = QFileInfo(TempFileName(target)).fileName()
			+ u"*"_q;
		const auto temps = dir.entryInfoList(
			{ pattern },
			QDir::Files | QDir::Hidden | QDir::System);
		for (const auto &temp : temps) {
			if (!removeChecked(temp.absoluteFilePath())) {
				LOG(("SecretChats Error: could not remove a "
					"master key "
					"file."));
				return false;
			}
		}
		return true;
	};
	for (const auto mirror : { false, true }) {
		const auto path = MasterFileName(basePath, mirror);
		for (const auto &name : { path, TempFileName(path) }) {
			if (!removeChecked(name)) {
				LOG(("SecretChats Error: could not remove a "
					"master key "
					"file."));
				return false;
			}
		}
		if (!removeTemps(path)) {
			return false;
		}
	}
	const auto anchorPath = MasterAnchorName(basePath);
	for (const auto &name : { anchorPath, TempFileName(anchorPath) }) {
		if (!removeChecked(name)) {
			LOG(("SecretChats Error: could not remove a "
				"master key "
				"file."));
			return false;
		}
	}
	if (!removeTemps(anchorPath)) {
		return false;
	}
	const auto markerPath = CreationMarkerName(basePath);
	for (const auto &name : { markerPath, TempFileName(markerPath) }) {
		if (!removeChecked(name)) {
			LOG(("SecretChats Error: could not remove a "
				"master key "
				"file."));
			return false;
		}
	}
	if (!removeTemps(markerPath)) {
		return false;
	}
	return true;
}

SecretChatMasterKey::SecretChatMasterKey(
	const QString &basePath,
	std::unique_ptr<SecretChatKeystore> keystore,
	bool requireExisting)
: _basePath(basePath)
, _keystore(std::move(keystore))
, _requireExisting(requireExisting) {
}

SecretChatMasterKey::~SecretChatMasterKey() {
	SecretChats::WipeAndClear(_key);
}

SecretChatMasterKey &SecretChatMasterKey::operator=(
		SecretChatMasterKey &&other) noexcept {
	if (this != &other) {
		SecretChats::WipeAndClear(_key);
		_basePath = std::move(other._basePath);
		_keystore = std::move(other._keystore);
		_requireExisting = other._requireExisting;
		_mode = other._mode;
		_key = std::move(other._key);
	}
	return *this;
}

SecretChatMasterMode SecretChatMasterKey::mode() const {
	return _key.isEmpty() ? SecretChatMasterMode::Locked : _mode;
}

QByteArray SecretChatMasterKey::subkey(const QByteArray &identity) const {
	Expects(!_key.isEmpty());
	return Derive(_key, "tprivate scmk subkey " + identity, 64);
}

bool SecretChatMasterKey::create(
		const QByteArray &profileSecret,
		bool system) {
	const auto element = SecretChatKeystoreElement(_basePath);
	auto osSecret = QByteArray();
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(osSecret);
	});
	if (system) {
		auto existing = _keystore->loadOrCreate(element);
		if (existing) {
			osSecret = std::move(*existing);
		} else {
			const auto prepare = [&](const QByteArray &fresh) {
				auto key = ProtectionKey(profileSecret, fresh);
				const auto ok = WriteCreationMarker(_basePath, element, key);
				SecretChats::WipeAndClear(key);
				return ok;
			};
			auto fresh = _keystore->loadOrCreate(element, true, prepare);
			if (!fresh) {
				return false;
			}
			auto confirmed = _keystore->loadOrCreate(element);
			const auto matches = confirmed && EqualBytes(*confirmed, *fresh);
			SecretChats::WipeAndClear(*fresh);
			if (!matches) {
				if (confirmed) {
					SecretChats::WipeAndClear(*confirmed);
				}
				return false;
			}
			osSecret = std::move(*confirmed);
		}
		auto key = ProtectionKey(profileSecret, osSecret);
		const auto prepared = CreationWasInterrupted(_basePath, element, key);
		SecretChats::WipeAndClear(key);
		if (!prepared || osSecret.size() != kKeySize) {
			return false;
		}
	}
	auto record = QByteArray(kRecordPrefix);
	record.append(system ? kSystem : kProfile);
	record.append(RandomBytes(kKeySize));
	auto key = MasterKey(profileSecret, osSecret, element, record);
	const auto wipeKey = gsl::finally([&] {
		SecretChats::WipeAndClear(key);
	});
	record.append(MasterTag(key));
	const auto main = MasterFileName(_basePath, false);
	const auto mirror = MasterFileName(_basePath, true);
	if (!WriteMasterFile(MasterAnchorName(_basePath), MasterAnchor(key))
		|| !WriteMasterFile(mirror, record)
		|| !WriteMasterFile(main, record)
		|| !RemoveCreationMarker(_basePath)) {
		return false;
	}
	_key = std::move(key);
	_mode = system
		? SecretChatMasterMode::OsKeystore
		: SecretChatMasterMode::LocalKey;
	return true;
}

QByteArray SecretChatMasterKey::open(
		const QByteArray &record,
		const QByteArray &anchor,
		const QByteArray &profileSecret,
		const QByteArray &osSecret) const {
	const auto type = RecordType(record);
	if (type != kProfile
		&& (type != kSystem || osSecret.size() != kKeySize)) {
		return {};
	}
	auto key = MasterKey(
		profileSecret,
		(type == kSystem) ? osSecret : QByteArray(),
		SecretChatKeystoreElement(_basePath),
		record.left(kHeaderSize + kKeySize));
	if (!EqualBytes(record.right(kKeySize), MasterTag(key))
		|| !EqualBytes(anchor, MasterAnchor(key))) {
		SecretChats::WipeAndClear(key);
		return {};
	}
	return key;
}

bool SecretChatMasterKey::loadOrCreate(const QByteArray &profileSecret) {
	SecretChats::WipeAndClear(_key);
	if (profileSecret.size() != kKeySize) {
		return false;
	}
	const auto main = MasterFileName(_basePath, false);
	const auto mirror = MasterFileName(_basePath, true);
	if (!QFile::exists(main) && !QFile::exists(mirror)) {
		if (_requireExisting) {
			return false;
		}
		const auto system = _keystore && !_keystore->allowsLocalKey();
		return create(profileSecret, system);
	}
	const auto anchor = ReadMasterBytes(MasterAnchorName(_basePath));
	if (anchor.size() != kKeySize) {
		return false;
	}
	const auto element = SecretChatKeystoreElement(_basePath);
	const auto first = ReadMasterBytes(main);
	const auto second = ReadMasterBytes(mirror);
	auto osSecret = QByteArray();
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(osSecret);
	});
	if (_keystore
		&& (RecordType(first) == kSystem || RecordType(second) == kSystem)) {
		auto loaded = _keystore->loadOrCreate(element);
		if (loaded) {
			osSecret = std::move(*loaded);
		}
	}
	auto key = open(first, anchor, profileSecret, osSecret);
	const auto wipeKey = gsl::finally([&] {
		SecretChats::WipeAndClear(key);
	});
	const auto restore = key.isEmpty();
	if (restore && first != second) {
		key = open(second, anchor, profileSecret, osSecret);
	}
	if (key.isEmpty()) {
		if (!_requireExisting
			&& !QFile::exists(main)
			&& RecordType(second) == kSystem
			&& osSecret.isEmpty()
			&& _keystore
			&& !_keystore->allowsLocalKey()
			&& _keystore->confirmsAbsent(element)) {
			return RemoveSecretChatMasterFiles(_basePath)
				&& create(profileSecret, true);
		}
		return false;
	}
	const auto &valid = restore ? second : first;
	if (first != second && !WriteMasterFile(restore ? main : mirror, valid)) {
		return false;
	}
	if (!RemoveCreationMarker(_basePath)) {
		LOG(("SecretChats Warning: could not remove creation marker."));
	}
	_key = std::move(key);
	_mode = (RecordType(valid) == kSystem)
		? SecretChatMasterMode::OsKeystore
		: SecretChatMasterMode::LocalKey;
	return true;
}

} // namespace Storage::details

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
#include "storage/storage_encryption.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <limits>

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

[[nodiscard]] QByteArray FileSealKey(
		const QByteArray &key,
		const QByteArray &element) {
	return Derive(key, "tprivate scmk file seal " + element, 32);
}

[[nodiscard]] bool OpensFileSeal(
		const RawMaster &parsed,
		const QByteArray &key,
		const QByteArray &element) {
	if (parsed.version == kLegacyVersion || parsed.macData.isEmpty()) {
		return false;
	}
	auto sealKey = FileSealKey(key, element);
	const auto expected = HmacSha256(sealKey, parsed.macData);
	SecretChats::WipeAndClear(sealKey);
	return EqualBytes(parsed.seal, expected);
}

[[nodiscard]] QString GenerationAnchorName(const QString &basePath) {
	return basePath + u"scmkg"_q;
}

[[nodiscard]] QByteArray GenerationAnchorData(
		const QByteArray &key,
		const QByteArray &element,
		qint32 generation) {
	auto out = QByteArray();
	out.append((const char*)&generation, sizeof(generation));
	auto elementSize = qint32(element.size());
	out.append((const char*)&elementSize, sizeof(elementSize));
	out.append(element);
	auto anchorKey = Derive(
		key,
		"tprivate scmk generation anchor " + element,
		32);
	out.append(HmacSha256(anchorKey, out));
	SecretChats::WipeAndClear(anchorKey);
	return out;
}

[[nodiscard]] bool WriteGenerationAnchor(
		const QByteArray &key,
		const QByteArray &element,
		const QString &path,
		qint32 generation) {
	return WriteMasterFile(
		path,
		GenerationAnchorData(key, element, generation));
}

[[nodiscard]] bool AnchoredGeneration(
		const QByteArray &key,
		const QByteArray &element,
		const QString &path,
		qint32 &generation) {
	const auto data = ReadMasterBytes(path);
	if (data.size() != 2 * sizeof(qint32) + element.size() + kTagSize) {
		return false;
	}
	memcpy(&generation, data.constData(), sizeof(generation));
	return (generation > 0)
		&& EqualBytes(data, GenerationAnchorData(key, element, generation));
}

[[nodiscard]] QByteArray LegacyWrapperMacData(
		const QByteArray &element,
		const RawWrapper &wrapper) {
	auto out = QByteArray();
	out.append(kMagic, 4);
	auto version = kLegacyVersion;
	out.append(reinterpret_cast<const char*>(&version), sizeof(version));
	auto type = wrapper.type;
	out.append(reinterpret_cast<const char*>(&type), sizeof(type));
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	out.append(wrapper.salt);
	out.append(wrapper.iv);
	out.append(wrapper.sealed);
	return out;
}

void RestoreMasterFile(const QString &path, const QByteArray &bytes) {
	if (!bytes.isEmpty()) {
		if (!WriteMasterFile(path, bytes)) {
			LOG(("SecretChats Error: could not restore the master key "
				"file."));
		}
	} else if (QFile::exists(path) && !QFile::remove(path)) {
		LOG(("SecretChats Error: could not remove the master key "
			"file."));
	}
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
	const auto anchorPath = GenerationAnchorName(basePath);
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
	bool osKeystore,
	bool requireExisting)
: _basePath(basePath)
, _keystore(std::move(keystore))
, _osKeystore(osKeystore && _keystore != nullptr)
, _requireExisting(requireExisting) {
}

SecretChatMasterKey::~SecretChatMasterKey() {
	wipeSecrets();
}

SecretChatMasterKey &SecretChatMasterKey::operator=(
		SecretChatMasterKey &&other) noexcept {
	if (this != &other) {
		wipeSecrets();
		_basePath = std::move(other._basePath);
		_keystore = std::move(other._keystore);
		_osKeystore = other._osKeystore;
		_requireExisting = other._requireExisting;
		_mode = other._mode;
		_generation = other._generation;
		_explicitProtection = other._explicitProtection;
		_key = std::move(other._key);
		_osSecret = std::move(other._osSecret);
		_passcodeSecret = std::move(other._passcodeSecret);
		_wrappers = std::move(other._wrappers);
	}
	return *this;
}

void SecretChatMasterKey::wipeSecrets() {
	SecretChats::WipeAndClear(_key);
	SecretChats::WipeAndClear(_osSecret);
	SecretChats::WipeAndClear(_passcodeSecret);
}

QByteArray SecretChatMasterKey::elementId() const {
	return SecretChatKeystoreElement(_basePath);
}

QByteArray SecretChatMasterKey::wrapKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const {
	const auto info
		= (type == kWrapPasscode)
		? QByteArray(
			"tprivate scmk pass wrap "
				+ elementId()
				+ " "
				+ salt.toHex())
		: QByteArray(
			"tprivate scmk wrap "
				+ elementId()
				+ " "
				+ salt.toHex());
	return Derive(secret, info, 32);
}

QByteArray SecretChatMasterKey::macKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const {
	const auto info
		= (type == kWrapPasscode)
		? QByteArray(
			"tprivate scmk pass wrap mac "
				+ elementId()
				+ " "
				+ salt.toHex())
		: QByteArray(
			"tprivate scmk wrap mac "
				+ elementId()
				+ " "
				+ salt.toHex());
	return Derive(secret, info, 32);
}

QByteArray SecretChatMasterKey::subkey(const QByteArray &identity) const {
	Expects(_mode != SecretChatMasterMode::Locked);

	return Derive(_key, "tprivate scmk subkey " + identity, 64);
}

SecretChatMasterMode SecretChatMasterKey::mode() const {
	return _mode;
}

QByteArray SecretChatMasterKey::wrapperMacData(
		const Wrapper &wrapper) const {
	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(&kVersion),
		sizeof(kVersion));
	const auto element = elementId();
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	const auto type = wrapper.type;
	out.append(reinterpret_cast<const char*>(&type), sizeof(type));
	out.append(wrapper.salt);
	out.append(wrapper.iv);
	out.append(wrapper.sealed);
	return out;
}

SecretChatMasterKey::Wrapper SecretChatMasterKey::sealWrapper(
		qint32 type,
		const QByteArray &secret) const {
	Expects(type == kWrapOsKeystore
		|| type == kWrapPasscode
		|| type == kWrapLocalKey);
	Expects(!_key.isEmpty());

	auto wrapper = Wrapper();
	wrapper.type = type;
	wrapper.salt = RandomBytes(kSaltSize);
	wrapper.iv = RandomBytes(kIvSize);
	auto wrap = wrapKey(type, secret, wrapper.salt);
	auto mac = macKey(type, secret, wrapper.salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(wrapper.iv));
	const auto wipeState = gsl::finally([&] {
		OPENSSL_cleanse(&state, sizeof(state)); });
	SecretChats::WipeAndClear(wrap);
	wrapper.sealed = _key;
	state.encrypt(bytes::make_detached_span(wrapper.sealed), 0);
	wrapper.tag = HmacSha256(mac, wrapperMacData(wrapper));
	SecretChats::WipeAndClear(mac);
	return wrapper;
}

bool SecretChatMasterKey::opensWrapper(
		const Wrapper &wrapper,
		const QByteArray &secret) const {
	auto mac = macKey(wrapper.type, secret, wrapper.salt);
	const auto expected = HmacSha256(mac, wrapperMacData(wrapper));
	SecretChats::WipeAndClear(mac);
	return EqualBytes(wrapper.tag, expected);
}

bool SecretChatMasterKey::writeWrappers(
		const std::vector<Wrapper> &wrappers) {
	Expects(!_key.isEmpty());

	if (wrappers.empty() || wrappers.size() > kMaxWrappers) {
		return false;
	}
	auto generation = _generation;
	if (wrappers != _wrappers) {
		if (generation == std::numeric_limits<qint32>::max()) {
			return false;
		}
		++generation;
	}
	const auto element = elementId();
	const auto version = _explicitProtection ? kExplicitProtectionVersion :
		kVersion;
	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(reinterpret_cast<const char*>(&version), sizeof(version));
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	const auto count = qint32(wrappers.size());
	out.append(reinterpret_cast<const char*>(&count), sizeof(count));
	out.append(
		reinterpret_cast<const char*>(&generation),
		sizeof(generation));
	for (const auto &wrapper : wrappers) {
		out.append(
			reinterpret_cast<const char*>(&wrapper.type),
			sizeof(wrapper.type));
		out.append(wrapper.salt);
		out.append(wrapper.iv);
		out.append(wrapper.sealed);
		out.append(wrapper.tag);
	}
	auto sealKey = FileSealKey(_key, element);
	out.append(HmacSha256(sealKey, out));
	SecretChats::WipeAndClear(sealKey);
	const auto anchorPath = GenerationAnchorName(_basePath);
	const auto previousAnchor = ReadMasterBytes(anchorPath);
	const auto mainPath = MasterFileName(_basePath, false);
	const auto mirrorPath = MasterFileName(_basePath, true);
	const auto previousMirror = ReadMasterBytes(mirrorPath);
	const auto previousMain = ReadMasterBytes(mainPath);
	const auto initial = previousMain.isEmpty() && previousMirror.isEmpty();
	const auto anchor = [&] {
		return WriteGenerationAnchor(_key, element, anchorPath, generation);
	};
	if (initial && !anchor()) {
		return false;
	}
	const auto mirrorWritten = WriteMasterFile(mirrorPath, out);
	const auto verified = mirrorWritten
		&& (!_explicitProtection || ReadMasterBytes(mirrorPath) == out);
	const auto ready = verified && (initial || anchor());
	if (!ready || !WriteMasterFile(mainPath, out)) {
		if (ready && ReadMasterBytes(mainPath) == out) {
			RestoreMasterFile(mainPath, previousMain);
		}
		if (!initial && verified) {
			RestoreMasterFile(anchorPath, previousAnchor);
		}
		if (mirrorWritten || ReadMasterBytes(mirrorPath) == out) {
			RestoreMasterFile(mirrorPath, previousMirror);
		}
		if (initial
			&& !QFile::exists(mirrorPath)
			&& !QFile::exists(mainPath)) {
			RestoreMasterFile(anchorPath, previousAnchor);
		}
		return false;
	}
	_generation = generation;
	_wrappers = wrappers;
	return true;
}

bool SecretChatMasterKey::loadOrCreate(
		const QByteArray &passcodeSecret,
		bool allowUnwritten,
		bool dropPasscodeWrappers,
		const QByteArray &localSecret,
		PasscodeFallback fallback) {
	const auto element = elementId();
	const auto mainPath = MasterFileName(_basePath, false);
	const auto mirrorPath = MasterFileName(_basePath, true);
	auto missing = false;
	auto parsed = ReadMasterFile(mainPath, missing);
	auto missingMirror = false;
	auto mirror = ReadMasterFile(mirrorPath, missingMirror);
	if (!missing && !parsed && (missingMirror || !mirror)) {
		LOG(
			("SecretChats Error: master key file is damaged, "
				"secret chats "
			"are locked."));
		return false;
	} else if (missing && missingMirror) {
		if (_requireExisting) {
			return false;
		} else if (!localSecret.isEmpty()
			&& (!_keystore || _keystore->allowsLocalKey())) {
			_key = RandomBytes(kKeySize);
			_explicitProtection = true;
			const auto wrapper = sealWrapper(kWrapLocalKey, localSecret);
			if (!writeWrappers({ wrapper })) {
				wipeSecrets();
				return false;
			}
			_mode = SecretChatMasterMode::LocalKey;
			return true;
		}
		auto osSecret = std::optional<QByteArray>();
		const auto wipeOsSecret = gsl::finally([&] {
			if (osSecret) {
				SecretChats::WipeAndClear(*osSecret);
			}
		});
		if (_osKeystore) {
			osSecret = _keystore->loadOrCreate(element, false);
			if (osSecret) {
				if (!CreationWasInterrupted(_basePath, element, *osSecret)) {
					LOG(
						("SecretChats Error: the "
							"master key file is "
							"gone "
						"while its OS keystore "
						"element remains, secret "
						"chats are locked."));
					return false;
				}
			} else {
				auto markerFailed = false;
				const auto prepare = [&](const QByteArray &secret) {
					markerFailed = !WriteCreationMarker(
						_basePath,
						element,
						secret);
					return !markerFailed;
				};
				osSecret = _keystore->loadOrCreate(element, true, prepare);
				if (markerFailed) {
					return false;
				}
			}
		}
		if ((!osSecret || osSecret->isEmpty())
			&& (passcodeSecret.isEmpty()
				|| (_osKeystore && fallback == PasscodeFallback::Deny))) {
			LOG(("SecretChats Error: no usable protection for "
				"the new master key."));
			return false;
		}
		SecretChats::WipeAndClear(_key);
		_key = RandomBytes(kKeySize);
		auto wrappers = std::vector<Wrapper>();
		if (osSecret && !osSecret->isEmpty()) {
			wrappers.push_back(
				sealWrapper(
				kWrapOsKeystore,
				*osSecret));
		}
		if (!passcodeSecret.isEmpty()) {
			wrappers.push_back(
				sealWrapper(
				kWrapPasscode,
				passcodeSecret));
		}
		if (!writeWrappers(wrappers)) {
			return false;
		}
		if (_osKeystore
			&& osSecret
			&& !RemoveCreationMarker(_basePath)) {
			LOG(
				("SecretChats Error: could not remove "
					"the master key creation marker, "
					"secret chats are locked."));
			return false;
		}
		_osSecret = osSecret.value_or(QByteArray());
		_passcodeSecret = passcodeSecret;
		_wrappers = std::move(wrappers);
		_mode = (!_osSecret.isEmpty())
			? SecretChatMasterMode::OsKeystore
			: SecretChatMasterMode::Passcode;
		return true;
	}


	const auto legacy = parsed && (parsed->version == kLegacyVersion);

	auto osSecret = std::optional<QByteArray>();
	const auto wipeOsSecret = gsl::finally([&] {
		if (osSecret) {
			SecretChats::WipeAndClear(*osSecret);
		}
	});
	auto anyOsWrapper = false;
	auto anyPasscodeWrapper = false;
	const RawMaster *const states[] = {
		parsed ? &*parsed : nullptr,
		mirror ? &*mirror : nullptr,
	};
	for (const auto *state : states) {
		if (!state) {
			continue;
		}
		for (const auto &raw : state->wrappers) {
			if (raw.type == kWrapOsKeystore) {
				anyOsWrapper = true;
			} else if (raw.type == kWrapPasscode) {
				anyPasscodeWrapper = true;
			}
		}
	}
	if (anyOsWrapper && _osKeystore) {
		osSecret = _keystore->loadOrCreate(element, false);
		if (!osSecret || osSecret->isEmpty()) {
			LOG(
				("SecretChats Error: OS keystore failed at "
					"unlock, secret "
				"chats may be locked."));
			osSecret = std::nullopt;
		}
	}

	const auto openState
		= [&](const RawMaster &state)
			-> std::optional<QByteArray> {
		for (const auto &raw : state.wrappers) {
			auto secret = QByteArray();
			if (raw.type == kWrapLocalKey && !localSecret.isEmpty()) {
				secret = localSecret;
			} else if (raw.type == kWrapOsKeystore && osSecret) {
				secret = *osSecret;
			} else if (raw.type == kWrapPasscode
				&& !passcodeSecret.isEmpty()) {
				secret = passcodeSecret;
			} else {
				continue;
			}
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			auto valid = false;
			if (state.version == kLegacyVersion) {
				auto legacyMac = macKey(
					kWrapOsKeystore,
					secret,
					wrapper.salt);
				valid = EqualBytes(
					wrapper.tag,
					HmacSha256(
						legacyMac,
						LegacyWrapperMacData(
							state.element,
							raw)));
				SecretChats::WipeAndClear(legacyMac);
			} else {
				valid = opensWrapper(wrapper, secret);
			}
			if (!valid) {
				continue;
			}
			auto wrap = wrapKey(raw.type, secret, wrapper.salt);
			auto ctr = CtrState(
				ConstSpan(
				wrap),
				ConstSpan(
				wrapper.iv));
			const auto wipeCtr = gsl::finally([&] {
				OPENSSL_cleanse(&ctr, sizeof(ctr)); });
			SecretChats::WipeAndClear(wrap);
			auto key = wrapper.sealed;
			ctr.decrypt(bytes::make_detached_span(key), 0);
			if (key.size() != kKeySize) {
				SecretChats::WipeAndClear(key);
				continue;
			}
			if (state.version != kLegacyVersion
				&& !OpensFileSeal(state, key, element)) {
				SecretChats::WipeAndClear(key);
				LOG(
					("SecretChats Error: master key file "
						"fails its file "
					"seal, secret chats are locked."));
				return std::nullopt;
			}
			return key;
		}
		return std::nullopt;
	};
	auto mainKey = parsed ? openState(*parsed) : std::nullopt;
	auto mirrorKey = mirror ? openState(*mirror) : std::nullopt;
	const auto wipeKeys = gsl::finally([&] {
		if (mainKey) {
			SecretChats::WipeAndClear(*mainKey);
		}
		if (mirrorKey) {
			SecretChats::WipeAndClear(*mirrorKey);
		}
	});

	auto fromMirror = false;
	auto healMain = false;
	auto healMirror = false;
	if (mainKey
		&& mirrorKey
		&& mirror->generation > parsed->generation) {
		LOG(
			("SecretChats Warning: the master key file was "
				"rolled back, "
			"restoring its newer sealed mirror."));
		fromMirror = healMain = true;
	} else if (mainKey) {
		if (mirror && mirror->generation > parsed->generation) {
			if (OpensFileSeal(*mirror, *mainKey, element)) {
				LOG(
					("SecretChats Error: a newer "
						"generation of the master "
					"key file needs another secret, "
					"secret chats are "
					"locked."));
			} else {
				LOG(
					("SecretChats Error: a newer "
						"generation of the master "
					"key file fails its seal, secret "
					"chats are locked."));
			}
			return false;
		} else if (!legacy && (missingMirror || !mirror)) {
			LOG(
				("SecretChats Error: the sealed mirror of "
					"the master key "
				"file is missing or damaged, secret chats "
				"are locked."));
			return false;
		}
		healMirror
			= mirror
			&& (!mirrorKey
				|| mirror->generation < parsed->generation);
	} else if (mirrorKey) {
		if (parsed && parsed->generation > mirror->generation
			&& OpensFileSeal(*parsed, *mirrorKey, element)) {
			return false;
		}
		LOG(
			("SecretChats Warning: the master key file was %1, "
				"restoring "
			"it from its sealed mirror."
			).arg(missing ? u"lost"_q : u"damaged"_q));
		fromMirror = healMain = true;
	} else if (!_requireExisting
		&& anyOsWrapper
		&& !anyPasscodeWrapper
		&& _osKeystore
		&& _keystore->confirmsAbsent(element)) {
		LOG(("SecretChats Warning: the OS keystore element of the "
			"master "
			"key is gone, recreating the master key."));
		if (!RemoveSecretChatMasterFiles(_basePath)) {
			LOG(("SecretChats Error: could not drop the orphaned "
				"master key "
				"file, secret chats are locked."));
			return false;
		}
		return loadOrCreate(
			passcodeSecret,
			allowUnwritten,
			dropPasscodeWrappers,
			{},
			fallback);
	} else {
		LOG(
			("SecretChats Error: master key file failed its seal "
				"(wrong "
			"machine or damaged), secret chats are locked."));
		return false;
	}
	if (healMain) {
		const auto bytes = ReadMasterBytes(mirrorPath);
		if (bytes.isEmpty() || !WriteMasterFile(mainPath, bytes)) {
			LOG(
				("SecretChats Error: could not restore the "
					"master key "
				"file from its mirror, secret chats are "
				"locked."));
			return false;
		}
	}
	if (healMirror) {
		const auto bytes = ReadMasterBytes(mainPath);
		if (bytes.isEmpty() || !WriteMasterFile(mirrorPath, bytes)) {
			if (mirror && !mirrorKey) {
				LOG(
					("SecretChats Error: could not "
						"restore the sealed "
					"mirror of the master key file, "
					"secret chats are "
					"locked."));
				return false;
			}
			LOG(
				("SecretChats Warning: could not refresh the "
					"sealed "
				"mirror of the master key file, it stays "
				"stale."));
		}
	}
	if (fromMirror) {
		parsed = std::move(mirror);
	}
	SecretChats::WipeAndClear(_key);
	_key = fromMirror ? *mirrorKey : *mainKey;
	_generation = parsed->generation;
	_explicitProtection = (parsed->version == kExplicitProtectionVersion);
	const auto anchorPath = GenerationAnchorName(_basePath);
	auto anchoredGeneration = qint32();
	const auto anchored = AnchoredGeneration(
		_key,
		element,
		anchorPath,
		anchoredGeneration);
	const auto migrating = parsed->version == kLegacyVersion
		&& !QFile::exists(anchorPath);
	if ((!anchored && !migrating) || anchoredGeneration > _generation) {
		LOG(("SecretChats Error: the master key file "
			"generation was rolled back, secret chats "
			"are locked."));
		SecretChats::WipeAndClear(_key);
		return false;
	}
	if ((anchoredGeneration != _generation)
		&& !WriteGenerationAnchor(_key, element, anchorPath, _generation)) {
		LOG(("SecretChats Error: could not write the "
			"master key generation anchor, secret "
			"chats are locked."));
		SecretChats::WipeAndClear(_key);
		return false;
	}

	if (parsed->wrappers.front().type == kWrapLocalKey) {
		const auto &raw = parsed->wrappers.front();
		_wrappers = { Wrapper{
			.type = raw.type,
			.salt = raw.salt,
			.iv = raw.iv,
			.sealed = raw.sealed,
			.tag = raw.tag,
		} };
		_mode = SecretChatMasterMode::LocalKey;
		return true;
	}
	auto target = std::vector<Wrapper>();
	auto activeOs = false;
	auto keepPasscode = false;
	for (const auto &raw : parsed->wrappers) {
		if (raw.type != kWrapOsKeystore) {
			continue;
		}
		if (parsed->version == kLegacyVersion) {
			if (osSecret && !osSecret->isEmpty()) {
				target.push_back(
					sealWrapper(
					kWrapOsKeystore,
					*osSecret));
				activeOs = true;
			}
		} else {
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			if (osSecret
				&& !osSecret->isEmpty()
				&& opensWrapper(wrapper, *osSecret)) {
				activeOs = true;
			}
			target.push_back(std::move(wrapper));
		}
		break;
	}
	if (!passcodeSecret.isEmpty() && (!_explicitProtection
		|| parsed->wrappers.front().type == kWrapPasscode)) {
		for (const auto &raw : parsed->wrappers) {
			if (raw.type != kWrapPasscode) {
				continue;
			}
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			if (opensWrapper(wrapper, passcodeSecret)) {
				target.push_back(std::move(wrapper));
				keepPasscode = true;
				break;
			}
		}
		if (!keepPasscode) {
			target.push_back(
				sealWrapper(
				kWrapPasscode,
				passcodeSecret));
			keepPasscode = true;
		}
	} else if (!dropPasscodeWrappers) {
		for (const auto &raw : parsed->wrappers) {
			if (raw.type != kWrapPasscode) {
				continue;
			}
			target.push_back(
				Wrapper{
					.type = raw.type,
					.salt = raw.salt,
					.iv = raw.iv,
					.sealed = raw.sealed,
					.tag = raw.tag,
				});
		}
	}
	if (!activeOs && !keepPasscode) {
		LOG(("SecretChats Error: no strong wrapper is available for "
			"the master key, secret chats are locked."));
		return false;
	}

	auto rewrite = (parsed->version == kLegacyVersion)
		|| (target.size() != parsed->wrappers.size());
	if (!rewrite) {
		for (const auto &wrapper : target) {
			const auto found
				= ranges::any_of(
				parsed->wrappers,
				[&](const RawWrapper &raw) {
					return (raw.type == wrapper.type)
						&& (raw.salt == wrapper.salt)
						&& (raw.iv == wrapper.iv)
						&& (raw.sealed
							== wrapper.sealed)
						&& (raw.tag == wrapper.tag);
				});
			if (!found) {
				rewrite = true;
				break;
			}
		}
	}
	if (rewrite && !writeWrappers(target)) {
		if (!allowUnwritten) {
			return false;
		}
		LOG(
			("SecretChats Warning: master key opened, but its "
				"wrapper "
			"cleanup could not be written; it will be retried."));
	}
	_osSecret = osSecret.value_or(QByteArray());
	_passcodeSecret = passcodeSecret;
	_wrappers = std::move(target);
	_mode = activeOs
		? SecretChatMasterMode::OsKeystore
		: SecretChatMasterMode::Passcode;
	if (!RemoveCreationMarker(_basePath)) {
		LOG(
			("SecretChats Warning: could not remove "
				"the master key creation marker."));
	}
	return true;
}

bool SecretChatMasterKey::addPasscodeWrapper(
		const QByteArray &passcodeSecret,
		bool &added) {
	added = false;
	if (_mode == SecretChatMasterMode::Locked
		|| _key.isEmpty()
		|| passcodeSecret.isEmpty()) {
		return false;
	}
	if (_explicitProtection && _mode != SecretChatMasterMode::Passcode) {
		return true;
	}
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapPasscode
			&& opensWrapper(wrapper, passcodeSecret)) {
			return true;
		}
	}
	auto newest = qint32(0);
	auto found = false;
	for (const auto mirror : { false, true }) {
		auto missing = false;
		const auto parsed = ReadMasterFile(
			MasterFileName(_basePath, mirror),
			missing);
		if (parsed) {
			if (parsed->generation > newest) {
				newest = parsed->generation;
			}
			found = true;
		}
	}
	if (!found) {
		return false;
	}
	const auto cacheIsCurrent = (newest == _generation);
	const auto previous = _generation;
	if (newest > _generation) {
		_generation = newest;
	}
	auto candidate = std::vector<Wrapper>();
	auto keptOs = false;
	auto keptCurrent = false;
	for (auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapOsKeystore) {
			if (!keptOs) {
				candidate.push_back(wrapper);
				keptOs = true;
			}
		} else if (wrapper.type == kWrapPasscode) {
			if (cacheIsCurrent
				&& !keptCurrent
				&& !_passcodeSecret.isEmpty()
				&& opensWrapper(wrapper, _passcodeSecret)) {
				candidate.push_back(wrapper);
				keptCurrent = true;
			}
		}
	}
	candidate.push_back(sealWrapper(kWrapPasscode, passcodeSecret));
	if (candidate.size() > kMaxWrappers
		|| !writeWrappers(candidate)) {
		_generation = previous;
		return false;
	}
	_wrappers = std::move(candidate);
	added = true;
	return true;
}

std::optional<SecretChatMasterMode> SecretChatMasterKey::SelectedProtection(
		const QString &basePath) {
	auto missing = false;
	const auto parsed = ReadNewestMasterFile(basePath, missing);
	if (!parsed || parsed->version != kExplicitProtectionVersion) {
		return std::nullopt;
	}
	if (parsed->wrappers.front().type == kWrapLocalKey) {
		return SecretChatMasterMode::LocalKey;
	}
	return (parsed->wrappers.front().type == kWrapPasscode)
		? SecretChatMasterMode::Passcode
		: SecretChatMasterMode::OsKeystore;
}

bool SecretChatMasterKey::chooseProtection(
		SecretChatMasterMode mode,
		const QByteArray &passcode) {
	if (_key.isEmpty()
		|| mode == SecretChatMasterMode::Locked
		|| mode == SecretChatMasterMode::LocalKey) {
		return false;
	}
	const auto os = (mode == SecretChatMasterMode::OsKeystore);
	const auto element = elementId();
	auto secret = os
		? (_keystore ? _keystore->loadOrCreate(element, true) : std::nullopt)
		: std::make_optional(passcode);
	const auto wipe = gsl::finally([&] {
		if (secret) {
			SecretChats::WipeAndClear(*secret);
		}
	});
	if (!secret || secret->isEmpty()) {
		return false;
	}
	const auto type = os ? kWrapOsKeystore : kWrapPasscode;
	const auto wrapper = sealWrapper(type, *secret);
	auto reopened = os ? _keystore->loadOrCreate(element, false) : secret;
	if (!reopened || !opensWrapper(wrapper, *reopened)) {
		if (reopened) {
			SecretChats::WipeAndClear(*reopened);
		}
		return false;
	}
	auto derived = wrapKey(type, *reopened, wrapper.salt);
	SecretChats::WipeAndClear(*reopened);
	auto plain = wrapper.sealed;
	auto ctr = CtrState(ConstSpan(derived), ConstSpan(wrapper.iv));
	const auto wipeCtr = gsl::finally([&] {
		OPENSSL_cleanse(&ctr, sizeof(ctr)); });
	SecretChats::WipeAndClear(derived);
	ctr.decrypt(bytes::make_detached_span(plain), 0);
	const auto verified = EqualBytes(plain, _key);
	SecretChats::WipeAndClear(plain);
	if (!verified) {
		return false;
	}
	const auto main = MasterFileName(_basePath, false);
	const auto mirror = MasterFileName(_basePath, true);
	const auto original = ReadMasterBytes(main);
	if (original.isEmpty() || original != ReadMasterBytes(mirror)) {
		return false;
	}
	auto missing = false;
	const auto current = ReadMasterFile(main, missing);
	if (!current || current->generation != _generation
		|| !OpensFileSeal(*current, _key, element)) {
		return false;
	}
	const auto previous = _explicitProtection;
	const auto generation = _generation;
	_explicitProtection = true;
	if (!writeWrappers({ wrapper })) {
		_explicitProtection = previous;
		_generation = generation;
		return false;
	}
	_mode = mode;
	SecretChats::WipeAndClear(_osSecret);
	SecretChats::WipeAndClear(_passcodeSecret);
	(os ? _osSecret : _passcodeSecret) = *secret;
	return true;
}

bool SecretChatMasterKey::addOsKeystoreWrapper() {
	if (_mode == SecretChatMasterMode::Locked || _key.isEmpty()) {
		return false;
	}
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapOsKeystore
			&& !_osSecret.isEmpty()
			&& opensWrapper(wrapper, _osSecret)) {
			return true;
		}
	}
	if (_explicitProtection || !_osKeystore || !_keystore) {
		return false;
	}
	const auto element = elementId();
	auto secret = _keystore->loadOrCreate(element, true);
	const auto wipeSecret = gsl::finally([&] {
		if (secret) {
			SecretChats::WipeAndClear(*secret);
		}
	});
	if (!secret || secret->isEmpty()) {
		LOG(
			("SecretChats Error: could not create the OS "
				"keystore wrapper."));
		return false;
	}
	auto candidate = std::vector<Wrapper>();
	auto keptCurrent = false;
	for (auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapPasscode
			&& !keptCurrent
			&& !_passcodeSecret.isEmpty()
			&& opensWrapper(wrapper, _passcodeSecret)) {
			candidate.push_back(wrapper);
			keptCurrent = true;
		}
	}
	candidate.push_back(sealWrapper(kWrapOsKeystore, *secret));
	if (candidate.size() > kMaxWrappers
		|| !writeWrappers(candidate)) {
		return false;
	}
	_osSecret = *secret;
	_wrappers = std::move(candidate);
	_mode = SecretChatMasterMode::OsKeystore;
	return true;
}

bool SecretChatMasterKey::dropOsKeystoreWrapper() {
	if (_explicitProtection) {
		return false;
	}
	if (_mode == SecretChatMasterMode::Locked || _key.isEmpty()) {
		return false;
	}
	auto candidate = std::vector<Wrapper>();
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type != kWrapOsKeystore) {
			candidate.push_back(wrapper);
		}
	}
	if (candidate.empty() || !writeWrappers(candidate)) {
		return false;
	}
	SecretChats::WipeAndClear(_osSecret);
	_mode = SecretChatMasterMode::Passcode;
	return true;
}

bool SecretChatMasterKey::dropPasscodeWrapper(
		const QByteArray &passcodeSecret) {
	if (_mode == SecretChatMasterMode::Locked
		|| _key.isEmpty()
		|| passcodeSecret.isEmpty()) {
		return false;
	}
	auto candidate = std::vector<Wrapper>();
	auto hasOs = false;
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapPasscode
			&& opensWrapper(wrapper, passcodeSecret)) {
			continue;
		}
		if (wrapper.type == kWrapOsKeystore) {
			hasOs = true;
		}
		candidate.push_back(wrapper);
	}
	if (candidate.size() == _wrappers.size()) {
		return true;
	} else if (candidate.empty()) {
		return false;
	} else if (_explicitProtection
		&& candidate.front().type != _wrappers.front().type) {
		return false;
	} else if (!writeWrappers(candidate)) {
		return false;
	}
	_wrappers = std::move(candidate);
	_mode = hasOs
		? SecretChatMasterMode::OsKeystore
		: SecretChatMasterMode::Passcode;
	return true;
}

std::vector<qint32> SecretChatMasterKey::WrapperTypes(
		const QString &basePath) {
	auto missing = false;
	const auto parsed = ReadMasterFile(
		MasterFileName(basePath, false),
		missing);
	if (!parsed) {
		return {};
	}
	auto result = std::vector<qint32>();
	result.reserve(parsed->wrappers.size());
	for (const auto &wrapper : parsed->wrappers) {
		result.push_back(wrapper.type);
	}
	return result;
}

bool SecretChatMasterKey::FileHasPasscodeWrapper(const QString &basePath) {
	for (const auto mirror : { false, true }) {
		auto missing = false;
		const auto parsed = ReadMasterFile(
			MasterFileName(basePath, mirror),
			missing);
		if (!parsed) {
			if (!missing) {
				return true;
			}
			continue;
		}
		if (ranges::any_of(
				parsed->wrappers,
				[](const RawWrapper &wrapper) {
					return wrapper.type == kWrapPasscode;
				})) {
			return true;
		}
	}
	return false;
}

bool SecretChatMasterKey::FileRequiresPasscode(
		const QString &basePath,
		std::unique_ptr<SecretChatKeystore> keystore) {
	auto missing = false;
	const auto parsed = ReadNewestMasterFile(basePath, missing);
	if (!parsed) {
		return !missing;
	}
	auto hasPasscode = false;
	auto osWrappers = std::vector<Wrapper>();
	for (const auto &raw : parsed->wrappers) {
		if (raw.type == kWrapPasscode) {
			hasPasscode = true;
		} else if (raw.type == kWrapOsKeystore) {
			osWrappers.push_back(
				Wrapper{
					.type = raw.type,
					.salt = raw.salt,
					.iv = raw.iv,
					.sealed = raw.sealed,
					.tag = raw.tag,
				});
		}
	}
	if (osWrappers.empty()) {
		return hasPasscode;
	} else if (!keystore) {
		return true;
	}
	auto osSecret = keystore->loadOrCreate(
		SecretChatKeystoreElement(basePath),
		false);
	if (!osSecret || osSecret->isEmpty()) {
		return true;
	}
	const auto probe = SecretChatMasterKey(
		basePath,
		std::move(keystore),
		true);
	const auto opens = ranges::any_of(
		osWrappers,
		[&](const Wrapper &wrapper) {
			return probe.opensWrapper(wrapper, *osSecret);
		});
	SecretChats::WipeAndClear(*osSecret);
	return !opens;
}

} // namespace Storage::details

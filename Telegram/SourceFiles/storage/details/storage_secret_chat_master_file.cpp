/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_master_file.h"

#include "QtCore/QFile"
#include "QtCore/QTemporaryFile"
#include "base/bytes.h"
#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "storage/details/storage_secret_chat_file.h"

namespace Storage::details::SecretChatMasterFile {

namespace {

[[nodiscard]] qint32 ReadInt(const QByteArray &data, int offset) {
	auto result = qint32();
	memcpy(&result, data.constData() + offset, sizeof(result));
	return result;
}

[[nodiscard]] std::optional<RawMaster> ParseMasterFile(
		const QByteArray &data) {
	if (data.size() < 8 || memcmp(data.constData(), kMagic, 4) != 0) {
		return std::nullopt;
	}
	auto result = RawMaster();
	result.version = ReadInt(data, 4);
	if (result.version == kLegacyVersion) {
		if (data.size() < 16) {
			return std::nullopt;
		}
		auto wrapper = RawWrapper();
		wrapper.type = ReadInt(data, 8);
		const auto elementSize = ReadInt(data, 12);
		if (elementSize <= 0
			|| elementSize > 4096
			|| data.size() != 16
				+ elementSize
				+ kWrapperPayloadSize) {
			return std::nullopt;
		}
		auto offset = 16;
		result.element = data.mid(offset, elementSize);
		offset += elementSize;
		wrapper.salt = data.mid(offset, kSaltSize);
		offset += kSaltSize;
		wrapper.iv = data.mid(offset, kIvSize);
		offset += kIvSize;
		wrapper.sealed = data.mid(offset, kKeySize);
		offset += kKeySize;
		wrapper.tag = data.mid(offset, kTagSize);
		offset += kTagSize;
		if (offset != data.size()
			|| wrapper.type != kWrapOsKeystore) {
			return std::nullopt;
		}
		result.wrappers.push_back(std::move(wrapper));
		return result;
	} else if (result.version != kVersion && result.version !=
		kExplicitProtectionVersion) {
		return std::nullopt;
	}
	if (data.size() < 12) {
		return std::nullopt;
	}
	const auto elementSize = ReadInt(data, 8);
	if (elementSize <= 0
		|| elementSize > 4096
		|| data.size() < 12 + elementSize + 2 * sizeof(qint32)) {
		return std::nullopt;
	}
	auto offset = 12;
	result.element = data.mid(offset, elementSize);
	offset += elementSize;
	const auto count = ReadInt(data, offset);
	offset += sizeof(qint32);
	if (count <= 0
		|| count > kMaxWrappers
		|| data.size() != offset
			+ sizeof(qint32)
			+ count * kWrapperSize
			+ kTagSize) {
		return std::nullopt;
	}
	result.generation = ReadInt(data, offset);
	if (result.generation <= 0) {
		return std::nullopt;
	}
	offset += sizeof(qint32);
	result.wrappers.reserve(count);
	for (auto i = 0; i != count; ++i) {
		auto wrapper = RawWrapper();
		wrapper.type = ReadInt(data, offset);
		offset += sizeof(qint32);
		if (wrapper.type != kWrapOsKeystore
			&& wrapper.type != kWrapPasscode
			&& !(wrapper.type == kWrapLocalKey
				&& count == 1
				&& result.version == kExplicitProtectionVersion)) {
			return std::nullopt;
		}
		wrapper.salt = data.mid(offset, kSaltSize);
		offset += kSaltSize;
		wrapper.iv = data.mid(offset, kIvSize);
		offset += kIvSize;
		wrapper.sealed = data.mid(offset, kKeySize);
		offset += kKeySize;
		wrapper.tag = data.mid(offset, kTagSize);
		offset += kTagSize;
		result.wrappers.push_back(std::move(wrapper));
	}
	if (result.version == kExplicitProtectionVersion) {
		for (const auto &wrapper : result.wrappers) {
			if (wrapper.type != result.wrappers.front().type) {
				return std::nullopt;
			}
		}
	}
	result.macData = data.left(offset);
	result.seal = data.mid(offset, kTagSize);
	return result;
}

[[nodiscard]] QByteArray ReadBounded(QFile &file) {
	auto data = QByteArray();
	while (data.size() != kMaxMasterFileSize + 1) {
		const auto remaining = kMaxMasterFileSize + 1 - data.size();
		const auto chunkSize = (remaining > 65536)
			? qint64(65536)
			: remaining;
		const auto chunk = file.read(chunkSize);
		if (chunk.isEmpty()) {
			if (file.error() != QFileDevice::NoError) {
				return QByteArray();
			}
			break;
		}
		data += chunk;
	}
	return data;
}

} // namespace

[[nodiscard]] QByteArray ReadMasterBytes(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return QByteArray();
	}
	const auto data = ReadBounded(file);
	file.close();
	return (data.isEmpty() || data.size() > kMaxMasterFileSize)
		? QByteArray()
		: data;
}

[[nodiscard]] std::optional<RawMaster> ReadMasterFile(
		const QString &path,
		bool &missing) {
	auto file = QFile(path);
	missing = !file.exists();
	if (missing) {
		return std::nullopt;
	}
	if (!file.open(QIODevice::ReadOnly)) {
		LOG(("SecretChats Error: could not read the master key "
			"file."));
		return std::nullopt;
	}
	const auto data = ReadBounded(file);
	file.close();
	if (data.isEmpty() || data.size() > kMaxMasterFileSize) {
		LOG(("SecretChats Error: master key file has a bad size."));
		return std::nullopt;
	}
	return ParseMasterFile(data);
}

[[nodiscard]] QString MasterFileName(const QString &basePath, bool mirror) {
	return basePath + (mirror ? u"scmkb"_q : u"scmk"_q);
}

[[nodiscard]] QString TempFileName(const QString &target) {
	return target + u"t"_q;
}

[[nodiscard]] std::optional<RawMaster> ReadNewestMasterFile(
		const QString &basePath,
		bool &missing) {
	auto missingMain = false;
	auto parsedMain = ReadMasterFile(
		MasterFileName(basePath, false),
		missingMain);
	auto missingMirror = false;
	auto parsedMirror = ReadMasterFile(
		MasterFileName(basePath, true),
		missingMirror);
	missing = missingMain && missingMirror;
	if (parsedMain
		&& (!parsedMirror
			|| parsedMirror->generation
				<= parsedMain->generation)) {
		return parsedMain;
	}
	return parsedMirror;
}

[[nodiscard]] bool WriteMasterFile(
		const QString &target,
		const QByteArray &data) {
	auto file = QTemporaryFile(TempFileName(target) + u"XXXXXX"_q);
	file.setAutoRemove(false);
	if (!file.open()) {
		LOG(("SecretChats Error: could not open the master "
			"key file."));
		return false;
	}
	const auto temp = file.fileName();
	const auto written = (file.write(data) == data.size())
		&& SyncOpenFileToDisk(file);
	file.close();
	if (!written || file.error() != QFileDevice::NoError) {
		QFile::remove(temp);
		LOG(("SecretChats Error: could not write the master "
			"key file."));
		return false;
	}
	if (!ReplaceFileAtomic(temp, target)) {
		QFile::remove(temp);
		LOG(("SecretChats Error: could not swap the master key "
			"file."));
		return false;
	}
	if (!SyncDirectoryToDisk(target)) {
		LOG(("SecretChats Error: could not sync the directory of "
			"the master key file."));
		return false;
	}
	return true;
}

[[nodiscard]] QString CreationMarkerName(const QString &basePath) {
	return basePath + u"scmkc"_q;
}

[[nodiscard]] QByteArray CreationMarker(
		const QByteArray &element,
		const QByteArray &secret) {
	const auto data = QByteArray("tprivate scmk creating ") + element;
	const auto mac = openssl::HmacSha256(
		bytes::const_span(
			reinterpret_cast<const bytes::type*>(secret.constData()),
			secret.size()),
		bytes::const_span(
			reinterpret_cast<const bytes::type*>(data.constData()),
			data.size()));
	auto marker = data;
	marker.append(reinterpret_cast<const char*>(mac.data()), mac.size());
	return marker;
}

[[nodiscard]] bool WriteCreationMarker(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret) {
	if (secret.isEmpty()) {
		return false;
	}
	return WriteMasterFile(
		CreationMarkerName(basePath),
		CreationMarker(element, secret));
}

[[nodiscard]] bool CreationWasInterrupted(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret) {
	if (secret.isEmpty()) {
		return false;
	}
	return EqualBytes(
		ReadMasterBytes(CreationMarkerName(basePath)),
		CreationMarker(element, secret));
}

[[nodiscard]] bool RemoveCreationMarker(const QString &basePath) {
	const auto name = CreationMarkerName(basePath);
	for (const auto &path : { name, TempFileName(name) }) {
		if (QFile::exists(path) && !QFile::remove(path)) {
			return false;
		}
	}
	return true;
}
} // namespace Storage::details::SecretChatMasterFile

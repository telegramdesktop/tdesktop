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

QByteArray ReadMasterBytes(const QString &path, bool *readError) {
	constexpr auto kMaxSize = 1024;
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		if (readError) {
			*readError = file.exists()
				|| file.error() == QFileDevice::PermissionsError;
		}
		return {};
	}
	const auto data = file.read(kMaxSize + 1);
	if (readError) {
		*readError = (file.error() != QFileDevice::NoError);
	}
	return (file.error() == QFileDevice::NoError && data.size() <= kMaxSize)
		? data
		: QByteArray();
}

[[nodiscard]] QString MasterFileName(const QString &basePath, bool mirror) {
	return basePath + (mirror ? u"scmkb"_q : u"scmk"_q);
}

[[nodiscard]] QString TempFileName(const QString &target) {
	return target + u"t"_q;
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

constexpr char kCreationMarkerPrefix[] = "tprivate scmk creating ";
constexpr auto kCreationMarkerMacSize = 32;

[[nodiscard]] QByteArray CreationMarker(
		const QByteArray &element,
		const QByteArray &secret) {
	const auto data = QByteArray(kCreationMarkerPrefix) + element;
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

QByteArray ReadCreationMarkerElement(const QString &basePath) {
	const auto data = ReadMasterBytes(CreationMarkerName(basePath));
	constexpr auto kPrefixSize = int(sizeof(kCreationMarkerPrefix)) - 1;
	if (data.size() <= kPrefixSize + kCreationMarkerMacSize
		|| !data.startsWith(kCreationMarkerPrefix)) {
		return {};
	}
	return data.mid(
		kPrefixSize,
		data.size() - kPrefixSize - kCreationMarkerMacSize);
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

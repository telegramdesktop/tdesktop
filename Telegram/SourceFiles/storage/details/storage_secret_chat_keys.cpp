/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keys.h"

#include "base/openssl_help.h"
#include "logs.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_encryption.h"

#include <QtCore/QBuffer>
#include <QtCore/QDataStream>
#include <QtCore/QFile>
#include <cstring>

namespace Storage::details {
namespace {

constexpr auto kMagic = "TSCK";
constexpr auto kVersion = qint32(1);
constexpr auto kKeySize = 32;
constexpr auto kMacSize = 32;
constexpr auto kIvSize = 16;
constexpr auto kHeaderSize = int64(4 + 4 + 8); // magic + version + chat id
constexpr auto kMaxKeyFileSize = int64(8) * 1024 * 1024;

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] QByteArray HmacSha256(
		const QByteArray &key,
		const QByteArray &data) {
	const auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

[[nodiscard]] QByteArray RandomBytes(int64 size) {
	auto random = bytes::vector(size);
	bytes::set_random(random);
	return QByteArray(
		reinterpret_cast<const char*>(random.data()),
		size);
}

constexpr auto kKeysPayloadVersion = qint32(1);
constexpr auto kKeysPayloadMagicSize = 4;

} // namespace

QByteArray FrameSecretChatKeysPayload(
		quint64 generation,
		const QByteArray &snapshot,
		quint64 mediaCache,
		const QByteArray &keys) {
	auto body = QByteArray();
	{
		auto buffer = QBuffer(&body);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< kKeysPayloadVersion
			<< quint64(generation)
			<< snapshot
			<< quint64(mediaCache)
			<< keys;
	}
	auto result = QByteArray("TSCF", kKeysPayloadMagicSize);
	result.append(body);
	return result;
}

bool ParseSecretChatKeysPayload(
		const QByteArray &data,
		SecretChatKeysPayload &result) {
	if (!data.startsWith(QByteArray("TSCF", kKeysPayloadMagicSize))) {
		// A payload written before the generation/snapshot framing.
		result.keys = data;
		return !data.isEmpty();
	} else if (data.size() <= kKeysPayloadMagicSize) {
		return false;
	}
	auto version = qint32();
	auto generation = quint64();
	auto snapshot = QByteArray();
	auto mediaCache = quint64();
	auto keys = QByteArray();
	const auto body = data.mid(kKeysPayloadMagicSize);
	auto stream = QDataStream(body);
	stream.setVersion(QDataStream::Qt_5_1);
	stream >> version >> generation >> snapshot >> mediaCache >> keys;
	if (stream.status() != QDataStream::Ok
		|| version != kKeysPayloadVersion
		|| keys.isEmpty()) {
		return false;
	}
	result.generation = generation;
	result.snapshot = std::move(snapshot);
	result.mediaCache = mediaCache;
	result.keys = std::move(keys);
	return true;
}

SecretChatKeysFile::SecretChatKeysFile(
	const QString &path,
	const SecretChatMasterKey &master,
	quint64 chatId)
: _path(path)
, _master(master)
, _chatId(chatId) {
}

QByteArray SecretChatKeysFile::encryptionKey() const {
	return _master.subkey(
		"chatstate:" + QByteArray::number(_chatId)
	).left(kKeySize);
}

QByteArray SecretChatKeysFile::macKey() const {
	return _master.subkey(
		"chatstate mac:" + QByteArray::number(_chatId)
	).left(kMacSize);
}

FileReadResult SecretChatKeysFile::read() const {
	auto file = QFile(_path);
	if (!file.exists()) {
		return FileReadResult{ .status = FileReadStatus::Missing };
	}
	if (!file.open(QIODevice::ReadOnly)) {
		LOG(("SecretChats Error: could not read the key file of chat "
			"%1."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Unreadable };
	}
	const auto data = file.readAll();
	const auto error = file.error();
	file.close();

	if (error != QFileDevice::NoError) {
		LOG(("SecretChats Error: the key file of chat %1 failed to "
			"read."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Unreadable };
	}
	if (data.size() > kMaxKeyFileSize) {
		LOG(("SecretChats Error: key file of chat %1 is too big."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	if (data.size() < kHeaderSize + kIvSize + kMacSize
		|| memcmp(data.constData(), kMagic, 4) != 0) {
		LOG(("SecretChats Error: key file of chat %1 is damaged."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	auto version = qint32();
	memcpy(&version, data.constData() + 4, sizeof(version));
	auto chatId = quint64();
	memcpy(&chatId, data.constData() + 8, sizeof(chatId));
	if (version != kVersion || chatId != _chatId) {
		LOG(("SecretChats Error: key file of chat %1 belongs to "
			"another "
			"chat or format (%2/%3)."
			).arg(
				qint64(_chatId)
			).arg(
				version
			).arg(qint64(chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	const auto sealedSize
		= data.size()
		- kHeaderSize
		- kIvSize
		- kMacSize;
	const auto tag = data.mid(data.size() - kMacSize, kMacSize);
	const auto body = data.left(data.size() - kMacSize);
	if (!EqualBytes(tag, HmacSha256(macKey(), body))) {
		LOG(("SecretChats Error: key file of chat %1 failed its seal."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	const auto block = qsizetype(CtrState::kBlockSize);
	if (sealedSize <= 0 || (sealedSize % block) != 0) {
		LOG(("SecretChats Error: key file of chat %1 has a bad size."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	const auto iv = data.mid(kHeaderSize, kIvSize);
	auto plain = data.mid(kHeaderSize + kIvSize, sealedSize);
	auto state = CtrState(ConstSpan(encryptionKey()), ConstSpan(iv));
	state.decrypt(bytes::make_detached_span(plain), 0);
	auto payloadSize = qint32();
	memcpy(&payloadSize, plain.constData(), sizeof(payloadSize));
	if (payloadSize < 0
		|| payloadSize > plain.size()
			- qsizetype(
			sizeof(payloadSize))) {
		LOG(("SecretChats Error: key file of chat %1 has a bad "
			"payload."
			).arg(qint64(_chatId)));
		return FileReadResult{ .status = FileReadStatus::Damaged };
	}
	return FileReadResult{
		.status = FileReadStatus::Ok,
		.data = plain.mid(sizeof(payloadSize), payloadSize),
	};
}

bool SecretChatKeysFile::write(const QByteArray &payload) {
	const auto temp = _path + 't';
	const auto iv = RandomBytes(kIvSize);
	const auto payloadSize = qint32(payload.size());
	auto plain = QByteArray();
	plain.reserve(
		sizeof(payloadSize)
			+ payload.size()
			+ int(
			CtrState::kBlockSize));
	plain.append(
		reinterpret_cast<const char*>(&payloadSize),
		sizeof(payloadSize));
	plain.append(payload);
	const auto padded = ((plain.size() + CtrState::kBlockSize - 1)
		/ CtrState::kBlockSize) * CtrState::kBlockSize;
	plain.append(padded - plain.size(), '\0');
	auto sealed = plain;
	auto state = CtrState(ConstSpan(encryptionKey()), ConstSpan(iv));
	state.encrypt(bytes::make_detached_span(sealed), 0);

	auto out = QByteArray();
	out.reserve(kHeaderSize + kIvSize + sealed.size() + kMacSize);
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(&kVersion),
		sizeof(kVersion));
	const auto chatId = quint64(_chatId);
	out.append(reinterpret_cast<const char*>(&chatId), sizeof(chatId));
	out.append(iv);
	out.append(sealed);
	out.append(HmacSha256(macKey(), out));
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			LOG(("SecretChats Error: could not open the key file "
				"of chat "
				"%1.").arg(qint64(_chatId)));
			return false;
		}
		const auto written = (file.write(out) == out.size())
			&& SyncOpenFileToDisk(file);
		file.close();
		if (!written || file.error() != QFileDevice::NoError) {
			QFile::remove(temp);
			LOG(("SecretChats Error: could not write the key "
				"file of chat "
				"%1.").arg(qint64(_chatId)));
			return false;
		}
	}
	if (!ReplaceFileAtomic(temp, _path)) {
		QFile::remove(temp);
		LOG(("SecretChats Error: could not swap the key file of chat "
			"%1."
			).arg(qint64(_chatId)));
		return false;
	}
	if (!SyncDirectoryToDisk(_path)) {
		LOG(("SecretChats Error: could not sync the directory of the "
			"key "
			"file of chat %1.").arg(qint64(_chatId)));
		return false;
	}
	return true;
}

void SecretChatKeysFile::remove() {
	QFile::remove(_path);
	QFile::remove(_path + 't');
}

} // namespace Storage::details

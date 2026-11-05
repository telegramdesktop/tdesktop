/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/details/storage_secret_chat_file.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

namespace Storage::details {

class SecretChatMasterKey;

class SecretChatKeysFile final {
public:
	SecretChatKeysFile(
		const QString &path,
		const SecretChatMasterKey &master,
		quint64 chatId);

	[[nodiscard]] FileReadResult read() const;

	[[nodiscard]] bool write(const QByteArray &payload);

	void remove();

private:
	[[nodiscard]] QByteArray encryptionKey() const;
	[[nodiscard]] QByteArray macKey() const;

	const QString _path;
	const SecretChatMasterKey &_master;
	const quint64 _chatId;

};

} // namespace Storage::details

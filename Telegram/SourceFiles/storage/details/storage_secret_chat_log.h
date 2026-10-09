/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/storage_encrypted_file.h"

namespace Storage::details {

struct SecretChatLogOp {
	enum class Type : qint32 {
		Append = 1,
		Update = 2,
		Remove = 3,
		Clear = 4,
	};

	Type type = Type::Append;
	qint64 key = 0;
	QByteArray payload;
};

class SecretChatLog final {
public:
	SecretChatLog(const QString &path, EncryptionKey key);
	~SecretChatLog();

	[[nodiscard]] std::vector<QByteArray> readAll();
	void write(const std::vector<SecretChatLogOp> &ops);
	void close();

private:
	struct ReplayResult {
		std::vector<std::pair<qint64, QByteArray>> live;
		int64 frames = 0;

		[[nodiscard]] int64 liveCount() const;
	};

	[[nodiscard]] bool ensureOpened();
	std::optional<ReplayResult> openAndReplay();
	[[nodiscard]] bool openFile();
	[[nodiscard]] std::optional<ReplayResult> replay();
	[[nodiscard]] static bool WriteFrame(
		File &file, const SecretChatLogOp &op);
	void applyToCounters(const SecretChatLogOp &op);
	[[nodiscard]] bool compactRequired() const;
	void compact(ReplayResult &&replayed);
	void compactFromDisk();
	void rewriteTornTail();

	const QString _path;
	const EncryptionKey _key;
	File _file;
	int64 _frameCount = 0;
	int64 _liveCount = 0;
	bool _opened = false;
	bool _detached = false;
	bool _tornTail = false;

};

} // namespace Storage::details

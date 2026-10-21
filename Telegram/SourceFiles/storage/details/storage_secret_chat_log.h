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
		Format = 5,
	};

	Type type = Type::Append;
	qint64 key = 0;
	QByteArray payload;
};

struct SecretChatLogAnchor {
	int64 seq = 0;
	QByteArray mac;
};

struct SecretChatLogChain {
	QByteArray prev;
	int64 seq = 0;
};

class SecretChatLog final {
public:
	SecretChatLog(
		const QString &path,
		EncryptionKey key,
		const QByteArray &role = {});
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

	enum class Outcome {
		Ok,
		Tamper,
	};

	[[nodiscard]] bool ensureOpened();
	std::optional<ReplayResult> openAndReplay();
	[[nodiscard]] bool openFile();
	[[nodiscard]] std::optional<ReplayResult> replay();
	[[nodiscard]] bool restartFresh();
	[[nodiscard]] bool quarantineCurrent();
	[[nodiscard]] bool writeFormatFrame(
		File &file, SecretChatLogChain &chain);
	[[nodiscard]] bool WriteFrame(
		File &file,
		const SecretChatLogOp &op,
		SecretChatLogChain &chain);
	void applyToCounters(const SecretChatLogOp &op);
	[[nodiscard]] bool compactRequired() const;
	void compact(ReplayResult &&replayed);
	void compactFromDisk();
	void readFloor();
	void readJournal();
	void appendJournalEntry();
	void compactJournal();
	void resetAnchor();
	[[nodiscard]] bool storeAnchor();

	const QString _path;
	const EncryptionKey _key;
	QByteArray _macKey;
	QByteArray _anchorKey;
	File _file;
	SecretChatLogChain _chain;
	SecretChatLogAnchor _floor;
	bool _hadFloor = false;
	bool _freshGeneration = false;
	QByteArray _journalTag;
	QByteArray _journalMac;
	int64 _journalSeq = 0;
	int64 _journalCount = 0;
	bool _hadJournal = false;
	int64 _frameCount = 0;
	int64 _liveCount = 0;
	bool _opened = false;
	bool _detached = false;
	bool _tornTail = false;
	bool _compacting = false;

};

} // namespace Storage::details

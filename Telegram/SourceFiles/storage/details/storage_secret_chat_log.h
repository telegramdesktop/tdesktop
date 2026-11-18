/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/storage_encrypted_file.h"

#include <QtCore/QByteArray>
#include <unordered_map>

namespace Storage::details {

struct SecretChatLogOp {
	enum class Type : qint32 {
		Append = 1,
		Update = 2,
		Remove = 3,
		Clear = 4,
		Format = 5,
		AppendBatch = 6,
	};

	Type type = Type::Append;
	qint64 key = 0;
	QByteArray payload;
};

struct SecretChatLogBatchEntry {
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

struct SecretChatLogLocation {
	int64 offset = -1;
	int64 seq = 0;
	QByteArray mac;

	[[nodiscard]] bool valid() const {
		return (offset >= 0) && (seq > 0) && (mac.size() == 32);
	}
};

struct SecretChatLogEntry {
	qint64 key = 0;
	QByteArray payload;
	SecretChatLogLocation location;
};

class SecretChatLog final {
public:
	SecretChatLog(
		const QString &path,
		EncryptionKey key,
		const QByteArray &role = {});
	~SecretChatLog();

	[[nodiscard]] std::vector<QByteArray> readAll();
	[[nodiscard]] std::vector<SecretChatLogEntry> readAllEntries(
		bool *complete = nullptr);

	[[nodiscard]] std::optional<QByteArray> readAt(
		const SecretChatLogLocation &location,
		std::optional<qint64> expectedKey = std::nullopt);

	[[nodiscard]] std::vector<SecretChatLogLocation> write(
		const std::vector<SecretChatLogOp> &ops,
		bool *ok = nullptr);

	[[nodiscard]] bool writeBatch(
		const std::vector<SecretChatLogBatchEntry> &entries);

	[[nodiscard]] bool contains(qint64 key);

	void setBatchSize(int size);

	void setAutoCompact(bool enabled);

	void setDurable(bool enabled);
	[[nodiscard]] std::vector<SecretChatLogEntry> compactNow(
		bool force = false,
		bool *ok = nullptr);

	[[nodiscard]] int64 frameCount() const {
		return _frameCount;
	}
	[[nodiscard]] int64 liveCount() const {
		return _liveCount;
	}
	[[nodiscard]] int64 recordCount() const {
		return _recordCount;
	}
	[[nodiscard]] int batchSize() const {
		return _batchSize;
	}
	[[nodiscard]] int64 locationGeneration() const {
		return _swapCount;
	}
	[[nodiscard]] bool detached() const {
		return _detached;
	}

#ifdef TDESKTOP_TEST_SECRET_LOG_RESTORE
	void setNextRestoreMove(
		Fn<bool(
		const QString &,
		const QString &)> move) {
		_nextRestoreMove = std::move(move);
	}
#endif

	void close();

private:
	struct ReplayResult {
		std::vector<SecretChatLogEntry> live;
		int64 frames = 0;
		int64 records = 0;

		[[nodiscard]] int64 liveCount() const;
	};

	struct CatalogEntry {
		int64 offset = -1;
		int64 seq = 0;
		QByteArray mac;
		int64 frames = 0;
		int64 records = 0;
		int64 live = 0;
		// Pad encrypted entries to the cipher block size.
		int64 reserved = 0;
	};

	enum class Outcome {
		Ok,
		Tamper,
	};

	void resetCatalog();
	[[nodiscard]] bool openCatalogForAppend();
	[[nodiscard]] bool appendCatalogEntry(const CatalogEntry &entry);
	[[nodiscard]] std::vector<CatalogEntry> readCatalog();
	[[nodiscard]] bool rewriteCatalog(
		const std::vector<CatalogEntry> &entries);
	[[nodiscard]] bool recoverTailFromCatalog();

	[[nodiscard]] bool ensureOpened();
	[[nodiscard]] bool ensureOpenedForWrite();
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
	[[nodiscard]] bool readFrame(
		int64 offset,
		const SecretChatLogLocation &location,
		QByteArray *payload,
		SecretChatLogLocation *next = nullptr,
		qint32 *op = nullptr,
		qint64 *key = nullptr);
	[[nodiscard]] bool compactRequired() const;
	bool compact(
		ReplayResult &&replayed,
		std::vector<SecretChatLogEntry> *written = nullptr);
	[[nodiscard]] bool compactFromDisk(bool force = false);
	[[nodiscard]] bool rebuildTornTail();
	[[nodiscard]] std::vector<SecretChatLogLocation> resolveLocations(
		const std::vector<SecretChatLogOp> &ops);
	void readFloor();
	void readJournal();
	[[nodiscard]] bool appendJournalEntry();
	[[nodiscard]] bool compactJournal();
	void resetAnchor();
	[[nodiscard]] bool storeAnchor();
	[[nodiscard]] bool checkFloor() const;

#ifdef TDESKTOP_TEST_SECRET_LOG_RESTORE
	Fn<bool(
		const QString &,
		const QString &)> _nextRestoreMove = File::Move;
#endif
	const QString _path;
	EncryptionKey _key;
	QByteArray _macKey;
	QByteArray _anchorKey;
	QByteArray _catalogKey;
	QByteArray _journalKey;
	File _file;
	File _catalogFile;
	SecretChatLogChain _chain;
	SecretChatLogAnchor _floor;
	bool _hadFloor = false;
	SecretChatLogChain _synced;
	bool _freshGeneration = false;
	QByteArray _journalTag;
	QByteArray _journalMac;
	int64 _journalSeq = 0;
	int64 _journalCount = 0;
	bool _hadJournal = false;
	int64 _frameCount = 0;
	int64 _liveCount = 0;
	int64 _recordCount = 0;
	std::unordered_map<qint64, int64> _liveSequences;
	int _batchSize = 0;
	QByteArray _catalogTag;
	int64 _catalogCount = 0;
	bool _autoCompact = true;
	bool _durable = true;
	bool _opened = false;
	bool _detached = false;
	bool _tornTail = false;
	bool _floorStuck = false;
	bool _compacting = false;
	bool _locationsChanged = false;
	int64 _swapCount = 0;
	int64 _compactionAttempts = 0;
	int64 _compactionSwaps = 0;

};

} // namespace Storage::details

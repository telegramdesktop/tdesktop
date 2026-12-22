#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"
#include "data/data_peer_id.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/storage_account_secret_chat_database.h"
#include "storage/storage_account_secret_chat_delete.h"
#include "storage/storage_account_secret_chats.h"
#include "storage/storage_encryption.h"

namespace Core::SecretChatsSelftests {
struct Access;
} // namespace Core::SecretChatsSelftests

namespace SecretChats {
struct HistoryRecord;
struct OutboxOp;
} // namespace SecretChats

namespace Storage {

struct SecretChatStorage {
	quint64 mediaCache = 0;
	bool cachePresent = false;
	bool cacheCleanupPending = false;
	QByteArray key;
	QByteArray draft;
	QByteArray cursor;

	~SecretChatStorage();
};

struct SecretChatIndex {
	base::flat_map<SecretChatId, SecretChatStorage> chats;
	base::flat_map<int32, bool> tombstones;
	QByteArray dhVerified;
	int32 qts = -1;
};

enum class SecretChatUnlock {
	Interactive,
	Silent,
	Reset,
};

enum class SecretChatRecovery {
	None,
	Automatic,
	Manual,
	Reset,
	InterruptedLogout,
};

struct SecretChatInterruptedLogout {
	QByteArray anchor;
	bool automatic = false;

	friend bool operator==(
		const SecretChatInterruptedLogout &,
		const SecretChatInterruptedLogout &) = default;
};

struct SecretChatOpening {
	SecretChatIndex index;
	SecretChatDeletionState deletions;
	std::optional<QByteArray> generation;
	details::SecretChatMasterMode protection
		= details::SecretChatMasterMode::Locked;
	bool existing = false;
	bool unreadable = false;
	bool incompatible = false;
	bool resetAllowed = false;
	SecretChatRecovery recovery = SecretChatRecovery::None;
	std::optional<SecretChatInterruptedLogout> interruptedLogout;
};

struct SecretChatCommit {
	bool success = false;
	bool retryable = false;
	int32 qts = -1;
	std::vector<SecretChatId> created;
};

class SecretChatStore final {
public:
	SecretChatStore() = default;
	SecretChatStore(const SecretChatStore &) = delete;
	SecretChatStore &operator=(const SecretChatStore &) = delete;
	~SecretChatStore();

	[[nodiscard]] SecretChatOpening open(SecretChatProfile profile);
	[[nodiscard]] SecretChatOpening opening();
	[[nodiscard]] SecretChatOpening unlock(SecretChatUnlock mode);
	[[nodiscard]] SecretChatIndex index() const;
	[[nodiscard]] SecretChatDeletionState deletions() const;
	[[nodiscard]] SecretChatCommit begin();
	[[nodiscard]] SecretChatCommit finish(bool success);
	void close();
	enum class EraseResult { Done, Busy, Failed };
	[[nodiscard]] EraseResult logout(
		const QString &path,
		std::optional<QByteArray> expected);
	[[nodiscard]] QByteArray logoutAnchor() const;
	void markInterruptedLogout();
	[[nodiscard]] SecretChatStorage chatInfo(SecretChatId id) const;
	[[nodiscard]] bool writeDraft(
		SecretChatId id,
		bool cursor,
		QByteArray bytes);

	[[nodiscard]] std::vector<SecretChatId> secretChatsIds() const;
	[[nodiscard]] bool hasStoredSecretChat(SecretChatId id) const;
	struct DeferredSecretMessage {
		SecretChatId chatId;
		uint64 randomId = 0;
		QByteArray data;
	};
	[[nodiscard]] bool enqueueDeferredSecretMessages(
		const std::vector<DeferredSecretMessage> &messages,
		std::optional<int32> qts);
	[[nodiscard]] auto deferredSecretMessages(
		SecretChatId id,
		int limit,
		qint64 afterId = 0)
		-> std::optional<
			std::vector<
			details::SecretChatDatabase::Record>>;
	[[nodiscard]] bool removeDeferredSecretMessages(
		SecretChatId id,
		const std::vector<std::pair<int64, uint64>> &rows);
	[[nodiscard]] bool clearDeferredSecretMessages(SecretChatId id);

	[[nodiscard]] bool hasSecretChatDatabase();

	using SecretChatsProtection = details::SecretChatMasterMode;
	[[nodiscard]] SecretChatsProtection secretChatsProtection();
	void retrySecretChatMaster();
	[[nodiscard]] bool resetIncompatibleSecretChats();
	[[nodiscard]] bool secretChatDatabaseVersionUnsupported() const {
		return _secretChatDatabaseVersionUnsupported;
	}

	[[nodiscard]] int32 secretChatsQts() const {
		return _secretChatsQts;
	}
	[[nodiscard]] bool writeSecretChatsQts(int32 qts);
	[[nodiscard]] bool retryableSecretChatReadError() const;
	[[nodiscard]] bool writeSecretChatSession(
		SecretChatId id,
		QByteArray state,
		QByteArray keys);
	[[nodiscard]] std::optional<std::pair<QByteArray,
		QByteArray>> readSecretChatSession(SecretChatId id);

	[[nodiscard]] std::optional<TimeId> nextSecretChatDeadline(
		SecretChatId id,
		TimeId after);
	[[nodiscard]] auto expiredSecretChatMessageIds(
		SecretChatId id,
		TimeId now,
		int limit,
		TimeId afterDeadline,
		int64 afterId)
-> std::optional<std::vector<std::pair<int64, TimeId>>>;
	[[nodiscard]] auto querySecretChatHeads(
		SecretChatId id,
		details::SecretChatDatabase::HeadQuery query)
		-> std::optional<std::vector<details::SecretChatDatabase::Record>>;
	[[nodiscard]] std::optional<int> countSecretChatHeads(
		SecretChatId id,
		details::SecretChatDatabase::HeadQuery query);
	[[nodiscard]] bool deferDeadlines(
		SecretChatId id,
		const std::vector<details::SecretChatPendingDeadline> &pending);
	[[nodiscard]] std::optional<TimeId> applyDeferredDeadline(
		SecretChatId id,
		int64 msgId,
		uint64 randomId);
	[[nodiscard]] bool writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head);
	[[nodiscard]] auto writeRecord(
		SecretChatId id,
		SecretChats::HistoryRecord record,
		bool update,
		TimeId now) -> std::optional<details::SecretChatLogLocation>;
	[[nodiscard]] auto writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		QByteArray payload,
		bool update)
		-> std::optional<details::SecretChatLogLocation>;
	[[nodiscard]] auto readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<
			std::pair<
				int64,
		details::SecretChatLogLocation>> &requests)
		-> std::optional<std::vector<QByteArray>>;
	[[nodiscard]] quint64 secretChatPayloadRowsRead() const;
	[[nodiscard]] quint64 secretChatHeadRowsRead() const;
	[[nodiscard]] bool loadSecretChatDeletions();
	[[nodiscard]] DeletionResult beginSecretChatDeletion(
		details::PendingDeletion request,
		bool notifyPeer = false);
	[[nodiscard]] DeletionResult retrySecretChatDeletion();
	[[nodiscard]] auto pendingPeerDeletions(SecretChatId id)
		-> std::optional<std::vector<details::PendingDeletion>>;
	[[nodiscard]] bool consumePeerDeletion(
		const details::PendingDeletion &request);
	[[nodiscard]] DeletionResult secretChatDeletionProgress(
		const details::DeletionToken &token) const;
	[[nodiscard]] bool secretChatDeletionPending() const;
	[[nodiscard]] bool secretChatRecordDenied(
		SecretChatId id,
		int64 msgId);
	[[nodiscard]] auto secretChatDeletionTargets(
		SecretChatId id,
		const std::vector<int64> &msgIds,
		const std::vector<quint64> &randomIds) const
	-> std::vector<details::DeletionTarget>;
	[[nodiscard]] bool removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] bool clearSecretChatHistory(SecretChatId id);

	[[nodiscard]] bool indexSecretChatMessage(
		SecretChatId id,
		int64 msgId,
		QString folded);
	[[nodiscard]] auto searchSecretChatMessages(
		quint64 searchOwner,
		SecretChatId id,
		const std::shared_ptr<const QString> &query,
		int64 below,
		int limit,
		TimeId now,
		std::span<const int64> hidden)
		-> std::optional<details::SecretChatDatabase::SearchPage>;

	void releaseSecretChatSearch(quint64 searchOwner);

	[[nodiscard]] bool writeSecretChatOutbox(
		SecretChatId id,
		details::SecretChatLogOp op);
	[[nodiscard]] std::vector<QByteArray> readSecretChatOutbox(
		SecretChatId id,
		bool *loaded = nullptr);
	[[nodiscard]] bool restoreSecretChatOutbox(SecretChatId id,
		std::vector<SecretChats::OutboxOp> &result);
	[[nodiscard]] std::optional<QByteArray> readSecretChatOutboxEntry(
		SecretChatId id, uint64 randomId);
	[[nodiscard]] bool removeSecretChat(
		SecretChatId id,
		std::optional<bool> revoke = {});

	[[nodiscard]] bool prepareMediaCache(SecretChatId id);
	using CacheRemovals = std::vector<details::SecretChatDatabase::Record>;
	[[nodiscard]] bool deferCacheRemovals(
		SecretChatId id,
		const CacheRemovals &removals);
	[[nodiscard]] std::optional<CacheRemovals> nextCacheRemovals(
		SecretChatId id,
		const std::vector<int64> &completed);

	[[nodiscard]] auto secretChatTombstones() const
		-> const base::flat_map<int32, bool> & {
		return _secretChatsTombstones;
	}
	[[nodiscard]] bool addSecretChatTombstone(
		int32 rawId,
		bool deleteHistory);
	void removeSecretChatTombstone(int32 rawId);

	[[nodiscard]] QByteArray secretChatsDhVerified() const {
		return _secretChatsDhVerified;
	}
	void setSecretChatsDhVerified(const QByteArray &hash);

private:
	friend struct Core::SecretChatsSelftests::Access;

	bool readSecretChats();

	[[nodiscard]] bool secretChatTransaction(
		const std::function<bool()> &operation);
	QString _basePath;
	std::optional<QByteArray> _logoutAnchor;
	std::optional<SecretChatInterruptedLogout> _interruptedLogout;
	[[nodiscard]] bool checkLogoutMarker();
	[[nodiscard]] bool eraseLocked();
	MTP::AuthKeyPtr _localKey;
	std::optional<QByteArray> _generation;
	bool _existing = false;
	quint64 _searchOwner = 0;
	[[nodiscard]] bool currentSecretChatExists(SecretChatId id) const;
	[[nodiscard]] int32 currentSecretChatsQts() const;
	[[nodiscard]] bool writeSecretChatsIndex(int32 qts);
	[[nodiscard]] details::SecretChatDatabase *secretChatDatabase();
	[[nodiscard]] std::vector<int64> deniedSecretChatHeadIds(
		SecretChatId id,
		int64 first,
		int64 last);
	std::unique_ptr<details::SecretChatStoreLock> _secretChatWriterLock;
	std::unique_ptr<details::SecretChatDatabase> _secretChatDatabase;

	std::optional<SecretChatChanges> _secretChatChanges;
	std::optional<SecretChatDeletionState> _previousDeletions;
	std::optional<SecretChatIndex> _previousIndex;
	void backupIndex();
	void backupDeletions();
	SecretChatDeletionState _secretChatDeletions;
	struct SecretChatPendingHidden {
		std::vector<details::DeletionToken> tokens;
		std::vector<size_t> targetCounts;
		std::vector<int64> ids;
	};
	base::flat_map<SecretChatId, SecretChatPendingHidden>
		_secretChatPendingHidden;
	struct SecretChatDeniedHidden {
		std::vector<details::DeletionToken> tokens;
		std::vector<size_t> targetCounts;
		std::vector<int64> ids;
	};
	base::flat_map<SecretChatId, SecretChatDeniedHidden>
		_secretChatDeniedHidden;
	[[nodiscard]] bool publishSecretChatDeletions(
		std::optional<details::DeletionToken> retire = std::nullopt);
	[[nodiscard]] bool removeSecretChatDeletionSlice(
		const details::PendingDeletion &request,
		size_t from,
		size_t till);
	base::flat_map<SecretChatId, SecretChatStorage> _secretChatsMap;
	std::unique_ptr<details::SecretChatMasterKey> _secretChatMaster;
	bool _secretChatMasterTried = false;
	bool _silentOpening = false;
	bool _openingCancelled = false;
	bool _requireKeystore = false;
	bool ensureSecretChatMaster();
	[[nodiscard]] bool lockSecretChatStore();
	[[nodiscard]] bool discardOrphanSecretChatWitness();
	base::flat_map<int32, bool> _secretChatsTombstones;
	QByteArray _secretChatsDhVerified;

	bool _secretChatsIndexUnreadable = false;
	bool _secretChatDatabaseVersionUnsupported = false;
	bool _secretChatResetAllowed = false;

	int32 _secretChatsQts = -1;

};

} // namespace Storage

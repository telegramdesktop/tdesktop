/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"
#include "base/timer.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_drafts.h"
#include "storage/cache/storage_cache_database.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/storage_account_secret_chat_delete.h"
#include "storage/storage_account_secret_chat_drafts.h"
#include "storage/storage_account_secret_chat_queries.h"
#include "storage/storage_encryption.h"
#include "storage/storage_secret_chat_queue.h"
#include "storage/storage_secret_chat_store.h"
#include "webview/webview_common.h"

namespace Core::SecretChatsSelftests {
struct Access;
} // namespace Core::SecretChatsSelftests

class History;

namespace SecretChats {
struct OutboxOp;
} // namespace SecretChats

namespace Core {
class FileLocation;
} // namespace Core

namespace Export {
struct Settings;
} // namespace Export

namespace Main {
class Account;
class SessionSettings;
} // namespace Main

namespace Data {
class WallPaper;
struct ResaleGiftsAttributes;
} // namespace Data

namespace MTP {
class Config;
class AuthKey;
using AuthKeyPtr = std::shared_ptr<AuthKey>;
} // namespace MTP

namespace Storage {
namespace details {
struct ReadSettingsContext;
struct FileReadDescriptor;
struct EncryptedDescriptor;
struct SecretChatLogOp;
class SecretChatMasterKey;
class SecretChatStoreLock;
} // namespace details

class EncryptionKey;
class VoiceDrafts;
class SecretChatContext;

using FileKey = quint64;

enum class StartResult : uchar;

struct MessageDraft {
	FullReplyTo reply;
	SuggestOptions suggest;
	TextWithTags textWithTags;
	Data::WebPageDraft webpage;
};

[[nodiscard]] inline MessageDraft MessageDraftFrom(
		const Data::Draft *draft) {
	return draft
		? MessageDraft{
			draft->reply,
			draft->suggest,
			draft->textWithTags,
			draft->webpage,
		}
		: MessageDraft();
}

struct MessageDraftSource {
	Fn<MessageDraft()> draft;
	Fn<MessageCursor()> cursor;
	const void *owner = nullptr;
};

struct WalletEngineValue {
	enum class State : uchar {
		Read,
		Absent,
		Broken,
	};

	State state = State::Absent;
	QByteArray bytes;
};

class Account final {
public:
	Account(not_null<Main::Account*> owner, const QString &dataName);
	~Account();

	[[nodiscard]] StartResult legacyStart(const QByteArray &passcode);
	[[nodiscard]] std::unique_ptr<MTP::Config> start(
		MTP::AuthKeyPtr localKey);
	void startAdded(MTP::AuthKeyPtr localKey);
	void replaceLocalKey(MTP::AuthKeyPtr localKey);
	[[nodiscard]] int oldMapVersion() const {
		return _oldMapVersion;
	}

	[[nodiscard]] QString tempDirectory() const;
	[[nodiscard]] QString supportModePath() const;
	[[nodiscard]] QString basePath() const {
		return _basePath;
	}

	[[nodiscard]] MTP::AuthKeyPtr peekLegacyLocalKey() const {
		return _localKey;
	}

	void writeSessionSettings();
	void writeMtpData();
	void writeMtpConfig();

	void registerDraftSource(
		not_null<History*> history,
		Data::DraftKey key,
		MessageDraftSource source);
	void unregisterDraftSource(
		not_null<History*> history,
		Data::DraftKey key);
	[[nodiscard]] const void *draftSourceOwner(
		not_null<History*> history,
		Data::DraftKey key) const;
	[[nodiscard]] VoiceDrafts &voiceDrafts();
	void writeDrafts(not_null<History*> history);
	void readDraftsWithCursors(not_null<History*> history);
	void writeDraftCursors(not_null<History*> history);
	[[nodiscard]] bool hasDraftCursors(PeerId peerId);

	void writeFileLocation(
		MediaKey location,
		const Core::FileLocation &local);
	[[nodiscard]] Core::FileLocation readFileLocation(MediaKey location);
	void removeFileLocation(MediaKey location);

	void updateDownloads(Fn<std::optional<QByteArray>()> downloadsSerialize);
	[[nodiscard]] QByteArray downloadsSerialized() const;

	[[nodiscard]] EncryptionKey cacheKey() const;
	[[nodiscard]] QString cachePath() const;
	[[nodiscard]] Cache::Database::Settings cacheSettings() const;
	void updateCacheSettings(
		Cache::Database::SettingsUpdate &update,
		Cache::Database::SettingsUpdate &updateBig);

	[[nodiscard]] EncryptionKey cacheBigFileKey() const;
	[[nodiscard]] QString cacheBigFilePath() const;
	[[nodiscard]] Cache::Database::Settings cacheBigFileSettings() const;

	void writeInstalledStickers();
	void writeFeaturedStickers();
	void writeRecentStickers();
	void writeFavedStickers();
	void writeArchivedStickers();
	void writeArchivedMasks();
	void preloadStickerSets(Fn<void()> done);
	void readInstalledStickers();
	void readFeaturedSets();
	void readRecentStickers();
	void readFavedStickers();
	void readArchivedStickers();
	void readArchivedMasks();
	void writeSavedGifs();
	void readSavedGifs();
	void writeInstalledMasks();
	void writeRecentMasks();
	void readInstalledMasks();
	void readRecentMasks();
	void writeInstalledCustomEmoji();
	void writeFeaturedCustomEmoji();
	void readInstalledCustomEmoji();

	void writeGiftMarketAttributes(const Data::ResaleGiftsAttributes &list);
	[[nodiscard]] Data::ResaleGiftsAttributes readGiftMarketAttributes();

	void writeRecentHashtagsAndBots();
	void readRecentHashtagsAndBots();
	void saveRecentSentHashtags(const QString &text);
	void saveRecentSearchHashtags(const QString &text);
	[[nodiscard]] const RecentHashtagPack &recentSentHashtags();
	[[nodiscard]] const RecentHashtagPack &recentSearchHashtags();
	void removeRecentSentHashtag(const QString &tag);
	void removeRecentSearchHashtag(const QString &tag);

	void writeExportSettings(const Export::Settings &settings);
	[[nodiscard]] Export::Settings readExportSettings();

	void setMediaLastPlaybackPosition(DocumentId id, crl::time time);
	[[nodiscard]] crl::time mediaLastPlaybackPosition(DocumentId id) const;

	void writeSearchSuggestionsDelayed();
	void writeSearchSuggestionsIfNeeded();
	void writeSearchSuggestions();
	void readSearchSuggestions();

	void writeSelf();

	// Read self is special, it can't get session from account, because
	// it is not really there yet - it is still being constructed.
	void readSelf(
		not_null<Main::Session*> session,
		const QByteArray& serialized,
		int32 streamVersion);

	void markPeerTrustedOpenGame(PeerId peerId);
	[[nodiscard]] bool isPeerTrustedOpenGame(PeerId peerId);
	void markPeerTrustedPayment(PeerId peerId);
	[[nodiscard]] bool isPeerTrustedPayment(PeerId peerId);
	void markPeerTrustedOpenWebView(PeerId peerId);
	[[nodiscard]] bool isPeerTrustedOpenWebView(PeerId peerId);
	void markPeerTrustedPayForMessage(PeerId peerId, int starsPerMessage);
	[[nodiscard]] bool isPeerTrustedPayForMessage(
		PeerId peerId,
		int starsPerMessage);
	void clearPeerTrustedPayForMessage(PeerId peerId);

	template <typename Type, typename Other>
	void writePref(std::string_view key, Other &&value) {
		writePrefImpl<Type>(key, std::forward<Other>(value));
	}
	void clearPref(std::string_view key);

	template <typename Type, typename Other = Type>
	[[nodiscard]] Type readPref(
			std::string_view key,
			Other &&fallback = Type()) {
		return readPrefImpl<Type>(key).value_or(std::forward<Other>(fallback));
	}

	void enforceModernStorageIdBots();
	[[nodiscard]] Webview::StorageId resolveStorageIdBots();
	[[nodiscard]] Webview::StorageId resolveStorageIdOther();

	[[nodiscard]] QImage readRoundPlaceholder();
	void writeRoundPlaceholder(const QImage &placeholder);

	[[nodiscard]] QByteArray readInlineBotsDownloads();
	void writeInlineBotsDownloads(const QByteArray &bytes);

	void writeBotStorage(PeerId botId, const QByteArray &serialized);
	[[nodiscard]] QByteArray readBotStorage(PeerId botId);

	// Per-key encrypted records owned by the wallet engine bridge
	// (protected secrets and the send journal). Broken reports a record
	// that exists but cannot be read; it is kept on disk, never silently
	// dropped, so corruption can't masquerade as absence. The write
	// reports whether the record durably reached disk.
	[[nodiscard]] WalletEngineValue readWalletEngineValue(
		const QString &key);
	[[nodiscard]] bool writeWalletEngineValue(
		const QString &key,
		const QByteArray &bytes);
	bool removeWalletEngineValue(const QString &key);
	[[nodiscard]] std::vector<QString> walletEngineStorageKeys(
		const QString &prefix) const;

	template <typename T = void>
	using SecretTask = SecretChats::Task<T>;
	[[nodiscard]] SecretChatQueue &secretChatQueue();
	[[nodiscard]] SecretChatQueue &secretFileQueue();
	[[nodiscard]] rpl::producer<> secretDraftFlushRequests();
	[[nodiscard]] auto allowSecretLocalWork() {
		return secretChatQueue().allowLocalWork(!_secretChatTransaction);
	}
	[[nodiscard]] bool retireSecretChats(Fn<void()> done);
	void cancelSecretChatJobs();
	[[nodiscard]] SecretTask<> openSecretChats();
	[[nodiscard]] SecretTask<bool> activateSecretChats();
	[[nodiscard]] std::vector<SecretChatId> secretChatsIds() const;
	[[nodiscard]] bool hasStoredSecretChat(SecretChatId id) const;
	using DeferredSecretMessage = SecretChatStore::DeferredSecretMessage;
	[[nodiscard]] SecretTask<bool> enqueueDeferredSecretMessages(
		const std::vector<DeferredSecretMessage> &messages,
		std::optional<int32> qts);
	[[nodiscard]] auto deferredSecretMessages(
		SecretChatId id,
		int limit,
		qint64 afterId = 0)
		-> SecretTask<std::optional<
			std::vector<
			details::SecretChatDatabase::Record>>>;
	[[nodiscard]] SecretTask<bool> removeDeferredSecretMessages(
		SecretChatId id,
		const std::vector<std::pair<int64, uint64>> &rows);
	[[nodiscard]] auto clearDeferredSecretMessages(SecretChatId id)
		-> SecretTask<bool>;

	[[nodiscard]] bool hasSecretChatDatabase();

	using SecretChatsProtection = details::SecretChatMasterMode;
	[[nodiscard]] SecretChatsProtection secretChatsProtection();
	[[nodiscard]] SecretTask<> retrySecretChatMaster(
		SecretChatUnlock mode = SecretChatUnlock::Interactive);
	[[nodiscard]] SecretTask<bool> resetIncompatibleSecretChats();
	[[nodiscard]] bool shouldRetrySecretChatOpening() const {
		return _secretChatRecovery == SecretChatRecovery::Automatic;
	}
	void cancelSecretChatRetry() {
		if (shouldRetrySecretChatOpening()) {
			_secretChatRecovery = SecretChatRecovery::Manual;
		}
	}
	[[nodiscard]] bool secretChatDatabaseVersionUnsupported() const {
		return _secretChatDatabaseVersionUnsupported;
	}
	[[nodiscard]] bool canResetSecretChats() const {
		return _secretChatDatabaseVersionUnsupported
			|| _secretChatResetAllowed;
	}

	[[nodiscard]] int32 secretChatsQts() const {
		return _secretChatsQts;
	}
	[[nodiscard]] SecretTask<bool> writeSecretChatsQts(int32 qts);
	[[nodiscard]] SecretTask<bool> commitSecretChatInbound(
		std::optional<int32> qts,
		Fn<SecretTask<bool>()> write);
	[[nodiscard]] SecretTask<bool> retryableSecretChatReadError();
	[[nodiscard]] SecretTask<bool> secretChatTransaction(
		Fn<SecretTask<bool>()> operation,
		bool *retryable = nullptr);
	[[nodiscard]] SecretTask<bool> writeSecretChatSession(
		SecretChatId id,
		const QByteArray &state,
		const QByteArray &keys);
	[[nodiscard]] auto readSecretChatSession(SecretChatId id)
		-> SecretTask<std::optional<std::pair<QByteArray,
		QByteArray>>>;

	[[nodiscard]] SecretTask<std::optional<TimeId>> nextSecretChatDeadline(
		SecretChatId id,
		TimeId after);
	[[nodiscard]] auto expiredSecretChatMessageIds(
		SecretChatId id,
		TimeId now,
		int limit,
		TimeId afterDeadline,
		int64 afterId)
		-> SecretTask<std::optional<std::vector<std::pair<int64, TimeId>>>>;
	[[nodiscard]] auto querySecretChatHeads(
		SecretChatId id,
		details::SecretChatDatabase::HeadQuery query)
		-> SecretTask<std::optional<
			std::vector<details::SecretChatDatabase::Record>>>;
	[[nodiscard]] SecretTask<std::optional<int>> countSecretChatHeads(
		SecretChatId id,
		details::SecretChatDatabase::HeadQuery query);
	using SecretChatDeadline = Storage::SecretChatDeadline;
	[[nodiscard]] auto secretChatDeadlines() const {
		return _secretChatDeadlines.events();
	}
	[[nodiscard]] SecretTask<bool> deferSecretChatDeadlines(
		SecretChatId id,
		std::vector<details::SecretChatPendingDeadline> pending);
	[[nodiscard]] auto applyDeferredSecretChatDeadline(
		SecretChatId id,
		int64 msgId,
		uint64 randomId) -> SecretTask<std::optional<TimeId>>;
	[[nodiscard]] SecretTask<bool> writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head);
	[[nodiscard]] auto writeSecretChatRecord(
		SecretChatId id,
		const SecretChats::HistoryRecord &record,
		bool update)
		-> SecretTask<std::optional<details::SecretChatLogLocation>>;
	[[nodiscard]] auto writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		const QByteArray &payload,
		bool update)
		-> SecretTask<std::optional<details::SecretChatLogLocation>>;
	[[nodiscard]] auto readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<
			std::pair<
				int64,
		details::SecretChatLogLocation>> &requests)
		-> SecretTask<std::optional<std::vector<QByteArray>>>;
	[[nodiscard]] SecretTask<quint64> secretChatPayloadRowsRead();
	[[nodiscard]] SecretTask<quint64> secretChatHeadRowsRead();
	[[nodiscard]] SecretTask<bool> loadSecretChatDeletions();
	[[nodiscard]] SecretTask<DeletionResult> beginSecretChatDeletion(
		details::PendingDeletion request,
		bool notifyPeer = false,
		Fn<SecretTask<bool>()> rewriteOutbox = nullptr);
	[[nodiscard]] SecretTask<DeletionResult> retrySecretChatDeletion();
	[[nodiscard]] auto pendingPeerDeletions(SecretChatId id)
		-> SecretTask<std::optional<std::vector<details::PendingDeletion>>>;
	[[nodiscard]] SecretTask<bool> consumePeerDeletion(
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
	[[nodiscard]] SecretTask<bool> removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] SecretTask<bool> clearSecretChatHistory(SecretChatId id);

	[[nodiscard]] SecretTask<bool> indexSecretChatMessage(
		SecretChatId id,
		int64 msgId,
		const QString &folded);
	[[nodiscard]] auto searchSecretChatMessages(
			quint64 searchOwner,
		SecretChatId id,
		const std::shared_ptr<const QString> &query,
		int64 below,
		int limit,
		TimeId now,
		std::span<const int64> hidden)
		-> SecretTask<std::optional<details::SecretChatDatabase::SearchPage>>;

	void releaseSecretChatSearch(quint64 searchOwner);

	[[nodiscard]] SecretTask<bool> writeSecretChatOutbox(
		SecretChatId id,
		const details::SecretChatLogOp &op);
	[[nodiscard]] SecretTask<std::vector<QByteArray>> readSecretChatOutbox(
		SecretChatId id,
		bool *loaded = nullptr);
	[[nodiscard]] SecretTask<bool> restoreSecretChatOutbox(SecretChatId id,
		std::vector<SecretChats::OutboxOp> &result);
	[[nodiscard]] auto readSecretChatOutboxEntry(
		SecretChatId id, uint64 randomId)
		-> SecretTask<std::optional<QByteArray>>;
	[[nodiscard]] SecretTask<bool> removeSecretChat(
		SecretChatId id,
		std::optional<bool> revoke = {});

	[[nodiscard]] QString secretChatMediaCachePath(SecretChatId id);
	[[nodiscard]] QByteArray secretChatMediaCacheKey(SecretChatId id) const;
	[[nodiscard]] bool secretChatMediaCachePresent(SecretChatId id) const;
	[[nodiscard]] bool secretCacheCleanupPending(SecretChatId id) const;
	[[nodiscard]] SecretTask<bool> deferSecretCacheRemovals(
		SecretChatId id,
		SecretChatStore::CacheRemovals removals);
	[[nodiscard]] auto nextSecretCacheRemovals(
		SecretChatId id,
		std::vector<int64> completed)
	-> SecretTask<std::optional<SecretChatStore::CacheRemovals>>;
	void setSecretChatMediaDrain(FnMut<void(FnMut<void()>)> drain);

	[[nodiscard]] auto secretChatTombstones() const
		-> const base::flat_map<int32, bool> & {
		return _secretChatsTombstones;
	}
	[[nodiscard]] SecretTask<bool> addSecretChatTombstone(
		int32 rawId,
		bool deleteHistory);
	[[nodiscard]] SecretTask<> removeSecretChatTombstone(int32 rawId);

	[[nodiscard]] QByteArray secretChatsDhVerified() const {
		return _secretChatsDhVerified;
	}
	[[nodiscard]] SecretTask<> setSecretChatsDhVerified(
		const QByteArray &hash);

	[[nodiscard]] bool encrypt(
		const void *src,
		void *dst,
		uint32 len,
		const void *key128) const;
	[[nodiscard]] bool decrypt(
		const void *src,
		void *dst,
		uint32 len,
		const void *key128) const;

	void reset(FnMut<void()> done);

private:
	static constexpr auto kStickersVersionTag = quint32(-1);
	static constexpr auto kDefaultStickerInstallDate = TimeId(1);
	static constexpr auto kGiftMarketAttributesKeyPref
		= "gift_market_attributes_key"_cs;
	friend struct Core::SecretChatsSelftests::Access;

	enum class ReadMapResult {
		Success,
		IncorrectPasscode,
		Failed,
	};
	enum class PeerTrustFlag : uchar {
		NoOpenGame        = (1 << 0),
		Payment           = (1 << 1),
		OpenWebView       = (1 << 2),
	};
	friend inline constexpr bool is_flag_type(PeerTrustFlag) { return true; };

	[[nodiscard]] base::flat_set<QString> collectGoodNames() const;
	[[nodiscard]] auto prepareReadSettingsContext() const
		-> details::ReadSettingsContext;

	ReadMapResult readMapWith(
		MTP::AuthKeyPtr localKey,
		const QByteArray &legacyPasscode = QByteArray());
	void clearLegacyFiles();
	void writeMapDelayed();
	void writeMapQueued();
	void writeMap();

	void readLocations();
	void writeLocations();
	void writeLocationsQueued();
	void writeLocationsDelayed();

	void readPrefs();
	void writePrefs();
	void writePrefsDelayed();

	std::unique_ptr<Main::SessionSettings> readSessionSettings();
	void writeSessionSettings(Main::SessionSettings *stored);

	std::unique_ptr<MTP::Config> readMtpConfig();
	void readMtpData();
	std::unique_ptr<Main::SessionSettings> applyReadContext(
		details::ReadSettingsContext &&context);

	void readDraftCursors(PeerId peerId, Data::HistoryDrafts &map);
	void readDraftCursorsLegacy(
		PeerId peerId,
		details::FileReadDescriptor &draft,
		quint64 draftPeerSerialized,
		Data::HistoryDrafts &map);
	using DraftPart = Storage::DraftPart;
	[[nodiscard]] bool writeDraftFile(
		PeerId peer,
		DraftPart part,
		details::EncryptedDescriptor &data);
	[[nodiscard]] bool readDraftFile(
		PeerId peer,
		DraftPart part,
		details::FileReadDescriptor &data);
	[[nodiscard]] bool clearDraftFile(PeerId peer, DraftPart part);
	void clearDraftCursors(PeerId peerId);
	void readDraftsWithCursorsLegacy(
		not_null<History*> history,
		details::FileReadDescriptor &draft,
		quint64 draftPeerSerialized);

	void writeStickerSet(
		QDataStream &stream,
		const Data::StickersSet &set);
	template <typename CheckSet>
	void writeStickerSets(
		FileKey &stickersKey,
		CheckSet checkSet,
		const Data::StickersSetsOrder &order);
	void readStickerSets(
		FileKey &stickersKey,
		Data::StickersSetsOrder *outOrder = nullptr,
		Data::StickersSetFlags readingFlags = 0,
		Fn<void()> done = nullptr);
	struct StickerSetsRead;
	void readStickerSetsPart(std::unique_ptr<StickerSetsRead> read);
	void importOldRecentStickers();

	void readTrustedPeers();
	void writeTrustedPeers();

	[[nodiscard]] SecretChatContext &secretContext();
	[[nodiscard]] SecretTask<> applySecretChatOpening(
		SecretChatOpening result);
	void updateSecretChatIndex(SecretChatIndex index);
	void resetSecretChatState(bool logout);
	[[nodiscard]] SecretTask<bool> ensureSecretChatStorage();
	[[nodiscard]] bool queueSecretDraft(
		SecretChatId id,
		DraftPart part,
		QByteArray data);
	void readMediaLastPlaybackPositions();
	void writeMediaLastPlaybackPositions();

	void saveRecentHashtags(RecentHashtagPack &recent, const QString &text);
	void removeRecentHashtag(RecentHashtagPack &recent, const QString &tag);

	template <typename Type>
	void writePrefImpl(std::string_view key, Type value);

	template <typename Type>
	[[nodiscard]] std::optional<Type> readPrefImpl(std::string_view key);

	void writePrefGeneric(std::string_view key, const QByteArray &value);
	[[nodiscard]] std::optional<QByteArray> readPrefGeneric(
		std::string_view key);

	const not_null<Main::Account*> _owner;
	const QString _dataName;
	const FileKey _dataNameKey = 0;
	const QString _basePath;
	const QString _tempPath;
	const QString _databasePath;

	MTP::AuthKeyPtr _localKey;

	std::unique_ptr<VoiceDrafts> _voiceDrafts;
	base::flat_map<PeerId, FileKey> _draftsMap;
	base::flat_map<PeerId, FileKey> _draftCursorsMap;
	base::flat_map<PeerId, bool> _draftsNotReadMap;
	base::flat_map<
		not_null<History*>,
		base::flat_map<Data::DraftKey, MessageDraftSource>> _draftSources;
	base::flat_map<PeerId, FileKey> _botStoragesMap;
	base::flat_map<PeerId, bool> _botStoragesNotReadMap;

	bool _secretLogoutScheduled = false;
	std::unique_ptr<SecretChatContext> _secretContext;
	bool _secretChatInitialized = false;
	bool _secretChatExisting = false;
	bool _secretChatTransaction = false;
	bool _secretChatRollback = false;
	rpl::event_stream<SecretChatDeadline> _secretChatDeadlines;
	std::vector<SecretChatDeadline> _pendingDeadlines;
	bool _secretChatRefreshIndex = false;
	bool _secretChatRefreshDeletions = false;
	SecretChatsProtection _secretChatProtection
		= SecretChatsProtection::Locked;
	SecretChatDeletionState _secretChatDeletions;
	base::flat_map<SecretChatId, SecretChatStorage> _secretChatsMap;
	base::flat_map<int32, bool> _secretChatsTombstones;
	QByteArray _secretChatsDhVerified;

	QMultiMap<MediaKey, Core::FileLocation> _fileLocations;
	QMap<QString, QPair<MediaKey, Core::FileLocation>> _fileLocationPairs;
	QMap<MediaKey, MediaKey> _fileLocationAliases;

	QByteArray _downloadsSerialized;
	Fn<std::optional<QByteArray>()> _downloadsSerialize;

	FileKey _prefsKey = 0;
	FileKey _locationsKey = 0;
	FileKey _trustedPeersKey = 0;
	base::flat_map<
		FileKey,
		std::unique_ptr<details::FileReadDescriptor>> _preloadedStickerSets;
	FileKey _installedStickersKey = 0;
	FileKey _readingFeatured = 0;
	FileKey _featuredStickersKey = 0;
	FileKey _recentStickersKey = 0;
	FileKey _favedStickersKey = 0;
	FileKey _archivedStickersKey = 0;
	FileKey _archivedMasksKey = 0;
	FileKey _savedGifsKey = 0;
	FileKey _recentStickersKeyOld = 0;
	FileKey _legacyBackgroundKeyDay = 0;
	FileKey _legacyBackgroundKeyNight = 0;
	FileKey _settingsKey = 0;
	FileKey _recentHashtagsAndBotsKey = 0;
	FileKey _exportSettingsKey = 0;
	FileKey _installedMasksKey = 0;
	FileKey _recentMasksKey = 0;
	FileKey _installedCustomEmojiKey = 0;
	FileKey _featuredCustomEmojiKey = 0;
	FileKey _archivedCustomEmojiKey = 0;
	FileKey _searchSuggestionsKey = 0;
	FileKey _roundPlaceholderKey = 0;
	FileKey _inlineBotsDownloadsKey = 0;
	FileKey _mediaLastPlaybackPositionsKey = 0;
	FileKey _giftMarketAttributesKey = 0;
	base::flat_map<QString, FileKey> _walletEngineStoragesMap;
	bool _secretChatsIndexUnreadable = false;
	bool _secretChatDatabaseVersionUnsupported = false;
	bool _secretChatResetAllowed = false;
	SecretChatRecovery _secretChatRecovery = SecretChatRecovery::None;

	int32 _secretChatsQts = -1;

	qint64 _cacheTotalSizeLimit = 0;
	qint64 _cacheBigFileTotalSizeLimit = 0;
	qint32 _cacheTotalTimeLimit = 0;
	qint32 _cacheBigFileTotalTimeLimit = 0;

	base::flat_map<PeerId, base::flags<PeerTrustFlag>> _trustedPeers;
	base::flat_map<PeerId, int> _trustedPayPerMessage;
	bool _trustedPeersRead = false;
	bool _readingUserSettings = false;
	bool _recentHashtagsAndBotsWereRead = false;
	bool _searchSuggestionsRead = false;
	bool _inlineBotsDownloadsRead = false;
	bool _mediaLastPlaybackPositionsRead = false;

	std::vector<std::pair<DocumentId, crl::time>> _mediaLastPlaybackPosition;
	RecentHashtagPack _recentSentHashtags;
	RecentHashtagPack _recentSearchHashtags;

	Webview::StorageId _webviewStorageIdBots;
	Webview::StorageId _webviewStorageIdOther;

	base::flat_map<QByteArray, QByteArray> _prefs;

	int _oldMapVersion = 0;

	base::Timer _writeMapTimer;
	base::Timer _writePrefsTimer;
	base::Timer _writeLocationsTimer;
	base::Timer _writeSearchSuggestionsTimer;
	bool _mapChanged = false;
	bool _prefsChanged = false;
	bool _locationsChanged = false;

	QImage _roundPlaceholder;

};

[[nodiscard]] Webview::StorageId TonSiteStorageId();

} // namespace Storage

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
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_account_secret_chat_delete.h"
#include "storage/storage_account_secret_chat_file_history.h"
#include "storage/storage_account_secret_chat_file_search.h"
#include "webview/webview_common.h"

class History;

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
struct SecretChatLogOp;
class SecretChatLog;
class SecretChatMasterKey;
} // namespace details

class EncryptionKey;
class VoiceDrafts;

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

	[[nodiscard]] std::vector<SecretChatId> secretChatsIds() const;

	enum class SecretChatsProtection {
		NotReady,
		OsKeystore,
		Passcode,
		Locked,
	};
	[[nodiscard]] SecretChatsProtection secretChatsProtection();

	[[nodiscard]] bool secretChatsAddPasscodeWrapper(
		const QByteArray &currentSecret,
		const QByteArray &newSecret);
	[[nodiscard]] bool secretChatsRefreshWrappers(
		const QByteArray &passcodeSecret);
	[[nodiscard]] bool secretChatsAddOsKeystoreWrapper(
		const QByteArray &currentSecret,
		bool &added);
	[[nodiscard]] bool secretChatsDropOsKeystoreWrapper(
		const QByteArray &currentSecret);
	[[nodiscard]] bool secretChatsRequiresPasscode() const;
	void retrySecretChatMaster();

	struct SecretChatKeysRead {
		details::
			FileReadStatus status = details::
			FileReadStatus::
			Missing;
		QByteArray keys;
		QByteArray snapshot;
		quint64 generation = 0;
		FileKey mediaCache = 0;
	};

	[[nodiscard]] int32 secretChatsQts() const {
		return _secretChatsQts;
	}
	void writeSecretChatsQts(int32 qts);
	[[nodiscard]] bool writeSecretChatState(
		SecretChatId id,
		const QByteArray &serialized);
	[[nodiscard]] details::FileReadResult readSecretChatState(
		SecretChatId id) const;

	[[nodiscard]] std::optional<quint64> writeSecretChatKeys(
		SecretChatId id,
		const QByteArray &keys,
		const QByteArray &stateSnapshot);
	[[nodiscard]] SecretChatKeysRead readSecretChatKeys(
		SecretChatId id);
	[[nodiscard]] bool writeSecretChatMediaCacheKey(SecretChatId id);

	[[nodiscard]] std::vector<QByteArray> readSecretChatHeads(
		SecretChatId id);
	void replaceSecretChatHeads(
		SecretChatId id,
		const std::vector<QByteArray> &heads);
	[[nodiscard]] bool writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head);
	[[nodiscard]] auto writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		const QByteArray &payload,
		bool update)
		-> std::optional<details::SecretChatLogLocation>;
	[[nodiscard]] std::vector<QByteArray> readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<
			std::pair<
				int64,
				details::SecretChatLogLocation>> &requests);
	using SecretChatHistoryEntry = Storage::SecretChatHistoryEntry;
	[[nodiscard]] auto readSecretChatHistoryEntries(SecretChatId id)
		-> std::vector<SecretChatHistoryEntry>;
	[[nodiscard]] bool loadSecretChatDeletions();
	[[nodiscard]] DeletionResult beginSecretChatDeletion(
		details::PendingDeletion request);
	[[nodiscard]] DeletionResult retrySecretChatDeletion();
	[[nodiscard]] DeletionHistoryRelocations
		restoreSecretChatDeletionLocations(
		SecretChatId id);
	[[nodiscard]] DeletionResult secretChatDeletionProgress(
		const details::DeletionToken &token) const;
	[[nodiscard]] bool secretChatDeletionPending() const;
	[[nodiscard]] bool secretChatRecordDenied(
		SecretChatId id,
		int64 msgId);
	[[nodiscard]] std::vector<
		details::PendingDeletion> secretChatDeletions(
		SecretChatId id) const;
	[[nodiscard]] bool removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] bool clearSecretChatHistory(SecretChatId id);
	[[nodiscard]] bool secretChatHistoryUnavailable(SecretChatId id);
	[[nodiscard]] auto compactSecretChatHistory(
		SecretChatId id)
		-> std::vector<details::SecretChatLogEntry>;

	using SecretChatSearchSlot = Storage::SecretChatSearchSlot;

	using SecretChatSearchEntry = details::SecretChatLogEntry;

	struct SecretChatSearchLoad {
		crl::time keys = 0;
		crl::time replay = 0;
		int entries = 0;
		int64 frames = 0;
		int64 records = 0;
	};

	[[nodiscard]] bool writeSecretChatSearchSlot(
		SecretChatId id,
		int64 msgId,
		const QByteArray &slot);
	[[nodiscard]] std::vector<char> writeSecretChatSearchSlots(
		SecretChatId id,
		const std::vector<SecretChatSearchSlot> &slots);
	[[nodiscard]] bool compactSecretChatSearch(SecretChatId id);
	[[nodiscard]] QString replaySecretChatHistoryFileForTest(
		SecretChatId id,
		const QString &source);
	[[nodiscard]] auto readSecretChatSearchEntries(
		SecretChatId id,
		SecretChatSearchLoad *load = nullptr)
		-> std::vector<details::SecretChatLogEntry>;
	[[nodiscard]] int openSecretChatSearchSlots(
		SecretChatId id,
		const std::vector<details::SecretChatLogEntry> &entries,
		int from,
		int count,
		std::vector<SecretChatSearchSlot> *result);
	void clearSecretChatSearch(SecretChatId id);
	[[nodiscard]] QString secretChatSearchPath(SecretChatId id) const;

	[[nodiscard]] bool writeSecretChatOutbox(
		SecretChatId id,
		const details::SecretChatLogOp &op);
	[[nodiscard]] std::vector<QByteArray> readSecretChatOutbox(
		SecretChatId id);
	void removeSecretChat(SecretChatId id);

	[[nodiscard]] QString secretChatMediaCachePath(SecretChatId id);
	[[nodiscard]] EncryptionKey secretChatMediaCacheKey(SecretChatId id);

	[[nodiscard]] auto secretChatTombstones() const
		-> const base::flat_map<int32, bool> & {
		return _secretChatsTombstones;
	}
	void addSecretChatTombstone(int32 rawId, bool deleteHistory);
	void removeSecretChatTombstone(int32 rawId);

	[[nodiscard]] QByteArray secretChatsDhVerified() const {
		return _secretChatsDhVerified;
	}
	void setSecretChatsDhVerified(const QByteArray &hash);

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

	void reset();

private:
	static constexpr auto kStickersVersionTag = quint32(-1);
	static constexpr auto kDefaultStickerInstallDate = TimeId(1);
	static constexpr auto kGiftMarketAttributesKeyPref
		= "gift_market_attributes_key"_cs;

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

	bool readSecretChats();
	void writeSecretChatsIndex();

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

	struct SecretChatKeys {
		FileKey state = 0;
		FileKey historyLog = 0;
		FileKey outboxLog = 0;
		FileKey keysFile = 0;
		FileKey mediaCache = 0;
	};
	[[nodiscard]] SecretChatKeys &ensureSecretChatEntry(SecretChatId id);
	[[nodiscard]] details::SecretChatLog *secretChatLog(
		SecretChatId id,
		SecretChatKeys &keys);
	[[nodiscard]] details::SecretChatLog *secretChatOutboxLog(
		SecretChatId id,
		SecretChatKeys &keys);
	[[nodiscard]] details::SecretChatLog *secretChatHeadsLog(
		SecretChatId id,
		SecretChatKeys &keys);
	[[nodiscard]] details::SecretChatLog *secretChatRecordKeysLog(
		SecretChatId id,
		SecretChatKeys &keys);
	[[nodiscard]] static EncryptionKey secretChatLogContainerKey(
		details::SecretChatMasterKey &master,
		const QByteArray &role);
	[[nodiscard]] details::SecretChatLog *secretChatSearchLog(
		SecretChatId id,
		SecretChatKeys &keys);
	[[nodiscard]] base::flat_map<int64, QByteArray> &secretChatRecordKeys(
		SecretChatId id,
		SecretChatKeys &keys);

	SecretChatDeletionState _secretChatDeletions;
	[[nodiscard]] bool publishSecretChatDeletions(
		std::optional<details::DeletionToken> retire = std::nullopt);
	[[nodiscard]] bool removeSecretChatDeletionSlice(
		const details::PendingDeletion &request,
		size_t from,
		size_t till);
	base::flat_map<SecretChatId, SecretChatKeys> _secretChatsMap;
	base::flat_map<SecretChatId, QByteArray> _secretChatKeysWritten;
	base::flat_map<SecretChatId, QByteArray> _secretChatKeysSnapshot;
	base::flat_map<SecretChatId, quint64> _secretChatKeysGeneration;
	std::unique_ptr<details::SecretChatMasterKey> _secretChatMaster;
	bool _secretChatMasterTried = false;
	bool ensureSecretChatMaster();
	base::flat_map<
		SecretChatId,
		std::unique_ptr<details::SecretChatLog>> _secretChatLogs;
	base::flat_map<
		SecretChatId,
		std::unique_ptr<
			details::SecretChatLog>> _secretChatOutboxLogs;
	base::flat_map<
		SecretChatId,
		std::unique_ptr<details::SecretChatLog>> _secretChatHeadsLogs;
	base::flat_map<
		SecretChatId,
		std::unique_ptr<
			details::SecretChatLog>> _secretChatRecordKeysLogs;
	base::flat_map<
		SecretChatId,
		std::unique_ptr<
			details::SecretChatLog>> _secretChatSearchLogs;
	base::flat_map<SecretChatId, base::flat_map<int64, QByteArray>>
		_secretChatRecordKeys;
	base::flat_set<SecretChatId> _secretChatRecordKeysLoaded;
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
	FileKey _secretChatsIndexKey = 0;
	bool _secretChatsIndexUnreadable = false;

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

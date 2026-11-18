/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "mtproto/sender.h"
#include "secret_chats/secret_chats_chat_media.h"
#include "secret_chats/secret_chats_chat_search.h"
#include "secret_chats/secret_chats_chat_window.h"
#include "secret_chats/secret_chats_deletion.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_search.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_log.h"

class History;
class HistoryItem;
class UserData;
class DocumentData;
class SecretChatData;
struct TextWithEntities;

namespace Api {
struct RemoteFileInfo;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace MTP {
class Error;
} // namespace MTP

namespace SecretChats {

class Instance;
struct DhConfig;

class Chat final : public base::has_weak_ptr {
public:
	static constexpr auto kFullMaterializeLimit = 2000;

	using WindowBounds = SecretChats::WindowBounds;

	Chat(not_null<Instance*> owner, ChatState &&state);
	~Chat();

	[[nodiscard]] SecretChatId id() const {
		return secretChatIdFromRawId(_state.rawId);
	}
	[[nodiscard]] int32 rawId() const {
		return _state.rawId;
	}
	[[nodiscard]] const ChatState &state() const {
		return _state;
	}
	[[nodiscard]] not_null<SecretChatData*> peer() const {
		return _peer;
	}
	[[nodiscard]] not_null<UserData*> user() const;

	void resume();
	void showInChatList();
	void notifyNameChanged();
	void refreshServiceMessages();
	void captureUserSnapshot();
	void ensureUserLoaded();
	void captureNotifySettings();
	void captureFolder();
	void capturePinned();
	void captureFilterPins();
	void restoreFilterPins();

	void sendRequest();
	void sendAccept();
	void apply(const MTPEncryptedChat &chat);
	void discard(bool deleteHistory);
	void abortLostUpdates();

	void sendText(const TextWithEntities &text, MsgId replyTo);
	[[nodiscard]] std::optional<FullMsgId> sendFile(
		uint64 fileId,
		const FileSecret &secret,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MTPMessageMedia &previewMedia,
		DocumentData *previewDocument,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride);
	void sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info);
	void failUploadedFile(int64 msgId);
	void sendSticker(
		not_null<DocumentData*> document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo);
	Storage::DeletionResult deleteMessages(
		const std::vector<int64> &msgIds);
	void applyDeletionRelocations(
		const Storage::DeletionHistoryRelocations &relocations);
	[[nodiscard]] bool sendDeletionAction(
		const QVector<MTPlong> &randomIds);
	bool flushHistory(bool revoke);
	void setTTL(int32 ttl);
	void initiateRekey();
	void wipeSecrets();

	InboundAdmission handleEncrypted(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file);

	void readHistory();
	void readHistoryTill(not_null<HistoryItem*> till);
	void ensureFullyMaterialized();
	void materializeAround(MsgId around, int before, int after);
	[[nodiscard]] WindowBounds materializedWindow() const {
		return { _windowLo, _windowHi };
	}
	[[nodiscard]] int recordIndexByMsgId(MsgId around) const;
	[[nodiscard]] MsgId firstUnreadMsgId() const;
	void openTimedMedia(MsgId msgId);
	[[nodiscard]] bool mediaCovered(MsgId msgId) const;
	[[nodiscard]] int32 mediaTtl(MsgId msgId) const;
	[[nodiscard]] const std::vector<HistoryRecord> &records() const {
		return _history;
	}
	[[nodiscard]] QString recordText(MsgId msgId);
	[[nodiscard]] bool recordAccessible(MsgId msgId) const;
	void loadAllPayloadsForTest();
	void unloadAllPayloadsForTest();
	[[nodiscard]] const std::vector<OutboxOp> &outboxOps() const {
		return _state.outbox;
	}

	void applyMessagesRead(TimeId maxDate);

	struct SearchResult {
		int total = 0;
		std::vector<int64> ids;
	};
	struct SearchStats {
		int slots = 0;
		int candidates = 0;
		int payloadReads = 0;
		int verified = 0;
		int unindexed = 0;
		int fullLoads = 0;
		crl::time elapsed = 0;
	};
	struct SearchLoadStats {
		crl::time keys = 0;
		crl::time replay = 0;
		crl::time sort = 0;
		crl::time open = 0;
		crl::time deserialize = 0;
		int entries = 0;
		int opened = 0;
		int64 frames = 0;
		int64 records = 0;
	};
	[[nodiscard]] SearchResult searchLocal(
		const QString &query,
		MsgId below,
		int limit);
	[[nodiscard]] const SearchStats &lastSearchStats() const {
		return _lastSearchStats;
	}
	[[nodiscard]] const SearchLoadStats &searchLoadStats() const {
		return _searchLoadStats;
	}
	[[nodiscard]] crl::time searchLoadTotal() const;
	[[nodiscard]] bool searchLoadDone() const {
		return _searchLoadDone;
	}
	// Diagnostics for test hooks; the sketch never exposes text.
	[[nodiscard]] QString searchSlotInfo(MsgId msgId) const;
	[[nodiscard]] int searchSlotCount() const {
		return int(_searchSlots.size());
	}
	[[nodiscard]] int searchUnindexedCount() const;
	void loadSearchIndexForTest() {
		ensureSearchSlots();
		while (_searchSlotsLoaded && !_searchLoadDone) {
			processSearchLoadChunk();
		}
	}
	void wipeSearchCache() {
		wipeSearchSlots();
	}
	[[nodiscard]] bool searchSlotsLoadedForTest() const {
		return _searchSlotsLoaded;
	}
	void clearSearchCacheForTest() {
		invalidateSearchCache();
	}

	void sendTyping(bool typing);

	void applyTyping();

	void injectViaBotForTest(
		const QString &botName,
		const QString &text,
		int32 ttl = 0);

private:
	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<History*> history() const;

	[[nodiscard]] int xIn() const {
		return _state.out ? 0 : 1;
	}
	[[nodiscard]] int32 entityLayer() const {
		return std::max(_state.hisLayer, 73);
	}
	[[nodiscard]] MTPInputEncryptedChat inputChat() const;
	[[nodiscard]] uint64 allocateRandomId() const;

	void applyWaiting(const MTPDencryptedChatWaiting &data);
	void applyReady(const MTPDencryptedChat &data);
	void applyDiscarded(const MTPDencryptedChatDiscarded &data);
	void becomeReady();
	void markClosed();
	void failAndDiscard(const QString &reason);
	void sendDiscard();
	void checkStillExists();
	void clearHandshake();
	void wipeKeys();
	void clearRekey();
	bool persist();
	void syncPeer();
	void registerChatListEntry();
	void setupLocalEntry(not_null<History*> history);
	void restoreNotifySettings();

	void sendNotifyLayer();
	bool sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action);

	void maybeRekey();
	void continueRekeyInitiation(
		const DhConfig &config,
		bytes::const_span random);
	void rememberDhParams(const DhConfig &config);
	void applyRekeyAccept(
		int64 exchangeId,
		const QByteArray &gb,
		uint64 fingerprint);
	void applyRekeyRequest(int64 exchangeId, const QByteArray &ga);
	void acceptRekeyReusingExponent(
		int64 exchangeId,
		const QByteArray &ga);
	void applyRekeyAbort(int64 exchangeId);
	void continueRekeyAccept();
	void acceptRekeyWith(
		const DhConfig &config,
		bytes::const_span random);
	void applyRekeyCommit(int64 exchangeId, uint64 fingerprint);
	void maybeSendNoop();
	void abortRekey(const QString &reason);
	void adoptRekeyKey();
	void finishRekeyCommit();

	bool enqueueAndSend(OutboxOp &&op);
	void dropUnsentOp();
	void sendOp(const OutboxOp &op);
	void resendUnsent();
	void applySent(uint64 randomId, TimeId date);
	void applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file);
	void failSent(uint64 randomId, const MTP::Error &error);
	[[nodiscard]] OutboxOp *opByRandomId(uint64 randomId);
	[[nodiscard]] HistoryItem *outboxItem(const OutboxOp &op) const;
	void wipeOutbox();
	void wipePendingUploads();

	void enqueueUploadedFile(
		int64 msgId,
		const PendingUpload &pending,
		const Api::RemoteFileInfo &info);
	void forgetPendingUpload(int64 msgId);
	void dropSendingMedia(int64 msgId);

	struct Decrypted {
		QByteArray object;
		int version = 2;
	};

	struct ParkedEnvelope {
		QByteArray data;
		TimeId date = 0;
		EnvelopeFile file;
	};

	InboundAdmission processEnvelope(
		ParkedEnvelope &&envelope,
		bool allowPark);
	[[nodiscard]] std::optional<Decrypted> tryDecrypt(
		const QByteArray &key,
		bytes::const_span sealed) const;
	void retryUnknownKeyParked();
	void maybeDropOldKey();
	void processParked();
	InboundAdmission handleDecrypted(
		QByteArray object,
		TimeId date,
		int version,
		const EnvelopeFile &file,
		uint64 keyFingerprint,
		bytes::const_span sealed);
	[[nodiscard]] bool decryptPending(PendingInbound &message) const;
	InboundAdmission processInbound(PendingInbound &&message);
	void drainPendingInbound();
	[[nodiscard]] bool applyInbound(const PendingInbound &message);
	[[nodiscard]] bool applyInboundMessage(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		const SecretApi::MTPDecryptedMessageMedia *media,
		uint64 groupedId,
		uint64 replyToRandomId);
	[[nodiscard]] bool applyInboundText(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 replyToRandomId);
	[[nodiscard]] bool applyInboundMedia(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		const SecretApi::MTPDecryptedMessageMedia &media,
		uint64 groupedId,
		uint64 replyToRandomId);
	bool applyInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	[[nodiscard]] bool hasSeenRandomId(uint64 randomId) const;
	bool rememberRandomId(uint64 randomId);
	Storage::DeletionResult applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		std::optional<
			Storage::details::InboundDeletionWitness> witness =
			std::nullopt);
	Storage::DeletionResult deleteRecords(
		std::vector<Storage::details::DeletionTarget> targets,
		Storage::details::DeletionOrigin origin,
		std::optional<
			Storage::details::InboundDeletionWitness> witness);
	void scrubDeletedRecords(
		const std::vector<Storage::details::DeletionTarget> &targets);
	void applyContentRead(const QVector<MTPlong> &randomIds);
	void applyFlushHistory();
	[[nodiscard]] bool clearMaterializedHistory();
	[[nodiscard]] HistoryItem *itemByRandomId(uint64 randomId) const;
	void rememberItem(uint64 randomId, int64 msgId);
	[[nodiscard]] uint64 replyRandomIdFor(MsgId replyTo) const;
	[[nodiscard]] FullReplyTo recordReplyTo(
		const HistoryRecord &record) const;

	[[nodiscard]] bool addTextMessage(
		int64 msgId,
		uint64 randomId,
		bool out,
		bool unread,
		int32 ttl,
		TimeId date,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 replyToRandomId);
	[[nodiscard]] bool addMediaMessage(
		int64 msgId,
		uint64 randomId,
		bool out,
		bool unread,
		int32 ttl,
		TimeId date,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const EnvelopeFile &file,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 groupedId,
		uint64 replyToRandomId);
	[[nodiscard]] HistoryItem *createMaterializedMediaItem(
		const HistoryRecord &record);
	void applyTTL(bool out, int32 ttl, TimeId date);
	void addTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date);
	[[nodiscard]] HistoryItem *createTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date);
	void showTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date);
	[[nodiscard]] QString ttlChangeText(bool out, int32 ttl) const;
	void addScreenshotMessage(int64 msgId, TimeId date);
	[[nodiscard]] HistoryItem *createScreenshotMessage(
		int64 msgId,
		TimeId date);
	void showScreenshotMessage(int64 msgId, TimeId date);
	void startDestroyCountdown(HistoryRecord &record, TimeId destroyAt);
	[[nodiscard]] bool isCovered(const HistoryRecord &record) const;
	[[nodiscard]] bool countdownOnOpen(const HistoryRecord &record) const;
	[[nodiscard]] bool peerReportsOpen(const HistoryRecord &record) const;
	void scrubRecordMedia(const HistoryRecord &record);
	void eraseRecordAt(int index);
	void dropRecordOfRemovedItem(int64 msgId);
	void loadHistoryRecords(
		const Storage::DeletionHistoryRelocations &relocations);
	void compactPayloadLog();
	void normalizeUnread();
	void updateUnreadFlags();
	void ensurePayloadAt(int index);
	void ensurePayloads(int from, int till);
	void ensurePayloadsAt(const std::vector<int> &indexes);
	void applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads);

	void ensureSearchSlots();
	void startSearchLoad();
	void processSearchLoadChunk();
	void finishSearchLoad();
	void clearSearchLoad();
	void scheduleSearchBackfill();
	void backfillSearchSlotsChunk();
	void writeSearchSlot(const HistoryRecord &record);
	void clearSearchSlotsLocal();
	void updateSearchSlot(int64 msgId, const Search::Slot &slot);
	void dropSearchSlot(int64 msgId);
	[[nodiscard]] const Search::Slot *findSearchSlot(int64 msgId) const;
	[[nodiscard]] bool searchSlotMissing(int64 msgId) const;
	void wipeSearchSlots();
	void buildSearchCache(const QString &trimmed, const QString &folded);
	void invalidateSearchCache();
	void unloadPayloadAt(int index);
	void unloadPayloads();
	void unloadPayloadOutside(int from, int till);
	[[nodiscard]] bool writeHead(const HistoryRecord &record);
	void writeRecord(HistoryRecord &record, bool updatePayload);
	void removeRecordStorage(int64 msgId);
	void indexRandomIds();
	[[nodiscard]] const HistoryRecord *newestInboundRecord() const;
	[[nodiscard]] HistoryItem *createMaterializedItem(
		const HistoryRecord &record);
	void materializeRecord(const HistoryRecord &record);
	void materializeNewRecord(const HistoryRecord &record);
	void materializeOlderRange(int from, int tillExclusive);
	void refreshWindowReplies();
	void materializeStartupItems();
	[[nodiscard]] bool arrivalWindowed() const;
	void materializeFullHistory();
	void ensurePreviewMaterialized();
	void dematerializeHistory();
	void updateWindow(int from, int till);
	void buildWindow(int from, int till);
	void rematerializeSuffix(int suffix);
	[[nodiscard]] bool itemExistsAt(int index) const;
	[[nodiscard]] int materializedSuffixLo() const;
	void materializeArrived(int index);
	void registerArrivedIndex(int index);
	void addLocalFileItem(
		HistoryRecord &record,
		const TextWithEntities &caption,
		const MTPMessageMedia &previewMedia,
		DocumentData *previewDocument);
	void trimMaterializedSuffix();
	void destroyRange(int from, int tillExclusive);
	void scheduleTtlCheck();
	void destroyExpiredRecords();
	void applyHistoryCounts();
	void restoreOutbox();
	[[nodiscard]] bool logAppend(HistoryRecord &record);
	void logUpdate(const HistoryRecord &record);
	void logUpdatePayload(HistoryRecord &record);
	void logRemove(int64 msgId);
	[[nodiscard]] bool logClear();
	[[nodiscard]] bool outboxLogAppend(const OutboxOp &op);
	void outboxLogUpdate(const OutboxOp &op);
	void outboxLogRemove(uint64 randomId);
	void outboxLogClear();
	void readUpToDate(TimeId maxDate, MsgId tillId);
	void ackHisInSeqNo(int32 hisInSeqNo);
	void requestResend(int32 fromRaw, int32 tillRaw);
	void serveResend(int32 startWire, int32 endWire);
	void maybeServeEarlyResend(const PendingInbound &message);

	const not_null<Instance*> _owner;
	MTP::Sender _api;
	ChatState _state;
	SecretChatData *_peer = nullptr;
	bool _rekeyConfigPending = false;

	base::flat_map<uint64, int> _sendRetries;

	crl::time _resendWindowStart = 0;
	int _resendServedInWindow = 0;

	std::vector<ParkedEnvelope> _parkedEnvelopes;
	std::vector<ParkedEnvelope> _unknownKeyParked;

	base::flat_set<uint64> _seenRandomIds;
	base::flat_set<uint64> _olderSeenRandomIds;

	base::flat_map<uint64, int64> _randomIdToMsgId;

	std::vector<HistoryRecord> _history;
	bool _filterPinsRestored = false;
	bool _fullyMaterialized = false;
	bool _dematerializing = false;
	int _windowLo = -1;
	int _windowHi = -1;
	bool _materializing = false;
	base::Timer _ttlTimer;

	struct SearchCache {
		QString folded;
		std::vector<int64> matches;
		bool valid = false;
	};
	std::vector<SearchSlotEntry> _searchSlots;
	SearchCache _searchCache;
	SearchStats _lastSearchStats;
	SearchLoadStats _searchLoadStats;
	std::vector<Storage::details::SecretChatLogEntry> _searchPending;
	base::Timer _searchLoadTimer;
	base::Timer _searchBackfillTimer;
	bool _searchSlotsLoaded = false;
	bool _searchLoadDone = false;
	int _searchPendingIndex = 0;
	bool _searchBackfillDone = false;
	int _searchBackfillIndex = -1;

	base::flat_map<int64, PendingUpload> _pendingUploads;

	TimeId _readTillDate = 0;

	rpl::lifetime _lifetime;

};

} // namespace SecretChats

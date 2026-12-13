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
#include "data/data_messages.h"
#include "mtproto/sender.h"
#include "secret_chats/secret_chats_chat_history.h"
#include "secret_chats/secret_chats_chat_media.h"
#include "secret_chats/secret_chats_chat_window.h"
#include "secret_chats/secret_chats_delete.h"
#include "secret_chats/secret_chats_deletion.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_records.h"

namespace Core::SecretChatsSelftests {
struct Access;
} // namespace Core::SecretChatsSelftests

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
struct MaterializedMedia;

class Chat final : public base::has_weak_ptr {
public:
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
	bool retryStorageOperations();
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
	bool applyDiscarded(bool deleteHistory, bool notifyServer = false);
	void discard(bool deleteHistory);

	[[nodiscard]] bool sendText(TextWithEntities text, MsgId replyTo);
	[[nodiscard]] std::optional<FullMsgId> sendFile(
		uint64 fileId,
		const FileSecret &secret,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MaterializedMedia &preview,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride);
	void rememberVerifiedSticker(
		Storage::details::DeletionTarget target,
		not_null<DocumentData*> document,
		const QString &shortName);
	void sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info);
	void failUploadedFile(int64 msgId);
	void sendSticker(
		not_null<DocumentData*> document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo);
	Storage::DeletionResult deleteMessages(
		const std::vector<int64> &msgIds);
	[[nodiscard]] bool sendDeletionAction(
		const Storage::details::PendingDeletion &request);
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
	Data::MessagesSlice materializeAround(
		MsgId around, int before, int after);
	[[nodiscard]] WindowBounds materializedWindow() const;
	[[nodiscard]] int recordIndexByMsgId(MsgId around) const;
	[[nodiscard]] MsgId firstUnreadMsgId() const;
	bool openTimedMedia(MsgId msgId);
	[[nodiscard]] bool mediaCovered(MsgId msgId) const;
	[[nodiscard]] int32 mediaTtl(MsgId msgId) const;
	[[nodiscard]] std::vector<HistoryRecord> records() const;
	[[nodiscard]] int cachedHistoryHeads() const {
		return int(_history.size());
	}
	[[nodiscard]] bool replacingHistoryWindow() const {
		return _replacingHistoryWindow;
	}
	[[nodiscard]] int totalHistoryCount() const;
	[[nodiscard]] bool recordMatches(int64 msgId, uint64 randomId) const;
	using RecordPreview = SecretChats::RecordPreview;
	[[nodiscard]] std::vector<RecordPreview> recordPreviews(
		const std::vector<MsgId> &msgIds);
	[[nodiscard]] bool recordAccessible(MsgId msgId) const;
	[[nodiscard]] std::optional<FileSecret> readFileSecret(
		Storage::details::DeletionTarget target,
		uint64 remoteId) const;
	void loadAllPayloadsForTest();
	void unloadAllPayloadsForTest();
	[[nodiscard]] QByteArray outboxWrapper(const OutboxOp &op) const;
	[[nodiscard]] const std::vector<OutboxOp> &outboxOps() const {
		return _state.outbox;
	}

	void applyMessagesRead(TimeId maxDate, TimeId readAt);

	using SearchResult = Storage::details::SecretChatDatabase::SearchPage;
	[[nodiscard]] SearchResult searchLocal(
		const QString &query,
		MsgId below,
		int limit,
			const void *searchOwner = nullptr);
	void wipeSearchCache() {
		invalidateSearchCache();
	}

	void sendTyping(bool typing);

	void applyTyping();

	void injectViaBotForTest(
		const QString &botName,
		const QString &text,
		int32 ttl = 0);

private:
	friend struct Core::SecretChatsSelftests::Access;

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
	void becomeReady();
	bool closeChat(
		bool notifyServer,
		bool deleteHistory,
		bool *retryable = nullptr);
	InboundAdmission failAndDiscard(const QString &reason);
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

	bool announceLayerIfNeeded();
	bool sendNotifyLayer();
	bool sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record = nullptr,
		Fn<bool()> storeChanges = nullptr);

	void maybeRekey();
	void continueRekeyInitiation(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation);
	struct PreparedRekey {
		~PreparedRekey() {
			WipeAndClear(secret);
		}

		bool accepting = false;
		int64 exchangeId = 0;
		QByteArray publicValue;
		QByteArray secret;
		QByteArray prime;
		int g = 0;
		int version = 0;
	};
	void prepareRekey(const DhConfig &config, bytes::const_span random);
	bool commitPreparedRekey();
	bool queuePreparedRekey(const PreparedRekey &prepared);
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
	void retryRekeyConfig();
	void acceptRekeyWith(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation);
	void applyRekeyCommit(int64 exchangeId, uint64 fingerprint);
	void maybeSendNoop();
	void abortRekey(const QString &reason);
	void adoptRekeyKey();
	void finishRekeyCommit();

	[[nodiscard]] bool sendTextPart(
		const TextWithEntities &text,
		MsgId replyTo);
	bool enqueueAndSend(
		OutboxOp &&op,
		HistoryRecord *record = nullptr,
		Fn<void(HistoryRecord&)> show = nullptr,
		Fn<bool()> storeChanges = nullptr);
	using OutboxCommit = Fn<bool(Fn<bool()>)>;
	enum class OutboxError {
		Invalid,
		StorageUnavailable,
	};
	base::expected<void, OutboxError> revokeOutgoing(
		Fn<bool(const OutboxOp&)> matches,
		OutboxCommit commit);
	Storage::DeletionResult beginDeletion(
		Storage::details::PendingDeletion request,
		bool notifyPeer);
	bool clearHistory(OutboxCommit commit);
	base::expected<QByteArray, OutboxError> readOutboxWrapper(
		const OutboxOp &op) const;
	void cancelSendRequests(uint64 randomId);
	void failOutgoing(uint64 randomId);
	void dropUnsentOp();
	void sendOp(const OutboxOp &op);
	void sendOpWithWrapper(const OutboxOp &op, const QByteArray &wrapper);
	void resendUnsent();
	bool serveResendRange(int32 first, int32 last, int retryDelay);
	void deferResend(int32 first, int32 last, int delay);
	void applySent(uint64 randomId, TimeId date);
	void finishSent(uint64 randomId, std::optional<EnvelopeFile> file);
	void applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file);
	void failSent(uint64 randomId, const MTP::Error &error);
	[[nodiscard]] OutboxOp *opByRandomId(uint64 randomId);
	bool wipeOutbox();
	void cancelPendingUpload(int64 msgId);
	void cancelPendingUploads();
	void wipePendingUploads();

	void enqueueUploadedFile(
		int64 msgId,
		const PendingUpload &pending,
		const Api::RemoteFileInfo &info);
	void forgetPendingUpload(int64 msgId);
	void dropSendingMedia(int64 msgId, bool storageRemoved = false);

	struct Decrypted {
		QByteArray object;
		int version = 2;
	};

	InboundAdmission processEnvelope(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file);
	[[nodiscard]] std::optional<Decrypted> tryDecrypt(
		const QByteArray &key,
		bytes::const_span sealed) const;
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
	[[nodiscard]] bool commitInbound(
		const PendingInbound &message,
		HistoryRecord *record,
		Fn<bool()> storeChanges = nullptr);
	[[nodiscard]] bool commitInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	bool applyInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	[[nodiscard]] std::optional<bool> hasSeenRandomId(uint64 randomId) const;
	bool rememberRandomId(uint64 randomId);
	Storage::DeletionResult applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		Storage::details::InboundDeletionWitness witness);
	Storage::DeletionResult deleteRecords(
		std::vector<Storage::details::DeletionTarget> targets,
		Storage::details::DeletionOrigin origin,
		std::optional<
			Storage::details::InboundDeletionWitness> witness);
	void scrubDeletedRecords(
		const std::vector<Storage::details::DeletionTarget> &targets);
	void continueScrubDeletedRecords();
	[[nodiscard]] bool commitContentRead(
		const PendingInbound &message,
		uint64 randomId,
		const QVector<MTPlong> &randomIds);
	void historyCleared();
	[[nodiscard]] HistoryItem *itemByRandomId(uint64 randomId) const;
	void rememberItem(uint64 randomId, int64 msgId);
	[[nodiscard]] uint64 replyRandomIdFor(MsgId replyTo) const;
	[[nodiscard]] FullReplyTo recordReplyTo(
		const HistoryRecord &record) const;

	void showTextMessage(const HistoryRecord &record);
	[[nodiscard]] HistoryItem *createMaterializedMediaItem(
		const HistoryRecord &record);
	void showServiceRecord(const HistoryRecord &record);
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
	void loadHistoryRecords();
	void continueHistoryLoad();
	using HeadQuery = Storage::details::SecretChatDatabase::HeadQuery;
	using HeadFilter = Storage::details::SecretChatDatabase::HeadFilter;
	[[nodiscard]] std::optional<std::vector<HistoryRecord>> queryHeads(
		HeadQuery query) const;
	[[nodiscard]] std::optional<HistoryRecord> readHead(int64 msgId) const;
	[[nodiscard]] HistoryRecord *cachedHead(int64 msgId);
	[[nodiscard]] const HistoryRecord *cachedHead(int64 msgId) const;
	[[nodiscard]] int cacheHead(HistoryRecord record);
	[[nodiscard]] int ensureHead(int64 msgId);
	void loadAllHeadsForTest();
	void syncMaterializedHeads(const std::vector<HistoryRecord> &heads);
	void updateUnreadFlags();
	void ensurePayloadAt(int index);
	void ensurePayloads(int from, int till);
	void ensurePayloadsAt(const std::vector<int> &indexes);
	[[nodiscard]] std::vector<int> expiredRecordIndexes(TimeId now);
	void ensureExpiredMediaFile(int index);
	void ensureExpiredMediaFiles(const std::vector<int> &indexes);
	void applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads);
	[[nodiscard]] bool collectReadDeadlines(
		const std::vector<HistoryRecord> &heads,
		TimeId readAt,
		bool outbound,
		base::flat_map<int64, TimeId> &deadlines);

	void invalidateSearchCache();
	void unloadPayloadAt(int index);
	void unloadPayloads();
	[[nodiscard]] bool writeHead(const HistoryRecord &record);
	[[nodiscard]] bool writeRecord(HistoryRecord &record, bool update);
	[[nodiscard]] HistoryItem *createMaterializedItem(
		const HistoryRecord &record);
	void materializeRecord(const HistoryRecord &record);
	void materializeNewRecord(const HistoryRecord &record);
	void refreshWindowReplies();
	void materializeStartupItems();
	[[nodiscard]] bool arrivalWindowed() const;
	void ensurePreviewMaterialized();
	[[nodiscard]] bool itemExistsAt(int index) const;
	void materializeArrived(int index);
	void registerArrivedIndex(int index);
	void addLocalFileItem(
		HistoryRecord &record,
		const TextWithEntities &caption,
		const MaterializedMedia &preview);
	void scheduleTtlCheck();
	void destroyExpiredRecords();
	void applyHistoryCounts();
	[[nodiscard]] bool logAppend(HistoryRecord &record);
	void logUpdate(const HistoryRecord &record);
	[[nodiscard]] bool outboxLogAppend(const OutboxOp &op);
	[[nodiscard]] bool outboxLogUpdate(const OutboxOp &op);
	bool outboxLogRemove(uint64 randomId);
	bool outboxLogClear();
	[[nodiscard]] bool writeDeadlines(
		const base::flat_map<int64,
		TimeId> &deadlines);
	void publishDeadlines(const base::flat_map<int64, TimeId> &deadlines);
	void readUpToDate(TimeId maxDate, MsgId tillId);
	bool requestResend(int32 fromRaw, int32 tillRaw);
	bool serveResend(int32 startWire, int32 endWire);
	bool maybeServeEarlyResend(const PendingInbound &message);

	const not_null<Instance*> _owner;
	MTP::Sender _api;
	ChatState _state;
	SecretChatData *_peer = nullptr;
	std::unique_ptr<PreparedRekey> _preparedRekey;
	bool _rekeyConfigPending = false;
	uint64 _rekeyConfigGeneration = 0;
	int _rekeyConfigRetrySeconds = 0;
	int _resumeRetryDelay = 1000;
	struct PendingDiscard {
		bool deleteHistory = false;
		bool notifyServer = false;
	};
	std::optional<
		PendingDiscard> _pendingDiscard;
	base::flat_set<uint64> _pendingSendFailures;
	base::flat_set<int64> _pendingRecordRemovals;
	[[nodiscard]] bool commitProtocolState(
		Fn<bool()> operation,
		bool *retryable = nullptr);
	void afterProtocolCommit(Fn<void()> effect);
	std::vector<Fn<void()>> *_afterProtocolCommit = nullptr;

	base::flat_map<TimeId, TimeId> _pendingReadReceipts;
	base::flat_map<uint64, int> _sendRetries;
	base::flat_map<uint64, base::flat_set<mtpRequestId>> _sendRequests;
	base::flat_map<int32, int32> _deferredResends;

	crl::time _resendWindowStart = 0;
	int _resendServedInWindow = 0;

	base::flat_set<uint64> _seenRandomIds;
	base::flat_set<uint64> _olderSeenRandomIds;

	base::flat_map<uint64, int64> _randomIdToMsgId;

	std::vector<HistoryRecord> _history;
	Data::MessagesSlice _lastSlice;
	bool _allHeadsForTest = false;
	bool _filterPinsRestored = false;
	bool _dematerializing = false;
	int _windowLo = -1;
	int _windowHi = -1;
	int64 _evictBoundMsgId = 0;
	int64 _evictFrontMsgId = 0;
	int64 _evictWindowLoMsgId = 0;
	int64 _evictWindowHiMsgId = 0;
	bool _evictValid = false;
	base::flat_set<int64> _evictSending;
	bool _materializing = false;
	bool _replacingHistoryWindow = false;
	base::Timer _ttlTimer;
	TimeId _ttlRefusalRetryAt = 0;
	int _ttlRefusalDelaySeconds = 0;
	TimeId _ttlExpiredCursorDeadline = 0;
	int64 _ttlExpiredCursorId = 0;
	bool _scrubScheduled = false;
	std::vector<PendingScrub> _pendingScrub;
	bool _scrubbing = false;
	int64 _historyLoadFirst = 1;
	bool _historyLoading = false;

	std::shared_ptr<QString> _searchQuery;
	const void *_searchOwner = nullptr;
	std::vector<int64> _searchHidden;
	base::flat_set<int64> _retainedUnreadableHidden;


	base::flat_map<int64, PendingUpload> _pendingUploads;

	TimeId _readTillDate = 0;

	rpl::lifetime _lifetime;

};

} // namespace SecretChats

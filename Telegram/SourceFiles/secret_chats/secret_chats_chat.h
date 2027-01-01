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
#include "secret_chats/secret_chats_chat_metadata.h"
#include "secret_chats/secret_chats_chat_receipts.h"
#include "secret_chats/secret_chats_chat_window.h"
#include "secret_chats/secret_chats_delete.h"
#include "secret_chats/secret_chats_deletion.h"
#include "secret_chats/secret_chats_discard.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_inbound_core.h"
#include "secret_chats/secret_chats_outbox.h"
#include "secret_chats/secret_chats_protocol.h"
#include "secret_chats/secret_chats_rekey.h"
#include "secret_chats/secret_chats_resend.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_chats/secret_chats_task.h"
#include "secret_chats/secret_chats_ttl_core.h"
#include "secret_scheme.h"

#include <deque>
#include <unordered_set>
#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_records.h"

namespace Core::SecretChatsSelftests {
struct Access;
} // namespace Core::SecretChatsSelftests

class History;
class HistoryItem;
class UserData;
class DocumentData;
class PhotoData;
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

struct SentChange;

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
		return _protocol.published(_state);
	}
	[[nodiscard]] int64 lastMsgIdAtOpen() const {
		return _lastMsgIdAtOpen;
	}
	[[nodiscard]] not_null<SecretChatData*> peer() const {
		return _peer;
	}
	[[nodiscard]] not_null<UserData*> user() const;

	Task<> initialize();
	bool post(FnMut<Task<>()> action, size_t bytes = 0);
	[[nodiscard]] bool queueForward(Fn<void()> start);
	void finishForward();
	void waitForForwardPhoto(not_null<PhotoData*> photo, Fn<void()> done);
	Task<> resume();
	Task<bool> retryStorageOperations();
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
	Task<> sendAccept();
	Task<> apply(const MTPEncryptedChat &chat);
	Task<bool> applyDiscarded(bool deleteHistory, bool notifyServer = false);
	[[nodiscard]] Task<bool> deferDiscard(bool deleteHistory);
	bool mergePendingDiscard(bool deleteHistory, bool notifyServer);
	Task<> discard(bool deleteHistory);
	[[nodiscard]] std::optional<bool> discardOnRemoval(bool revoke) const;

	[[nodiscard]] Task<MsgId> sendText(
		TextWithEntities text,
		MsgId replyTo,
		bool silent = false);
	[[nodiscard]] Task<std::optional<FullMsgId>> sendFile(
		uint64 fileId,
		int32 fingerprint,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MaterializedMedia &preview,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride,
		bool silent,
		std::shared_ptr<ForwardStep> forward = nullptr);
	Task<> rememberVerifiedSticker(
		Storage::details::DeletionTarget target,
		not_null<DocumentData*> document,
		const QString &shortName);
	Task<> sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info);
	Task<> failUploadedFile(int64 msgId);
	[[nodiscard]] bool uploadPending(int64 msgId) const;
	void markUploadCancelled(int64 msgId);
	void retainUpload(int64 msgId, const Api::RemoteFileInfo *info);
	[[nodiscard]] Task<bool> sendContact(
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &comment,
		MsgId replyTo,
		bool silent = false);
	[[nodiscard]] Task<MsgId> sendInlineMedia(
		DocumentData *document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo,
		bool silent = false);
	Task<Storage::DeletionResult> deleteMessages(
		const std::vector<int64> &msgIds);
	[[nodiscard]] Task<bool> sendDeletionAction(
		const Storage::details::PendingDeletion &request);
	Task<bool> flushHistory(bool revoke);
	Task<> setTTL(int32 ttl);
	Task<> initiateRekey();
	void wipeSecrets();

	[[nodiscard]] Task<std::optional<int>> commitTextBatch(
		std::span<const MTPEncryptedMessage> messages,
		std::optional<int32> firstQts);
	Task<InboundAdmission> handleEncrypted(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file,
		std::optional<int32> liveQts = {});

	void requestReadTill(
		std::optional<TimeId> date,
		MsgId till,
		TimeId observed);
	Task<Data::MessagesSlice> materializeAround(
		MsgId around, int before, int after, Fn<bool()> valid = nullptr);
	[[nodiscard]] Task<WindowBounds> materializedWindow() const;
	[[nodiscard]] int recordIndexByMsgId(MsgId around) const;
	[[nodiscard]] Task<MsgId> firstUnreadMsgId() const;
	[[nodiscard]] bool mediaOpenAllowed(MsgId msgId) const;
	Task<bool> openTimedMedia(MsgId msgId);
	[[nodiscard]] bool mediaCovered(MsgId msgId) const;
	[[nodiscard]] int32 mediaTtl(MsgId msgId) const;
	[[nodiscard]] std::vector<MsgId> localMusicIds() const;
	[[nodiscard]] std::vector<HistoryRecord> records() const;
	[[nodiscard]] int cachedHistoryHeads() const {
		return int(_history.size());
	}
	[[nodiscard]] bool replacingHistoryWindow() const {
		return _replacingHistoryWindow;
	}
	[[nodiscard]] Task<int> totalHistoryCount() const;
	[[nodiscard]] bool recordMatches(int64 msgId, uint64 randomId) const;
	using RecordPreview = SecretChats::RecordPreview;
	[[nodiscard]] Task<std::vector<RecordPreview>> recordPreviews(
		const std::vector<MsgId> &msgIds);
	[[nodiscard]] bool recordAccessible(MsgId msgId) const;
	[[nodiscard]] bool hidden(int64 msgId) const;
	[[nodiscard]] bool revoked(Storage::details::DeletionTarget target) const;
	[[nodiscard]] Fn<bool()> viewGuard() const;
	void hideHistory(bool hide, bool revoke);
	[[nodiscard]] bool requestDeletion(
		const std::vector<int64> &ids,
		Fn<void(bool)> done);
	void invalidateViews();
	void updatePreviewDeadline(int64 msgId, TimeId deadline);
	[[nodiscard]] Task<std::optional<FileSecret>> readFileSecret(
		Storage::details::DeletionTarget target,
		uint64 remoteId) const;
	Task<> loadAllPayloadsForTest();
	void unloadAllPayloadsForTest();
	[[nodiscard]] Task<QByteArray> outboxWrapper(const OutboxOp &op) const;
	[[nodiscard]] const std::vector<OutboxOp> &outboxOps() const {
		return state().outbox;
	}

	Task<> applyMessagesRead(Ttl::Receipt receipt);
	[[nodiscard]] bool deferReceipt(Ttl::Receipt receipt);

	using SearchResult = Storage::details::SecretChatDatabase::SearchPage;
	[[nodiscard]] Task<SearchResult> searchLocal(
		const QString &query,
		MsgId below,
		int limit,
			quint64 searchOwner = 0);
	void wipeSearchCache(quint64 owner = 0) {
		if (!owner || _searchOwner == owner) {
			invalidateSearchCache();
		}
	}

	void sendTyping(bool typing);

	void applyTyping();

	Task<> injectViaBotForTest(
		const QString &botName,
		const QString &text,
		int32 ttl = 0);

private:
	friend struct Core::SecretChatsSelftests::Access;

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<History*> history() const;

	[[nodiscard]] int32 entityLayer() const {
		return std::max(_state.hisLayer, 73);
	}
	[[nodiscard]] MTPInputEncryptedChat inputChat() const;
	[[nodiscard]] uint64 allocateRandomId() const;

	[[nodiscard]] Task<bool> applyWaiting(
		const MTPDencryptedChatWaiting &data);
	[[nodiscard]] Task<bool> applyReady(const MTPDencryptedChat &data);
	[[nodiscard]] Task<bool> becomeReady(ChatState state);
	Task<bool> closeChat(
		bool notifyServer,
		bool deleteHistory,
		bool *retryable = nullptr);
	Task<InboundAdmission> failAndDiscard(const QString &reason);
	void sendDiscard();
	void confirmDiscard(mtpRequestId request);
	Task<> commitDiscard(mtpRequestId request);
	void checkStillExists();
	void clearHandshake();
	void wipeKeys();
	void clearRekey();
	Task<bool> persist();
	void syncPeer();
	void registerChatListEntry();
	void setupLocalEntry(not_null<History*> history);
	void restoreNotifySettings();

	Task<bool> announceLayerIfNeeded();
	Task<bool> sendNotifyLayer();
	Task<bool> sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record = nullptr,
		Fn<Task<bool>()> storeChanges = nullptr);

	Task<> maybeRekey();
	Task<> continueRekeyInitiation(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation);
	void resetRekeyConfig();
	Task<> prepareRekey(const DhConfig &config, bytes::const_span random);
	Task<bool> commitPreparedRekey();
	Task<bool> queuePreparedRekey(const PreparedRekey &prepared);
	Task<> applyRekeyAccept(
		int64 exchangeId,
		const QByteArray &gb,
		uint64 fingerprint);
	Task<> applyRekeyRequest(int64 exchangeId, const QByteArray &ga);
	Task<> acceptRekeyReusingExponent(
		int64 exchangeId,
		const QByteArray &ga);
	Task<> applyRekeyAbort(int64 exchangeId);
	void continueRekeyAccept();
	void requestRekeyAcceptConfig();
	void retryRekeyConfig();
	Task<> acceptRekeyWith(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation);
	Task<> applyRekeyCommit(int64 exchangeId, uint64 fingerprint);
	Task<> maybeSendNoop();
	Task<> abortRekey(const QString &reason);
	void adoptRekeyKey();
	void finishRekeyCommit();

	[[nodiscard]] Task<bool> sendTextPart(
		const TextWithEntities &text,
		MsgId replyTo,
		bool silent = false);
	Task<bool> enqueueInlineMedia(
		DocumentData *document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo,
		bool silent = false);
	Task<bool> enqueueServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record,
		Fn<Task<bool>()> storeChanges);
	Task<bool> enqueueAndSend(
		OutboxOp &&op,
		HistoryRecord *record = nullptr,
		Fn<void(HistoryRecord&)> show = nullptr,
		Fn<Task<bool>()> storeChanges = nullptr);
	using OutboxCommit = Fn<Task<bool>(Fn<Task<bool>()>)>;
	Task<base::expected<void, OutboxError>> revokeOutgoing(
		Fn<bool(const OutboxOp&)> matches,
		OutboxCommit commit);
	Task<Storage::DeletionResult> beginDeletion(
		Storage::details::PendingDeletion request);
	[[nodiscard]] auto cacheRemovals(
		const Storage::details::PendingDeletion &request) const
	-> std::vector<Storage::details::SecretChatDatabase::Record>;
	void scheduleCacheCleanup(std::vector<int64> completed = {});
	Task<bool> clearHistory(OutboxCommit commit);
	Task<base::expected<QByteArray, OutboxError>> readOutboxWrapper(
		const OutboxOp &op) const;
	void cancelSendRequests(uint64 randomId);
	Task<> failOutgoing(uint64 randomId);
	void sendOp(const OutboxOp &op);
	void sendOpWithWrapper(const OutboxOp &op, const QByteArray &wrapper);
	Task<> resendUnsent();
	Task<> sendStoredOp(uint64 randomId);
	[[nodiscard]] bool finishRequest(uint64 randomId, mtpRequestId id);
	Task<bool> serveResendRange(int32 first, int32 last, int retryDelay);
	void deferResend(int32 first, int32 last, int delay);
	void scheduleResend(int32 first, int delay);
	Task<> applySent(uint64 randomId, TimeId date);
	struct Confirmation {
		int32 seq = 0;
		bool service = false;
		TimeId date = 0;
		std::optional<EnvelopeFile> file;
	};
	void deferConfirmation(
		const OutboxOp &op,
		TimeId date,
		std::optional<EnvelopeFile> file);
	void retainConfirmation(
		uint64 randomId,
		const MTPmessages_SentEncryptedMessage &result);
	[[nodiscard]] Task<bool> retryConfirmations();
	[[nodiscard]] Task<bool> saveConfirmationsBeforeClose();
	[[nodiscard]] Task<bool> storeSentChange(
		const OutboxOp &op,
		TimeId date,
		std::optional<EnvelopeFile> file,
		SentChange &change);
	Task<> publishSentChange(SentChange &change);
	Task<> finishSent(
		uint64 randomId,
		TimeId date,
		std::optional<EnvelopeFile> file);
	void publishSent(int64 msgId, uint64 randomId, bool file);
	void refreshSentFiles();
	Task<> applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file);
	Task<> failSent(uint64 randomId, const MTP::Error &error);
	[[nodiscard]] OutboxOp *opByRandomId(uint64 randomId);
	Task<bool> wipeOutbox();
	void forgetOutbox();
	void cancelPendingUpload(int64 msgId);
	void cancelPendingUploads();
	void wipePendingUploads();

	bool prepareUpload(int64 msgId, const Api::RemoteFileInfo *info);
	Task<bool> enqueueUploadedFile(int64 msgId);
	[[nodiscard]] Task<bool> retryUploadedFiles();
	void forgetPendingUpload(int64 msgId);
	Task<> dropSendingMedia(int64 msgId, bool storageRemoved = false);

	[[nodiscard]] Inbound inbound();
	[[nodiscard]] Task<bool> applyInbound(const PendingInbound &message);
	[[nodiscard]] Task<bool> applyInboundMessage(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		const SecretApi::MTPDecryptedMessageMedia *media,
		uint64 groupedId,
		uint64 replyToRandomId,
		bool silent = false);
	[[nodiscard]] Task<bool> commitInbound(
		const PendingInbound &message,
		HistoryRecord *record,
		Fn<Task<bool>()> storeChanges = nullptr);
	[[nodiscard]] Task<bool> commitInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	Task<bool> applyInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	[[nodiscard]] Task<std::optional<bool>> hasSeenRandomId(
		uint64 randomId) const;
	bool rememberRandomId(uint64 randomId);
	Task<Storage::DeletionResult> applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		Storage::details::InboundDeletionWitness witness);
	Task<Storage::DeletionResult> deleteRecords(
		Storage::details::PendingDeletion request);
	Task<> scrubDeletedRecords(
		const std::vector<Storage::details::DeletionTarget> &targets);
	Task<> continueScrubDeletedRecords();
	[[nodiscard]] Task<bool> commitContentRead(
		const PendingInbound &message,
		uint64 randomId,
		const QVector<MTPlong> &randomIds);
	void historyCleared();
	[[nodiscard]] HistoryItem *itemByRandomId(uint64 randomId) const;
	void rememberItem(uint64 randomId, int64 msgId);
	[[nodiscard]] Task<uint64> replyRandomIdFor(MsgId replyTo) const;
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
	void scrubRecordMedia(const HistoryRecord &record);
	void eraseRecordAt(int index);
	void compactRecords(const std::vector<int64> &ids);
	void dropRecordOfRemovedItem(int64 msgId);
	Task<> loadHistoryRecords();
	Task<> restoreInboxRead();
	Task<> continueHistoryLoad();
	using HeadQuery = Storage::details::SecretChatDatabase::HeadQuery;
	using HeadFilter = Storage::details::SecretChatDatabase::HeadFilter;
	[[nodiscard]] Task<std::optional<std::vector<HistoryRecord>>> queryHeads(
		HeadQuery query) const;
	[[nodiscard]] Task<std::optional<HistoryRecord>> readHead(
		int64 msgId) const;
	[[nodiscard]] HistoryRecord *cachedHead(int64 msgId);
	[[nodiscard]] const HistoryRecord *cachedHead(int64 msgId) const;
	[[nodiscard]] int cacheHead(HistoryRecord record);
	[[nodiscard]] Task<int> ensureHead(int64 msgId);
	Task<> loadAllHeadsForTest();
	void syncMaterializedHeads(const std::vector<HistoryRecord> &heads);
	Task<bool> loadWindowPayloads(std::vector<HistoryRecord> &heads);
	void updateUnreadFlags();
	Task<> ensurePayloadAt(int index);
	Task<> ensurePayloads(int from, int till);
	Task<> ensurePayloadsAt(const std::vector<int> &indexes);
	Task<> ensureExpiredMediaFile(int index);
	Task<> ensureExpiredMediaFiles(const std::vector<int> &indexes);
	void applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads);
	using PendingDeadlines
		= std::vector<Storage::details::SecretChatPendingDeadline>;
	void addOutboundDeadline(
		const HistoryRecord &record,
		TimeId when,
		base::flat_map<int64, TimeId> &deadlines,
		PendingDeadlines &pending);
	[[nodiscard]] Task<bool> collectReadDeadlines(
		const std::vector<HistoryRecord> &heads,
		TimeId readAt,
		base::flat_map<int64, TimeId> &deadlines,
		PendingDeadlines *pending = nullptr);

	void invalidateSearchCache();
	void unloadPayloadAt(int index);
	void unloadPayloads();
	[[nodiscard]] Task<bool> writeHead(const HistoryRecord &record);
	[[nodiscard]] Task<bool> writeRecord(HistoryRecord &record, bool update);
	[[nodiscard]] HistoryItem *createMaterializedItem(
		const HistoryRecord &record);
	void materializeRecord(const HistoryRecord &record);
	void materializeNewRecord(const HistoryRecord &record);
	void refreshWindowReplies();
	Task<> materializeStartupItems();
	[[nodiscard]] bool arrivalWindowed() const;
	Task<> ensurePreviewMaterialized();
	[[nodiscard]] bool itemExistsAt(int index) const;
	void materializeArrived(int index);
	void registerArrivedIndex(int index);
	void addLocalFileItem(
		HistoryRecord &record,
		const TextWithEntities &caption,
		const MaterializedMedia &preview);
	Task<> scheduleTtlCheck();
	void postExpiry();
	[[nodiscard]] auto loadExpiredPage(TimeId now, TimeId after, int64 msgId)
		-> Task<std::optional<Ttl::Deadlines>>;
	Task<> destroyExpiredRecords();
	Task<> applyHistoryCounts();
	[[nodiscard]] Task<bool> logAppend(HistoryRecord &record);
	Task<> logUpdate(const HistoryRecord &record);
	[[nodiscard]] Task<bool> outboxLogAppend(const OutboxOp &op);
	[[nodiscard]] Task<bool> outboxLogUpdate(const OutboxOp &op);
	Task<bool> outboxLogRemove(uint64 randomId);
	Task<bool> outboxLogClear();
	[[nodiscard]] Task<bool> writeDeadlines(
		const base::flat_map<int64,
		TimeId> &deadlines);
	Task<> publishDeadlines(const base::flat_map<int64, TimeId> &deadlines);
	Task<> drainReadMarks();
	void sendReadReceipt(TimeId date, int attempt = 0);
	Task<> retryReceipts();
	[[nodiscard]] Task<bool> writeReceipt(Ttl::Receipt receipt);
	Task<> readUpToDate(TimeId maxDate, MsgId tillId, TimeId observed = 0);
	Task<bool> requestResend(Resend::Range range);
	Task<bool> serveResend(int32 startWire, int32 endWire);

	const not_null<Instance*> _owner;
	MTP::Sender _api;
	ChatState _state;
	const int64 _lastMsgIdAtOpen;
	SecretChatData *_peer = nullptr;
	std::unique_ptr<PreparedRekey> _preparedRekey;
	bool _rekeyConfigPending = false;
	bool _unparsableLayerNotified = false;
	uint64 _rekeyConfigGeneration = 0;
	int _rekeyConfigRetrySeconds = 0;
	std::optional<MTPEncryptedChat> _pendingHandshake;
	bool _retryResume = false;
	int _resumeRetryDelay = 1000;
	std::optional<PendingDiscard> _pendingDiscard;
	mtpRequestId _discardRequest = 0;
	bool _discardConfirmed = false;
	base::flat_set<uint64> _pendingSendFailures;
	base::flat_set<int64> _pendingRecordRemovals;
	[[nodiscard]] Task<bool> commitProtocolState(
		Fn<Task<bool>()> operation,
		bool *retryable = nullptr);
	void afterProtocolCommit(Fn<void()> effect);
	ProtocolTransaction _protocol;

	void capture(Metadata field);
	Task<> saveMetadata();
	base::flat_set<Metadata> _metadataChanges;

	base::flat_map<int64, ReadMark> _pendingReadMarks;
	bool _readingMarks = false;
	std::vector<Ttl::Receipt> _pendingReadReceipts;
	base::flat_map<uint64, Confirmation> _pendingConfirmations;
	uint64 _confirmationCursor = 0;
	base::flat_map<uint64, int> _sendRetries;
	base::flat_map<uint64, base::flat_set<mtpRequestId>> _sendRequests;
	Resend::Scheduler _resends;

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
	Ttl::Scheduler _ttlScheduler;
	bool _scrubScheduled = false;
	bool _cacheCleanupScheduled = false;
	bool _retryCacheCleanup = false;
	std::deque<PendingScrub> _pendingScrub;
	std::unordered_set<int64> _scrubbingIds;
	[[nodiscard]] bool deletionRequested(int64 msgId) const;
	[[nodiscard]] bool blockedByDeletion(int64 msgId) const;
	int _pendingHistoryDeletions = 0;
	int _pendingRevokes = 0;
	base::flat_map<int64, int> _deleting;
	uint64 _viewRevision = 0;
	void hide(const std::vector<int64> &ids, bool add);
	bool _scrubbing = false;
	int64 _historyLoadFirst = 1;
	bool _retryHistoryLoad = false;
	bool _historyLoading = false;
	bool _retryInboxRead = false;

	base::flat_map<int64, std::weak_ptr<TimeId>> _previewDeadlines;
	std::shared_ptr<QString> _searchQuery;
	quint64 _searchOwner = 0;
	std::vector<int64> _searchHidden;
	base::flat_set<int64> _retainedUnreadableHidden;


	std::deque<Fn<void()>> _forwards;
	rpl::lifetime _forwardPhotoLoad;
	base::flat_map<int64, PendingUpload> _pendingUploads;
	base::flat_map<int64, uint64> _hiddenSentFiles;

	TimeId _readTillDate = 0;

	rpl::lifetime _lifetime;

};

} // namespace SecretChats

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
#include "secret_chats/secret_chats_deletion.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_inbound_core.h"
#include "secret_chats/secret_chats_task.h"
#include "storage/details/storage_secret_chat_records.h"

#include <deque>

namespace Core::SecretChatsSelftests {
struct Access;
} // namespace Core::SecretChatsSelftests

class DocumentData;
class HistoryItem;
class UserData;
class SecretChatData;
struct TextWithEntities;
struct TextWithTags;
struct FilePrepareResult;

namespace Api {
struct RemoteFileInfo;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace Storage {
class SecretChatQueue;
class SecretFileUpload;
} // namespace Storage

namespace Storage::details {
struct SecretChatLogOp;
} // namespace Storage::details

namespace Data {
struct MessagesSlice;
} // namespace Data

namespace SecretChats {

struct DocumentBatch {};
struct ForwardStep;
struct UploadKey;

class Chat;
class StickerSets;
struct ChatState;

bool OpenTimedMedia(
	not_null<HistoryItem*> item,
	Fn<void()> ready = nullptr,
	Fn<bool()> requested = nullptr);
[[nodiscard]] int32 TimedMediaTtl(not_null<HistoryItem*> item);

[[nodiscard]] QString LogoutWarningText(Main::Session *session);

struct DhConfig {
	int32 version = 0;
	int32 g = 0;
	bytes::vector p;
};

struct Acceptance;

struct LiveBatch;

class Instance final {
public:
	explicit Instance(not_null<Main::Session*> session);
	~Instance();

	[[nodiscard]] Main::Session &session() const {
		return *_session;
	}

	void restore();
	void shutdown();
	void post(FnMut<Task<>()> action, size_t bytes = 0);
	void postUserAction(FnMut<Task<>()> action);
	[[nodiscard]] bool postControl(FnMut<Task<>()> action, size_t bytes = 0);
	[[nodiscard]] bool postView(FnMut<Task<>()> action, size_t bytes);
	[[nodiscard]] bool postDifference(FnMut<Task<>()> action, size_t bytes);
	void postUpdate(const MTPUpdate &update);
	void observeReceipts(const MTPUpdates &updates);
	[[nodiscard]] uint64 recoveryRevision() const;
	Task<> finishRecovery(uint64 revision);
	[[nodiscard]] base::flat_map<int32, int64> receiptLimits(
		const MTPupdates_Difference &result) const;
	Task<> processUpdate(
		const MTPUpdate &update,
		TimeId observed,
		std::optional<int64> through);
	void uploadFinished(
		FullMsgId id,
		const Api::RemoteFileInfo *info = nullptr);
	void stopUploads();
	[[nodiscard]] Fn<void()> fileRetry(FullMsgId id);
	[[nodiscard]] bool queueUpload(
		not_null<Chat*> chat,
		FullMsgId id,
		std::shared_ptr<FilePrepareResult> file);
	void postFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file,
		std::shared_ptr<ForwardStep> forward = nullptr);
	[[nodiscard]] bool enqueue(FnMut<Task<>()> action, size_t bytes = 0);
	[[nodiscard]] bool loading() const {
		return _loading;
	}
	[[nodiscard]] Task<bool> retryLocked();
	[[nodiscard]] bool takeQuarantinePrompt();
	[[nodiscard]] rpl::producer<> unlocked() const {
		return _unlocked.events();
	}

	Task<> startChat(
		not_null<UserData*> user,
		Fn<void(not_null<SecretChatData*>)> done,
		Fn<void(const QString &)> fail);
	Task<> discard(not_null<SecretChatData*> peer, bool deleteHistory);
	mtpRequestId reportSpam(
		not_null<SecretChatData*> peer,
		Fn<void(bool)> done);
	Task<bool> deleteChat(
		not_null<SecretChatData*> peer,
		bool revokeHistory);
	void requestHistoryDeletion(
		not_null<SecretChatData*> peer,
		bool justClear,
		bool revoke,
		Fn<void(bool)> done);

	[[nodiscard]] StickerSets &stickerSets() const {
		return *_stickerSets;
	}

	[[nodiscard]] Task<MsgId> sendText(
		not_null<SecretChatData*> peer,
		TextWithEntities text,
		MsgId replyTo,
		bool silent = false);
	void sendSticker(
		not_null<SecretChatData*> peer,
		const MTPDocument &document,
		MsgId replyTo);
	void sendSticker(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		MsgId replyTo);
	void sendExistingDocument(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		TextWithTags caption,
		MsgId replyTo,
		bool silent = false,
		std::shared_ptr<ForwardStep> forward = nullptr,
		Fn<void(MsgId)> created = nullptr,
		std::shared_ptr<DocumentBatch> batch = nullptr);
	Task<> sendUploadedFile(
		FullMsgId localId,
		const Api::RemoteFileInfo &info);
	void cancelUpload(FullMsgId localId);
	void requestDeletion(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &ids,
		Fn<void(bool)> done);
	Task<Storage::DeletionResult> deleteMessages(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &msgIds);
	Task<> finishDeletion(
		Storage::DeletionResult result,
		bool userDeletion = false);
	void scheduleDeletionRetry();
	[[nodiscard]] bool recordAccessible(
		SecretChatId id,
		MsgId msgId) const;
	Task<bool> clearHistory(not_null<SecretChatData*> peer, bool revoke);
	Task<> setTTL(not_null<SecretChatData*> peer, int32 ttl);

	void readHistory(not_null<SecretChatData*> peer);
	void readHistoryTill(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> till);
	Task<Data::MessagesSlice> materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after,
		Fn<bool()> valid = nullptr);
	[[nodiscard]] bool replacingHistoryWindow(
		not_null<SecretChatData*> peer) const;
	[[nodiscard]] Task<MsgId> firstUnreadMsgId(
		not_null<SecretChatData*> peer) const;
	Task<bool> openTimedMedia(not_null<SecretChatData*> peer, MsgId msgId);

	void sendTyping(not_null<SecretChatData*> peer, bool typing);

	Task<> handleUpdate(const MTPDupdateEncryption &data);
	Task<> handleUpdate(const MTPDupdateNewEncryptedMessage &data);
	Task<> handleUpdate(const MTPDupdateEncryptedChatTyping &data);
	Task<> handleUpdate(
		const MTPDupdateEncryptedMessagesRead &data,
		TimeId observed = 0,
		std::optional<int64> through = {});

	[[nodiscard]] bool updatesAllowed();
	[[nodiscard]] bool inboundStorageRefused() const {
		return _inboundStorageRefused;
	}
	[[nodiscard]] int32 qts() const {
		const auto pending = _loading
			|| _locked
			|| _inboundStorageRefused
			|| _resyncNeeded;
		return (_qts < 0 && pending) ? 0 : _qts;
	}
	Task<> seedQts(int32 qts);
	void beginDifference();
	Task<> finishInitialDifference(int32 qts);
	Task<> applyClosedRpcError(not_null<Chat*> chat);
	Task<> applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts,
		const base::flat_map<int32, bool> &discards = {});

	[[nodiscard]] Task<bool> saveState(ChatState &state);
	[[nodiscard]] Task<bool> writeHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head);
	[[nodiscard]] auto loadHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<
			int64,
		Storage::details::SecretChatLogLocation>> &requests)
		-> Task<std::optional<std::vector<QByteArray>>>;
	[[nodiscard]] Task<bool> removeHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] Task<bool> clearHistory(SecretChatId id);

	[[nodiscard]] Task<bool> logOutbox(
		SecretChatId id,
		const Storage::details::SecretChatLogOp &op);

	using DhConfigUser = Fn<Task<>(
		const DhConfig &config,
		bytes::const_span random)>;
	void withDhConfig(DhConfigUser done, Fn<void(const QString &)> fail);

	[[nodiscard]] Chat *chatByRawId(int32 rawId) const;
	[[nodiscard]] bool hasChats() const {
		return !_chats.empty();
	}

	[[nodiscard]] static uint64 localFileId(
		SecretChatId chatId,
		Storage::details::DeletionTarget target);
	[[nodiscard]] uint64 remoteFileId(uint64 localId) const;
	bool registerFileSecret(
		uint64 fileId,
		FileSecret secret,
		SecretChatId chatId,
		Storage::details::DeletionTarget target,
		TimeId destroyAt = 0);
	void setFileExpiration(uint64 fileId, TimeId destroyAt);
	void applyFileDeadlines(
		SecretChatId chatId,
		const base::flat_map<int64, TimeId> &deadlines);
	[[nodiscard]] bool hasFileSecret(uint64 fileId) const;
	[[nodiscard]] bool fileAccessible(uint64 fileId) const;
	[[nodiscard]] Task<bool> restoreFileSecret(uint64 fileId);
	[[nodiscard]] std::optional<FileSecret> fileSecret(
		uint64 fileId) const;
	[[nodiscard]] std::optional<SecretChatId> fileSecretChat(
		uint64 fileId) const;
	void releaseFileSecret(uint64 fileId);
	void wipeChatMedia(SecretChatId id, const QString &mediaCachePath = {});

	void wipeSearchCaches();

	void testDropNext(int32 rawId) {
		_testDropNext = rawId;
	}

private:
	void postPreparedFile(
		not_null<Chat*> chat,
		std::shared_ptr<FilePrepareResult> file,
		uint64 groupedId,
		std::shared_ptr<UploadKey> key,
		std::shared_ptr<ForwardStep> forward);
	void showFailedFile(
		not_null<Chat*> chat,
		std::shared_ptr<FilePrepareResult> file,
		Fn<void()> retry);
	void unregisterFileSecret(uint64 fileId);
	void evictFileSecret(uint64 fileId) const;

	Task<> start();
	friend struct Core::SecretChatsSelftests::Access;
	friend class Chat;

	struct ExistingDocumentSend;

	[[nodiscard]] bool chatIdAvailable(int32 rawId) const;
	Task<not_null<Chat*>> emplaceChat(ChatState &&state);

	void requestDhConfig();
	void failDhConfig(const QString &error);
	Task<> processDhConfig(const MTPmessages_DhConfig &result);
	static constexpr auto kAssumedPeerLayer = 73;
	base::flat_map<int32, std::shared_ptr<Acceptance>> _acceptances;
	void cancelAcceptance(int32 rawId);
	[[nodiscard]] Task<bool> saveAcceptance(int32 rawId);
	Task<> acceptRequested(const MTPDencryptedChatRequested &data);
	Task<bool> discardWithTombstone(int32 rawId, bool deleteHistory);
	void sendTombstonedDiscard(int32 rawId, bool deleteHistory);
	void confirmTombstone(int32 rawId, mtpRequestId request);
	Task<> retireTombstone(int32 rawId, mtpRequestId request);

	void checkExistingDocumentSends();
	[[nodiscard]] bool tryFinishExistingDocumentSend(
		ExistingDocumentSend &send,
		bool waitForPrevious);

	[[nodiscard]] Task<Chat*> loadStoredChat(SecretChatId id);
	[[nodiscard]] bool enqueueLive(
		const MTPDupdateNewEncryptedMessage &data,
		size_t bytes);
	Task<> processLive(const LiveBatch &batch);
	[[nodiscard]] Task<std::optional<int>> tryTextBatch(
		std::span<const MTPEncryptedMessage> messages,
		std::optional<int32> firstQts = {},
		bool replay = false);
	[[nodiscard]] Task<InboundAdmission> processMessage(
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts = {});
	[[nodiscard]] Task<bool> admitLiveMessage(
		const MTPEncryptedMessage &message,
		int32 qts);
	[[nodiscard]] Task<bool> advanceQts(
		int32 qts,
		const QVector<MTPEncryptedMessage> &deferred = {},
		const base::flat_set<SecretChatId> &deferredChats = {},
		bool persistQts = true);
	[[nodiscard]] Task<bool> flushSecretChatsQts();
	void beginReplayPass();
	void endReplayPass();
	[[nodiscard]] Task<bool> applyDifferenceDiscard(
		SecretChatId id,
		bool revoke,
		int &budget);
	[[nodiscard]] Task<bool> deferDifferenceDiscard(
		not_null<Chat*> chat,
		bool revoke);
	Task<> replayDeferredInbound(SecretChatId id);
	Task<> replayDeferredInbound(
		SecretChatId id, int &budget, bool &advanced);
	Task<> replayDeferredPage(SecretChatId id, int &budget, bool &advanced);
	void scheduleDeferredInboundReplay(SecretChatId id);
	void scheduleUnknownKeyReplay(SecretChatId id);
	[[nodiscard]] Task<bool> retryDeferredInbound();
	[[nodiscard]] Task<bool> saveDeferredInbound(
		const QVector<MTPEncryptedMessage> &messages,
		std::optional<int32> qts,
		const base::flat_set<SecretChatId> &deferredChats = {});
	Task<> drainPendingMessages();
	void checkQtsGap();
	Task<> sendReceivedQueue();

	const not_null<Main::Session*> _session;
	const std::unique_ptr<StickerSets> _stickerSets;

	base::flat_map<SecretChatId, std::unique_ptr<Chat>> _chats;
	base::flat_map<int32, mtpRequestId> _discardRequests;
	base::flat_map<int32, mtpRequestId> _confirmedTombstones;

	DhConfig _dhConfig;
	std::vector<std::pair<DhConfigUser, Fn<void(
		const QString &)>>> _dhWaiters;
	mtpRequestId _dhRequestId = 0;
	std::unique_ptr<MTPmessages_DhConfig> _pendingDhConfig;

	struct RegisteredFile {
		bytes::vector secretHash;
		SecretChatId chatId;
		Storage::details::DeletionTarget target;
		uint64 remoteId = 0;
		TimeId destroyAt = 0;
	};
	base::flat_map<uint64, RegisteredFile> _registeredFiles;
	std::deque<uint64> _registeredFileOrder;
	mutable base::flat_map<uint64, FileSecret> _fileSecrets;
	mutable std::deque<uint64> _fileSecretOrder;

	std::vector<
		std::unique_ptr<
		ExistingDocumentSend>> _existingDocumentSends;
	bool _existingDocumentTracking = false;
	std::unique_ptr<Storage::SecretChatQueue> _uploadQueue;
	base::flat_set<FullMsgId> _waitingUploads;
	base::flat_map<FullMsgId, Fn<void()>> _failedFiles;
	struct ActiveResumeSlot {
		SecretChatId chatId;
		QString sourcePath;
		int32 mediaType = 0;

		friend auto operator<=>(
			const ActiveResumeSlot &,
			const ActiveResumeSlot &) = default;
	};
	uint64 _uploadGeneration = 0;
	std::vector<std::weak_ptr<Storage::SecretFileUpload>> _uploads;
	std::shared_ptr<base::flat_set<ActiveResumeSlot>> _activeResumeSlots;
	const std::shared_ptr<FnMut<void()>> _uploadReady
		= std::make_shared<FnMut<void()>>();

	int32 _qts = -1;
	int32 _ackedQts = -1;
	bool _started = false;
	bool _loading = true;
	bool _closing = false;
	std::weak_ptr<LiveBatch> _lastLive;
	bool _resyncNeeded = false;
	uint64 _recoveryRevision = 0;
	int32 _recoveryQts = -1;
	base::flat_map<int32, bool> _recoveryDiscards;
	[[nodiscard]] bool delayDiscard(int32 raw, bool revoke);
	void requestResync(int32 qts = -1);
	void recoverUpdates();
	void retainUpdate(const MTPDupdateNewEncryptedMessage &data);
	base::Timer _resyncTimer;
	void scheduleOpenRetry();
	[[nodiscard]] bool canRetryOpening() const;
	void retainEncryption(const MTPEncryptedChat &chat);
	Task<> applyEncryption(const MTPEncryptedChat &chat);
	base::flat_map<int32, MTPEncryptedChat> _lockedEncryption;
	bool _retryStart = false;
	base::Timer _openRetryTimer;
	crl::time _openRetryDelay = 2000;
	rpl::event_stream<> _unlocked;
	bool _locked = false;
	bool _lockedUpdatesLogged = false;
	bool _quarantinePrompted = false;
	int32 _testDropNext = 0;
	base::flat_map<int32, MTPEncryptedMessage> _pendingMessages;
	base::flat_set<SecretChatId> _deferredInboundRetry;
	base::flat_set<SecretChatId> _unknownKeyRetry;
	base::flat_set<SecretChatId> _replayingDeferred;
	base::flat_set<SecretChatId> _replayDeferredAgain;
	std::optional<SecretChatId> _deferredReplayAfter;
	base::flat_map<SecretChatId, int64> _deferredReplayCursor;
	int _replayPassDepth = 0;
	int _replayPassBudget = 0;
	bool _discardReplayPosted = false;
	base::Timer _qtsGapTimer;
	base::Timer _receivedQueueTimer;
	base::Timer _deletionTimer;
	static constexpr auto kQtsGapWait = crl::time(700);
	int _deletionRetryDelay = Deletion::kInitialRetryDelay;
	bool _retryingDeletions = false;
	base::flat_set<SecretChatId> _chatStorageRetries;
	void scheduleChatStorageRetry(SecretChatId id);
	Task<> retryDeletions();
	Task<bool> deliverDeletionActions();
	Task<bool> retryRefusedInbound();
	void retainRefusedDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts);
	bool _deliveringDeletionActions = false;
	bool _peerDeletionRetry = false;
	bool _inboundStorageRefused = false;
	base::flat_map<int32, bool> _earlyClosedChats;
	bool _waitingForDifference = false;
	bool _initialDifferenceComplete = false;
	int32 _pendingInitialDifferenceQts = -1;
	base::flat_map<int32, bool> _differenceDiscards;
	QVector<MTPEncryptedMessage> _refusedDifference;
	int32 _refusedDifferenceQts = -1;
	bool _refusedDifferenceDropped = false;
	static constexpr auto kMaxRefusedInbound = 1024;

	rpl::lifetime _lifetime;

};

} // namespace SecretChats

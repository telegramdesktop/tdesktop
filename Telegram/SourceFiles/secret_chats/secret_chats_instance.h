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

namespace Storage::details {
struct SecretChatLogOp;
} // namespace Storage::details

namespace Data {
struct MessagesSlice;
} // namespace Data

namespace SecretChats {

class Chat;
class StickerSets;
struct ChatState;

bool OpenTimedMedia(not_null<HistoryItem*> item);
[[nodiscard]] int32 TimedMediaTtl(not_null<HistoryItem*> item);

[[nodiscard]] QString LogoutWarningText(Main::Session *session);

struct DhConfig {
	int32 version = 0;
	int32 g = 0;
	bytes::vector p;
};

class Instance final {
public:
	explicit Instance(not_null<Main::Session*> session);
	~Instance();

	[[nodiscard]] Main::Session &session() const {
		return *_session;
	}

	void restore();
	[[nodiscard]] bool retryLocked();
	[[nodiscard]] bool takeQuarantinePrompt();

	void startChat(
		not_null<UserData*> user,
		Fn<void(not_null<SecretChatData*>)> done,
		Fn<void(const QString &)> fail);
	void discard(not_null<SecretChatData*> peer, bool deleteHistory);
	void deleteChat(not_null<SecretChatData*> peer, bool revokeHistory);

	[[nodiscard]] StickerSets &stickerSets() const {
		return *_stickerSets;
	}

	[[nodiscard]] bool sendText(
		not_null<SecretChatData*> peer,
		TextWithEntities text,
		MsgId replyTo);
	void sendFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file);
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
		MsgId replyTo);
	void sendUploadedFile(
		FullMsgId localId,
		const Api::RemoteFileInfo &info);
	void failUploadedFile(FullMsgId localId);
	Storage::DeletionResult deleteMessages(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &msgIds);
	void finishDeletion(
		Storage::DeletionResult result,
		bool userDeletion = false);
	void scheduleDeletionRetry();
	[[nodiscard]] bool recordAccessible(
		SecretChatId id,
		MsgId msgId) const;
	bool clearHistory(not_null<SecretChatData*> peer, bool revoke);
	void setTTL(not_null<SecretChatData*> peer, int32 ttl);

	void readHistory(not_null<SecretChatData*> peer);
	void readHistoryTill(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> till);
	Data::MessagesSlice materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after);
	[[nodiscard]] bool replacingHistoryWindow(
		not_null<SecretChatData*> peer) const;
	[[nodiscard]] MsgId firstUnreadMsgId(
		not_null<SecretChatData*> peer) const;
	bool openTimedMedia(not_null<SecretChatData*> peer, MsgId msgId);

	void sendTyping(not_null<SecretChatData*> peer, bool typing);

	void handleUpdate(const MTPDupdateEncryption &data);
	void handleUpdate(const MTPDupdateNewEncryptedMessage &data);
	void handleUpdate(const MTPDupdateEncryptedChatTyping &data);
	void handleUpdate(const MTPDupdateEncryptedMessagesRead &data);

	[[nodiscard]] bool updatesAllowed();
	[[nodiscard]] bool inboundStorageRefused() const {
		return _inboundStorageRefused;
	}
	[[nodiscard]] int32 qts() const {
		return (_qts < 0 && (_locked || _inboundStorageRefused)) ? 0 : _qts;
	}
	void seedQts(int32 qts);
	void finishInitialDifference(int32 qts);
	void applyClosedRpcError(not_null<Chat*> chat);
	void applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts,
		const base::flat_map<int32, bool> &discards = {});

	[[nodiscard]] bool saveState(ChatState &state);
	[[nodiscard]] bool writeHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head);
	[[nodiscard]] auto writeHistoryPayload(
		SecretChatId id,
		int64 msgId,
		const QByteArray &payload,
		bool update)
		-> std::optional<Storage::details::SecretChatLogLocation>;
	[[nodiscard]] auto loadHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<
			int64,
		Storage::details::SecretChatLogLocation>> &requests)
		-> std::optional<std::vector<QByteArray>>;
	[[nodiscard]] bool removeHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] bool clearHistory(SecretChatId id);

	[[nodiscard]] bool logOutbox(
		SecretChatId id,
		const Storage::details::SecretChatLogOp &op);

	using DhConfigUser = Fn<void(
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
	[[nodiscard]] bool fileAccessible(uint64 fileId) const;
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
	void unregisterFileSecret(uint64 fileId);
	void evictFileSecret(uint64 fileId) const;

	void start();
	friend struct Core::SecretChatsSelftests::Access;
	friend class Chat;

	struct ExistingDocumentSend;

	[[nodiscard]] bool chatIdAvailable(int32 rawId) const;
	not_null<Chat*> emplaceChat(ChatState &&state);

	void requestDhConfig();
	void acceptRequested(const MTPDencryptedChatRequested &data);
	void discardWithTombstone(int32 rawId, bool deleteHistory);
	void sendTombstonedDiscard(int32 rawId, bool deleteHistory);

	void checkExistingDocumentSends();
	[[nodiscard]] bool tryFinishExistingDocumentSend(
		ExistingDocumentSend &send);

	[[nodiscard]] Chat *loadStoredChat(SecretChatId id);
	[[nodiscard]] InboundAdmission processMessage(
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts = {});
	[[nodiscard]] bool admitLiveMessage(
		const MTPEncryptedMessage &message,
		int32 qts);
	[[nodiscard]] bool advanceQts(
		int32 qts,
		const QVector<MTPEncryptedMessage> &deferred = {},
		const base::flat_set<SecretChatId> &deferredChats = {},
		bool persistQts = true);
	[[nodiscard]] bool flushSecretChatsQts();
	void beginReplayPass();
	void endReplayPass();
	[[nodiscard]] bool applyDifferenceDiscard(SecretChatId id, bool revoke);
	void replayDeferredInbound(SecretChatId id);
	void replayDeferredInbound(SecretChatId id, int &budget, bool &advanced);
	void scheduleDeferredInboundReplay(SecretChatId id);
	void scheduleUnknownKeyReplay(SecretChatId id);
	[[nodiscard]] bool retryDeferredInbound();
	[[nodiscard]] bool saveDeferredInbound(
		const QVector<MTPEncryptedMessage> &messages,
		std::optional<int32> qts,
		const base::flat_set<SecretChatId> &deferredChats = {});
	void drainPendingMessages();
	void checkQtsGap();
	void sendReceivedQueue();

	const not_null<Main::Session*> _session;
	const std::unique_ptr<StickerSets> _stickerSets;

	base::flat_map<SecretChatId, std::unique_ptr<Chat>> _chats;

	DhConfig _dhConfig;
	std::vector<std::pair<DhConfigUser, Fn<void(
		const QString &)>>> _dhWaiters;
	mtpRequestId _dhRequestId = 0;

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

	int32 _qts = -1;
	int32 _ackedQts = -1;
	bool _started = false;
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
	base::Timer _qtsGapTimer;
	base::Timer _receivedQueueTimer;
	base::Timer _deletionTimer;
	static constexpr auto kQtsGapWait = crl::time(700);
	int _deletionRetryDelay = Deletion::kInitialRetryDelay;
	bool _retryingDeletions = false;
	base::flat_set<SecretChatId> _chatStorageRetries;
	void scheduleChatStorageRetry(SecretChatId id);
	void retryDeletions();
	bool deliverDeletionActions();
	bool retryRefusedInbound();
	void retainRefusedDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts);
	bool _deliveringDeletionActions = false;
	bool _peerDeletionRetry = false;
	bool _inboundStorageRefused = false;
	base::flat_set<int32> _earlyClosedChats;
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

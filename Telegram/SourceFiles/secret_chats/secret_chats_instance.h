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
#include "storage/details/storage_secret_chat_log.h"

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

namespace SecretChats {

class Chat;
struct ChatState;

struct SecretMaterializedWindow {
	int fullCount = 0;
	int from = 0;
	int till = 0;
};

void OpenTimedMedia(not_null<HistoryItem*> item);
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

	void start();
	[[nodiscard]] bool retryLocked();
	[[nodiscard]] bool takeQuarantinePrompt();
	[[nodiscard]] rpl::producer<> lockStateChanges() const;

	void startChat(
		not_null<UserData*> user,
		Fn<void(not_null<SecretChatData*>)> done,
		Fn<void(const QString &)> fail);
	void discard(not_null<SecretChatData*> peer, bool deleteHistory);
	void deleteChat(not_null<SecretChatData*> peer, bool revokeHistory);

	void sendText(
		not_null<SecretChatData*> peer,
		const TextWithEntities &text,
		MsgId replyTo);
	void sendFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file,
		DocumentData *previewDocument = nullptr);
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
		Chat *chat,
		QVector<MTPlong> randomIds);
	[[nodiscard]] auto restoreDeletionLocations(SecretChatId id)
		-> Storage::DeletionHistoryRelocations;
	void applyDeletionRelocations(
		const Storage::DeletionHistoryRelocations &relocations);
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
	void ensureFullyMaterialized(not_null<SecretChatData*> peer);
	SecretMaterializedWindow materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after);
	[[nodiscard]] int recordIndexByMsgId(
		not_null<SecretChatData*> peer,
		MsgId msgId) const;
	[[nodiscard]] MsgId firstUnreadMsgId(
		not_null<SecretChatData*> peer) const;
	void openTimedMedia(not_null<SecretChatData*> peer, MsgId msgId);

	void sendTyping(not_null<SecretChatData*> peer, bool typing);

	void handleUpdate(const MTPDupdateEncryption &data);
	void handleUpdate(const MTPDupdateNewEncryptedMessage &data);
	void handleUpdate(const MTPDupdateEncryptedChatTyping &data);
	void handleUpdate(const MTPDupdateEncryptedMessagesRead &data);

	[[nodiscard]] bool updatesAllowed();
	[[nodiscard]] int32 qts() const {
		return (_qts < 0 && _inboundStorageRefused) ? 0 : _qts;
	}
	void seedQts(int32 qts);
	void applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts);
	void abortOnLostUpdates();

	[[nodiscard]] bool saveState(ChatState &state);
	[[nodiscard]] std::vector<QByteArray> loadHeads(SecretChatId id);
	void replaceHeads(
		SecretChatId id,
		const std::vector<QByteArray> &heads);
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
	[[nodiscard]] std::vector<QByteArray> loadHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<
			int64,
		Storage::details::SecretChatLogLocation>> &requests);
	struct HistoryEntry {
		int64 msgId = 0;
		QByteArray payload;
		bool sealed = false;
		Storage::details::SecretChatLogLocation location;
	};
	[[nodiscard]] std::vector<HistoryEntry> loadHistoryEntries(
		SecretChatId id);
	[[nodiscard]] int historyEntriesLoads() const {
		return _historyEntriesLoads;
	}
	[[nodiscard]] bool removeHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds);
	[[nodiscard]] bool clearHistory(SecretChatId id);
	[[nodiscard]] bool historyUnavailable(SecretChatId id);
	[[nodiscard]] auto compactHistory(SecretChatId id)
		-> std::vector<Storage::details::SecretChatLogEntry>;

	struct SearchSlot {
		int64 msgId = 0;
		QByteArray slot;
	};
	[[nodiscard]] bool writeSearchSlot(
		SecretChatId id,
		int64 msgId,
		const QByteArray &slot);
	[[nodiscard]] std::vector<char> writeSearchSlots(
		SecretChatId id,
		const std::vector<SearchSlot> &slots);
	[[nodiscard]] bool packSearchLog(SecretChatId id);
	[[nodiscard]] QString replayHistoryFileForTest(
		SecretChatId id,
		const QString &source);
	struct SearchLoadStats {
		crl::time keys = 0;
		crl::time replay = 0;
		int entries = 0;
		int64 frames = 0;
		int64 records = 0;
	};
	[[nodiscard]] auto readSearchEntries(
		SecretChatId id,
		SearchLoadStats *stats = nullptr)
		-> std::vector<Storage::details::SecretChatLogEntry>;
	[[nodiscard]] int openSearchSlots(
		SecretChatId id,
		const std::vector<
			Storage::details::SecretChatLogEntry> &entries,
		int from,
		int count,
		std::vector<SearchSlot> *result);
	[[nodiscard]] QString searchLogPath(SecretChatId id);
	[[nodiscard]] bool logOutbox(
		SecretChatId id,
		const Storage::details::SecretChatLogOp &op);
	[[nodiscard]] std::vector<QByteArray> loadOutbox(SecretChatId id);

	using DhConfigUser = Fn<void(
		const DhConfig &config,
		bytes::const_span random)>;
	void withDhConfig(DhConfigUser done, Fn<void(const QString &)> fail);

	[[nodiscard]] Chat *chatByRawId(int32 rawId) const;
	[[nodiscard]] bool hasChats() const {
		return !_chats.empty();
	}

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
	void wipeChatMedia(SecretChatId id);

	void wipeSearchCaches();

	void testDropNext(int32 rawId) {
		_testDropNext = rawId;
	}

private:
	struct ExistingDocumentSend;

	not_null<Chat*> emplaceChat(ChatState &&state);

	void requestDhConfig();
	void acceptRequested(const MTPDencryptedChatRequested &data);
	void discardWithTombstone(int32 rawId, bool deleteHistory);
	void sendTombstonedDiscard(int32 rawId, bool deleteHistory);

	void checkExistingDocumentSends();
	[[nodiscard]] bool tryFinishExistingDocumentSend(
		ExistingDocumentSend &send);

	InboundAdmission processMessage(const MTPEncryptedMessage &message);
	void advanceQts(int32 qts);
	void checkQtsGap();
	void sendReceivedQueue();

	const not_null<Main::Session*> _session;

	base::flat_map<SecretChatId, std::unique_ptr<Chat>> _chats;

	DhConfig _dhConfig;
	std::vector<std::pair<DhConfigUser, Fn<void(
		const QString &)>>> _dhWaiters;
	mtpRequestId _dhRequestId = 0;

	struct RegisteredFile {
		FileSecret secret;
		SecretChatId chatId;
		TimeId destroyAt = 0;
	};
	base::flat_map<uint64, RegisteredFile> _fileSecrets;

	std::vector<
		std::unique_ptr<
		ExistingDocumentSend>> _existingDocumentSends;
	bool _existingDocumentTracking = false;

	int32 _qts = -1;
	int32 _ackedQts = -1;
	bool _started = false;
	int _historyEntriesLoads = 0;
	bool _locked = false;
	bool _lockedUpdatesLogged = false;
	bool _lostUpdatesWhileLocked = false;
	bool _quarantinePrompted = false;
	rpl::event_stream<> _lockStateChanges;
	int32 _testDropNext = 0;
	base::flat_map<int32, MTPEncryptedMessage> _pendingMessages;
	base::Timer _qtsGapTimer;
	base::Timer _receivedQueueTimer;
	base::Timer _deletionTimer;
	int _deletionRetryDelay = 1000;
	void retryDeletions();
	void deliverDeletionActions();
	void retryRefusedInbound();
	void retainRefusedDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts);
	struct DeletionHandoff {
		Storage::details::DeletionToken token;
		base::weak_ptr<Chat> chat;
		int32 rawId = 0;
		QVector<MTPlong> randomIds;
	};
	std::vector<DeletionHandoff> _deletionHandoffs;
	bool _inboundStorageRefused = false;
	QVector<MTPEncryptedMessage> _refusedDifference;
	int32 _refusedDifferenceQts = -1;

	rpl::lifetime _lifetime;

};

} // namespace SecretChats

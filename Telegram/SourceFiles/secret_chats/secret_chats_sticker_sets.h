#pragma once

#include "data/data_types.h"
#include "mtproto/sender.h"
#include <deque>
#include "storage/details/storage_secret_chat_deletion_snapshot.h"

class DocumentData;

namespace Storage {
class DownloadMtprotoTask;
} // namespace Storage

namespace Main {
class Session;
} // namespace Main

namespace Data {
class StickersSet;
} // namespace Data

namespace SecretChats {

struct ForwardStep;

class Chat;

class StickerSets final {
public:
	explicit StickerSets(not_null<Main::Session*> session);

	void send(
		not_null<Chat*> chat,
		not_null<DocumentData*> document,
		MsgId replyTo,
		const MTPDocument &original = MTP_documentEmpty(MTP_long(0)),
		std::shared_ptr<ForwardStep> forward = nullptr,
		bool silent = false,
		Fn<void(MsgId)> created = nullptr);
	[[nodiscard]] DocumentData *resolve(
		const QString &shortName,
		DocumentId id,
		int32 dcId,
		SecretChatId chatId,
		Storage::details::DeletionTarget target);

	[[nodiscard]] bool refreshFileReference(
		not_null<Storage::DownloadMtprotoTask*> task,
		int requestId,
		const QByteArray &current);

private:
	using Done = Fn<void(Data::StickersSet*, bool)>;

	[[nodiscard]] Data::StickersSet *cached(const QString &shortName);
	void indexSet(Data::StickersSet *set);
	void eraseIndexedSet(const QString &shortName);
	void request(StickerSetIdentifier set, Done done);
	void resolveRequest(
		const QString &shortName,
		DocumentId id,
		int32 dcId,
		SecretChatId chatId,
		Storage::details::DeletionTarget target,
		int attempt);
	void noteRetainedSet(Data::StickersSet *set);
	void evictRetainedSets();
	[[nodiscard]] bool resolveOnCooldown(const QString &shortName) const;
	void noteResolveFailure(const QString &shortName);
	void clearResolveFailure(const QString &shortName);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	base::flat_map<
		std::tuple<uint64, uint64, QString>,
		std::vector<Done>> _pending;
	std::deque<uint64> _retainedOrder;
	struct FailedResolve { int failures = 0; TimeId failedAt = 0; };
	base::flat_map<QString, FailedResolve> _failedResolves;
	std::deque<QString> _failedOrder;
	base::flat_map<QString, uint64> _setsByShortName;
	std::deque<QString> _setsByShortNameOrder;

};

} // namespace SecretChats

#include "secret_chats/secret_chats_sticker_sets.h"

#include "base/unixtime.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_groups.h"
#include "data/data_media_types.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/download_manager_mtproto.h"
#include "ui/toast/toast.h"

namespace SecretChats {
namespace {

constexpr auto kMaxPendingStickerSets = 256;
constexpr auto kMaxPendingCallbacks = 1024;
constexpr auto kMaxResolveAttempts = 3;
constexpr auto kMaxRetainedStickerSets = 64;
constexpr auto kMaxFailedResolves = 256;
constexpr auto kMinFailedResolveCooldown = 60;
constexpr auto kMaxFailedResolveCooldown = 3600;
constexpr auto kMaxIndexedStickerSets = 1024;

[[nodiscard]] bool ValidShortName(const QString &name) {
	return !name.isEmpty()
		&& name.size() <= 64
		&& ranges::all_of(name, [](QChar ch) {
			return (ch >= 'a' && ch <= 'z')
				|| (ch >= 'A' && ch <= 'Z')
				|| (ch >= '0' && ch <= '9')
				|| ch == '_';
		});
}

[[nodiscard]] DocumentData *FindSticker(
		Data::StickersSet *set,
		DocumentId id,
		int32 dcId) {
	if (set) {
		for (const auto document : set->stickers) {
			if (document->id == id && document->dcId() == dcId
				&& document->sticker()) {
				return document;
			}
		}
	}
	return nullptr;
}

} // namespace

StickerSets::StickerSets(not_null<Main::Session*> session)
: _session(session)
, _api(&session->mtp()) {
}

Data::StickersSet *StickerSets::cached(const QString &shortName) {
	const auto key = shortName.toLower();
	const auto &sets = _session->data().stickers().sets();
	if (const auto i = _setsByShortName.find(key);
			i != end(_setsByShortName)) {
		const auto j = sets.find(i->second);
		if (j != end(sets)
			&& !j->second->shortName.compare(
				shortName,
				Qt::CaseInsensitive)) {
			return j->second.get();
		}
		eraseIndexedSet(key);
	}
	for (const auto &[id, set] : sets) {
		if (!set->shortName.compare(shortName, Qt::CaseInsensitive)) {
			indexSet(set.get());
			return set.get();
		}
	}
	return nullptr;
}

void StickerSets::indexSet(Data::StickersSet *set) {
	if (!set || set->shortName.isEmpty()) {
		return;
	}
	const auto key = set->shortName.toLower();
	if (const auto i = _setsByShortName.find(key);
			i != end(_setsByShortName)) {
		if (i->second == set->id) {
			return;
		}
		eraseIndexedSet(key);
	}
	_setsByShortName[key] = set->id;
	_setsByShortNameOrder.push_back(key);
	while (_setsByShortNameOrder.size() > kMaxIndexedStickerSets) {
		const auto evict = _setsByShortNameOrder.front();
		_setsByShortNameOrder.pop_front();
		const auto j = _setsByShortName.find(evict);
		if (j != end(_setsByShortName)) {
			_setsByShortName.erase(j);
		}
	}
}

void StickerSets::eraseIndexedSet(const QString &shortName) {
	const auto key = shortName.toLower();
	const auto i = _setsByShortName.find(key);
	if (i == end(_setsByShortName)) {
		return;
	}
	_setsByShortName.erase(i);
	for (auto j = _setsByShortNameOrder.begin();
			j != _setsByShortNameOrder.end();
			++j) {
		if (*j == key) {
			_setsByShortNameOrder.erase(j);
			break;
		}
	}
}

void StickerSets::request(StickerSetIdentifier set, Done done) {
	const auto key = std::make_tuple(
		set.id,
		set.accessHash,
		set.shortName.toLower());
	const auto existing = _pending.find(key);
	if (existing != end(_pending)) {
		if (existing->second.size() >= kMaxPendingCallbacks) {
			done(nullptr, false);
			return;
		}
		existing->second.push_back(std::move(done));
		return;
	}
	if (_pending.size() >= kMaxPendingStickerSets) {
		done(nullptr, false);
		return;
	}
	_pending[key].push_back(std::move(done));
	const auto finish = [=](Data::StickersSet *result, bool loaded) {
		auto callbacks = _pending.take(key);
		for (auto &callback : *callbacks) {
			callback(result, loaded);
		}
	};
	_api.request(
		MTPmessages_GetStickerSet(
			Data::InputStickerSet(set),
			MTP_int(0)
		)).done([=](const MTPmessages_StickerSet &result) {
		if (result.type() == mtpc_messages_stickerSet) {
			const auto &data = result.c_messages_stickerSet();
			const auto &info = data.vset().data();
			const auto name = qs(info.vshort_name());
			const auto matches = set.id
				? (info.vid().v == set.id)
				: !name.compare(set.shortName, Qt::CaseInsensitive);
			if (matches) {
				const auto fed
					= _session->data().stickers().feedSetFull(data);
				indexSet(fed);
				noteRetainedSet(fed);
				finish(fed, true);
				return;
			}
		}
		finish(nullptr, false);
	}).fail([=] { finish(nullptr, false); }).send();
}

void StickerSets::send(
		not_null<Chat*> chat,
		not_null<DocumentData*> document,
		MsgId replyTo,
		const MTPDocument &original,
		std::shared_ptr<ForwardStep> forward,
		bool silent,
		Fn<void(MsgId)> created) {
	const auto submit = [=, weak = base::make_weak(chat.get())](
			const QString &name) {
		const auto live = weak.get();
		if (!live || live->state().state != State::Ready
			|| !_session->secretChats().updatesAllowed()) {
			return;
		}
		const auto media = (original.type() == mtpc_document)
			? BuildExternalDocument(original, name)
			: BuildExternalDocument(document, name);
		if (media) {
			const auto fail = [=] {
				if (forward) {
					return;
				}
				Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
			};
			if (!live->post([=]() -> Task<> {
				if (forward && !forward->valid()) {
					co_return;
				}
				const auto id = co_await live->sendInlineMedia(
					document,
					*media,
					replyTo,
					silent);
				if (!id) {
					fail();
				} else if (forward) {
					forward->accepted = true;
				} else if (created) {
					created(id);
				}
			})) {
				fail();
			}
		}
	};
	const auto sticker = document->sticker();
	const auto set = sticker ? sticker->set : StickerSetIdentifier();
	if (!set.id || !set.shortName.isEmpty()) {
		submit(set.shortName);
		return;
	}
	const auto &sets = _session->data().stickers().sets();
	const auto i = sets.find(set.id);
	if (i != end(sets) && !i->second->shortName.isEmpty()) {
		submit(i->second->shortName);
		return;
	}
	request(set, [=](Data::StickersSet *result, bool) {
		submit(result ? result->shortName : QString());
	});
}

DocumentData *StickerSets::resolve(
		const QString &shortName,
		DocumentId id,
		int32 dcId,
		SecretChatId chatId,
		Storage::details::DeletionTarget target) {
	if (!ValidShortName(shortName)) {
		return nullptr;
	}
	if (const auto set = cached(shortName)) {
		noteRetainedSet(set);
		if (const auto doc = FindSticker(set, id, dcId)) {
			const auto raw = rawIdFromSecretChatId(chatId);
			if (const auto chat = _session->secretChats().chatByRawId(raw)) {
				chat->post([=] {
					return chat->rememberVerifiedSticker(
						target,
						doc,
						shortName);
				});
			}
			clearResolveFailure(shortName);
			return doc;
		} else if (!(set->flags & Data::StickersSetFlag::NotLoaded)) {
			return nullptr;
		}
	}
	if (resolveOnCooldown(shortName)) {
		return nullptr;
	}
	resolveRequest(shortName, id, dcId, chatId, target, 0);
	return nullptr;
}

void StickerSets::resolveRequest(
		const QString &shortName,
		DocumentId id,
		int32 dcId,
		SecretChatId chatId,
		Storage::details::DeletionTarget target,
		int attempt) {
	request(
		{ .shortName = shortName },
		[=](Data::StickersSet *set, bool loaded) {
		const auto document = FindSticker(set, id, dcId);
		const auto msgId = MsgId(target.msgId);
		auto &owner = _session->secretChats();
		const auto chat = owner.chatByRawId(rawIdFromSecretChatId(chatId));
		if (!chat
			|| !chat->recordMatches(target.msgId, target.randomId)
			|| !chat->recordAccessible(msgId)) {
			return;
		}
		const auto retry = [&] {
			if (attempt + 1 < kMaxResolveAttempts) {
				resolveRequest(
					shortName,
					id,
					dcId,
					chatId,
					target,
					attempt + 1);
			} else {
				noteResolveFailure(shortName);
			}
		};
		if (!loaded || !owner.updatesAllowed()) {
			retry();
			return;
		}
		clearResolveFailure(shortName);
		if (!document) {
			return;
		}
		chat->post([=] {
			return chat->rememberVerifiedSticker(target, document, shortName);
		});
		auto &data = _session->data();
		const auto item = data.message(chat->peer()->id, msgId);
		if (item && !item->media()) {
			item->overrideMedia(
				std::make_unique<Data::MediaFile>(
					item,
					document,
					Data::MediaFile::Args{
						.skipPremiumEffect = !_session->premium(),
						.spoiler = chat->mediaCovered(msgId),
					}));
			if (data.groups().isGrouped(item)) {
				data.groups().refreshMessage(item);
			} else {
				data.requestItemViewRefresh(item);
			}
			data.notifyItemDataChange(item);
		}
	});
}

void StickerSets::noteRetainedSet(Data::StickersSet *set) {
	if (!set) {
		return;
	}
	const auto id = set->id;
	for (auto i = _retainedOrder.begin(); i != _retainedOrder.end();) {
		if (*i == id) {
			i = _retainedOrder.erase(i);
		} else {
			++i;
		}
	}
	_retainedOrder.push_back(id);
	evictRetainedSets();
}

void StickerSets::evictRetainedSets() {
	while (_retainedOrder.size() > kMaxRetainedStickerSets) {
		const auto id = _retainedOrder.front();
		_retainedOrder.pop_front();
		auto &stickers = _session->data().stickers();
		auto &sets = stickers.setsRef();
		const auto it = sets.find(id);
		if (it == sets.end()) {
			continue;
		}
		const auto set = it->second.get();
		const auto flags = set->flags;
		if ((flags & (Data::StickersSetFlag::Installed
			| Data::StickersSetFlag::Featured
			| Data::StickersSetFlag::Special
			| Data::StickersSetFlag::Archived
			| Data::StickersSetFlag::Emoji))
			|| set->locked > 0) {
			continue;
		}
		eraseIndexedSet(it->second->shortName);
		sets.erase(it);
	}
}

bool StickerSets::resolveOnCooldown(const QString &shortName) const {
	const auto i = _failedResolves.find(shortName.toLower());
	if (i == end(_failedResolves) || !i->second.failures) {
		return false;
	}
	const auto shift = std::min(i->second.failures - 1, 6);
	const auto cooldown = std::min(
		kMinFailedResolveCooldown << shift,
		kMaxFailedResolveCooldown);
	return base::unixtime::now() < i->second.failedAt + cooldown;
}

void StickerSets::noteResolveFailure(const QString &shortName) {
	const auto key = shortName.toLower();
	const auto now = base::unixtime::now();
	const auto i = _failedResolves.find(key);
	if (i != end(_failedResolves) && i->second.failedAt == now) {
		return;
	}
	const auto fresh = (i == end(_failedResolves));
	++_failedResolves[key].failures;
	_failedResolves[key].failedAt = now;
	if (fresh) {
		_failedOrder.push_back(key);
	}
	while (_failedOrder.size() > kMaxFailedResolves) {
		const auto evict = _failedOrder.front();
		_failedOrder.pop_front();
		const auto j = _failedResolves.find(evict);
		if (j != end(_failedResolves)) {
			_failedResolves.erase(j);
		}
	}
}

void StickerSets::clearResolveFailure(const QString &shortName) {
	const auto key = shortName.toLower();
	const auto i = _failedResolves.find(key);
	if (i == end(_failedResolves)) {
		return;
	}
	_failedResolves.erase(i);
	for (auto j = _failedOrder.begin(); j != _failedOrder.end(); ++j) {
		if (*j == key) {
			_failedOrder.erase(j);
			break;
		}
	}
}

bool StickerSets::refreshFileReference(
		not_null<Storage::DownloadMtprotoTask*> task,
		int requestId,
		const QByteArray &current) {
	const auto location = std::get_if<StorageFileLocation>(
		&task->location().data);
	if (!location
		|| location->type() != StorageFileLocation::Type::Document) {
		return false;
	}
	const auto id = location->objectId();
	const auto document = _session->data().documentIfExists(id);
	const auto sticker = (document && !document->isSecretFile())
		? document->sticker()
		: nullptr;
	if (!sticker || sticker->set.id
		|| !ValidShortName(sticker->set.shortName)) {
		return false;
	}
	const auto dc = location->dcId();
	request(
		sticker->set,
		crl::guard(task, [=](Data::StickersSet *set, bool) {
			auto updates = Data::UpdatedFileReferences();
			if (const auto verified = FindSticker(set, id, dc)) {
				updates.data.emplace(
					Data::DocumentFileLocationId{ id },
					verified->fileReference());
			}
			task->refreshFileReferenceFrom(updates, requestId, current);
		}));
	return true;
}

} // namespace SecretChats

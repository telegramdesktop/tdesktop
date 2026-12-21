#include "secret_chats/secret_chats_forward.h"

#include "api/api_common.h"
#include "api/api_sending.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_photo_media.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_contact.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"

#include <crl/crl_on_main.h>

namespace SecretChats {
namespace {

[[nodiscard]] bool Supported(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> item) {
	if (&item->history()->session() != &peer->session()
		|| item->history()->peer->isSecretChat()
		|| !item->isRegular()
		|| item->isSending()
		|| item->awaitingVideoProcessing()
		|| item->isEphemeral()
		|| item->isSavedMusicItem()
		|| item->richPage()
		|| item->requiresSendInlineRight()
		|| !item->allowsForward()
		|| item->forbidsSaving()) {
		return false;
	}
	const auto media = item->media();
	if (!media || media->webpage()) {
		return !item->originalText().empty();
	} else if (media->hasSpoiler()) {
		return false;
	} else if (const auto location
			= dynamic_cast<Data::MediaLocation*>(media)) {
		return !location->live();
	} else if (const auto contact = media->sharedContact()) {
		return CanShareContact(*contact);
	} else if (const auto photo = dynamic_cast<Data::MediaPhoto*>(media)) {
		const auto data = photo->photo();
		if (!data || data->isSecret() || !data->mediaAccessible()) {
			return false;
		} else if (!data->isNull()) {
			return true;
		}
		const auto view = data->activeMediaView();
		return view && view->loaded();
	} else if (const auto file = dynamic_cast<Data::MediaFile*>(media)) {
		const auto doc = file->document();
		if (!doc || !doc->mediaAccessible() || doc->isSecretFile()) {
			return false;
		} else if (doc->isVoiceMessage() || doc->isVideoMessage()) {
			const auto user = peer->user();
			return user
				&& !(user->flags() & UserDataFlag::VoiceMessagesForbidden);
		}
		return true;
	}
	return false;
}

[[nodiscard]] SecretApi::MTPDecryptedMessageMedia InlineMedia(
		not_null<Data::Media*> media) {
	if (const auto contact = media->sharedContact()) {
		return ContactMedia(*contact);
	}
	const auto location = static_cast<Data::MediaLocation*>(media.get());
	const auto lat = MTP_double(location->point().lat());
	const auto lon = MTP_double(location->point().lon());
	if (location->title().isEmpty() && location->description().isEmpty()) {
		return SecretApi::MTP_decryptedMessageMediaGeoPoint(lat, lon);
	}
	return SecretApi::MTP_decryptedMessageMediaVenue(
		lat,
		lon,
		MTP_string(location->title()),
		MTP_string(location->description()),
		MTP_string(location->provider()),
		MTP_string(location->venueId()));
}

void PostPhoto(
		not_null<SecretChatData*> peer,
		std::shared_ptr<ForwardStep> step,
		const QImage &image,
		const QByteArray &bytes) {
	if (bytes.isEmpty() || !step->valid()) {
		return;
	}
	auto file = MakePreparedFile({
		.id = base::RandomValue<uint64>(),
		.type = SendMediaType::Photo,
	});
	file->to.options.silent = step->silent;
	file->photoThumbs.emplace(
		'y',
		PreparedPhotoThumb{ .image = image, .bytes = bytes });
	file->filesize = bytes.size();
	file->fileparts.push_back(bytes);
	file->photo = MTP_photo(
		MTP_flags(0),
		MTP_long(file->id),
		MTP_long(0),
		MTP_bytes(),
		MTP_int(base::unixtime::now()),
		MTP_vector<MTPPhotoSize>({ MTP_photoSize(
			MTP_string("y"),
			MTP_int(image.width()),
			MTP_int(image.height()),
			MTP_int(bytes.size())) }),
		MTPVector<MTPVideoSize>(),
		MTP_int(0));
	peer->session().secretChats().postFile(peer, std::move(file), step);
}

void PreparePhoto(
		not_null<SecretChatData*> peer,
		std::shared_ptr<Data::PhotoMedia> view,
		std::shared_ptr<ForwardStep> step) {
	if (!step->valid()) {
		return;
	}
	constexpr auto size = Data::PhotoSize::Large;
	const auto loaded = view->image(size);
	if (!loaded) {
		return;
	}
	const auto image = loaded->original();
	const auto bytes = view->imageBytes(size);
	if (!bytes.isEmpty()) {
		PostPhoto(peer, step, image, bytes);
		return;
	}
	const auto post = crl::guard(&peer->session(), [=](QByteArray encoded) {
		PostPhoto(peer, step, image, encoded);
	});
	crl::async([=] {
		const auto encoded = EncodePhotoJpeg(image, 90, true);
		crl::on_main([=] { post(encoded); });
	});
}

struct Batch {
	not_null<SecretChatData*> peer;
	Data::ForwardDraft draft;
	std::vector<uint64> groups;
	Fn<void(ForwardResult)> done;
	bool silent = false;
	int index = 0;

	~Batch() {
		if (done) {
			crl::on_main([
				callback = std::move(done),
				remaining = std::move(draft)
			]() mutable {
				callback({ std::move(remaining) });
			});
		}
	}

	void finish(bool commentSent = true) {
		draft.ids.erase(draft.ids.begin(), draft.ids.begin() + index);
		base::take(done)({ std::move(draft), commentSent });
	}

};

void Next(const std::shared_ptr<Batch> &batch) {
	const auto peer = batch->peer;
	const auto index = batch->index;
	if (index == batch->draft.ids.size()) {
		batch->finish();
		return;
	}
	const auto id = batch->draft.ids[index];
	const auto item = peer->owner().message(id);
	if (!item || !CanForward(peer, { item })) {
		batch->finish();
		return;
	}
	const auto media = item->media();
	const auto photo = media && !media->webpage() ? media->photo() : nullptr;
	const auto doc = media && !media->webpage() ? media->document() : nullptr;
	const auto step = std::make_shared<ForwardStep>();
	step->source = id;
	step->silent = batch->silent;
	step->groupedId = batch->groups[index];
	step->valid = [=] {
		const auto current = peer->owner().message(id);
		if (!current || !CanForward(peer, { current })) {
			return false;
		}
		const auto now = current->media();
		return (!photo || (now && now->photo() == photo))
			&& (!doc || (now && now->document() == doc));
	};
	step->done = crl::guard(&peer->session(), [=](bool accepted) {
		if (accepted) {
			++batch->index;
			Next(batch);
		} else {
			batch->finish();
		}
	});
	auto &chats = peer->session().secretChats();
	if (photo || doc) {
		if (batch->draft.options
				!= Data::ForwardOptions::NoNamesAndCaptions) {
			step->caption = item->originalText();
		}
		if (photo) {
			const auto view = photo->createMediaView();
			constexpr auto size = Data::PhotoSize::Large;
			photo->clearFailed(size);
			view->wanted(size, id);
			if (view->image(size) || !photo->loading(size)) {
				PreparePhoto(peer, view, step);
				return;
			}
			if (const auto chat = chats.chatByRawId(peer->rawId())) {
				const auto ready = [=] { PreparePhoto(peer, view, step); };
				chat->waitForForwardPhoto(photo, ready);
			}
		} else {
			chats.sendExistingDocument(
				peer,
				doc,
				{},
				MsgId(),
				step->silent,
				step);
		}
		return;
	}
	const auto submit = [=]() -> Task<> {
		if (!step->valid()) {
			co_return;
		}
		const auto source = peer->owner().message(id);
		const auto content = source->media();
		auto &instance = peer->session().secretChats();
		if (!content || content->webpage()) {
			step->accepted = bool(co_await instance.sendText(
				peer,
				source->originalText(),
				MsgId(),
				step->silent));
		} else if (content->location() || content->sharedContact()) {
			if (const auto chat = instance.chatByRawId(peer->rawId())) {
				const auto data = InlineMedia(content);
				step->accepted = bool(co_await chat->sendInlineMedia(
					nullptr,
					data,
					MsgId(),
					step->silent));
			}
		}
	};
	const auto bytes = item->originalText().text.size() * sizeof(QChar);
	if (!chats.enqueue(submit, bytes)) {
		return;
	}
}

} // namespace

ForwardStep::~ForwardStep() {
	crl::on_main([callback = std::move(done), result = accepted] {
		callback(result);
	});
}

bool CanForward(
		not_null<PeerData*> peer,
		const HistoryItemsList &items) {
	const auto secret = peer->asSecretChat();
	return secret
		&& secret->valid()
		&& secret->state() == SecretChatState::Ready
		&& !items.empty()
		&& peer->session().secretChats().chatByRawId(secret->rawId())
		&& peer->session().secretChats().updatesAllowed()
		&& ranges::all_of(items, [=](not_null<HistoryItem*> item) {
			return Supported(secret, item);
		});
}

void Chat::waitForForwardPhoto(
		not_null<PhotoData*> photo,
		Fn<void()> done) {
	constexpr auto size = Data::PhotoSize::Large;
	const auto view = photo->createMediaView();
	session().data().photoLoadProgress(
	) | rpl::filter([=](not_null<PhotoData*> changed) {
		return changed == photo
			&& (view->image(size)
				|| photo->cancelled()
				|| photo->failed(size)
				|| !photo->loading(size));
	}) | rpl::on_next([=] {
		const auto callback = done;
		_forwardPhotoLoad.destroy();
		callback();
	}, _forwardPhotoLoad);
}

bool Chat::queueForward(Fn<void()> start) {
	constexpr auto kMaxForwards = 32;
	if (_forwards.size() >= kMaxForwards) {
		return false;
	}
	_forwards.push_back(std::move(start));
	if (_forwards.size() == 1) {
		base::take(_forwards.front())();
	}
	return true;
}

void Chat::finishForward() {
	Expects(!_forwards.empty());
	_forwards.pop_front();
	if (!_forwards.empty()) {
		base::take(_forwards.front())();
	}
}

void RestoreForwardDraft(
		not_null<History*> history,
		ForwardResult result,
		const TextWithTags &comment,
		FullMsgId reply) {
	const auto peer = history->peer->asSecretChat();
	if (!peer
		|| !history->session().secretChats().chatByRawId(peer->rawId())
		|| !history->forwardDraft({}, {}).ids.empty()) {
		return;
	}
	history->setForwardDraft({}, {}, std::move(result.remaining));
	if (result.commentSent || !HasSendText(comment.text)) {
		return;
	}
	Core::App().materializeLocalDrafts();
	const auto local = history->localDraft({}, {});
	if (local
		&& (!Data::DraftIsNull(local) || !local->textWithTags.empty())) {
		return;
	}
	const auto length = int(comment.text.size());
	auto draft = std::make_unique<Data::Draft>(
		comment,
		FullReplyTo{ .messageId = reply },
		SuggestOptions(),
		MessageCursor(length, length, Ui::kQFixedMax),
		Data::WebPageDraft());
	history->setLocalDraft(std::move(draft));
	history->session().changes().localDraftAdded(history, [] {});
	history->session().local().writeDrafts(history);
	history->session().local().writeDraftCursors(history);
}

void Forward(
		not_null<SecretChatData*> peer,
		Data::ForwardDraft draft,
		const TextWithTags &comment,
		Fn<void(ForwardResult)> done,
		FullMsgId commentReply,
		bool silent) {
	const auto items = peer->owner().idsToItems(draft.ids);
	if (items.size() != draft.ids.size() || !CanForward(peer, items)) {
		done({ std::move(draft) });
		return;
	}
	auto groups = std::vector<uint64>(items.size());
	auto first = base::flat_map<MessageGroupId, int>();
	for (auto i = 0; i != items.size(); ++i) {
		if (const auto group = items[i]->groupId()) {
			const auto [it, inserted] = first.emplace(group, i);
			if (!inserted) {
				auto &id = groups[it->second];
				if (!id) {
					id = base::RandomValue<uint64>();
				}
				groups[i] = id;
			}
		}
	}
	const auto batch = std::make_shared<Batch>(
		peer,
		std::move(draft),
		std::move(groups),
		crl::guard(&peer->session(), std::move(done)),
		silent);
	const auto chat = peer->session().secretChats().chatByRawId(
		peer->rawId());
	const auto weak = base::make_weak(chat);
	const auto start = [=] {
		const auto finish = base::take(batch->done);
		batch->done = [=](ForwardResult result) {
			crl::on_main([weak] {
				if (weak) {
					weak->finishForward();
				}
			});
			finish(std::move(result));
		};
		const auto current = peer->owner().idsToItems(batch->draft.ids);
		if (current.size() != batch->draft.ids.size()
			|| !CanForward(peer, current)) {
			batch->finish(false);
		} else if (!HasSendText(comment.text)) {
			Next(batch);
		} else {
			const auto history = peer->owner().history(peer);
			auto message = Api::MessageToSend(Api::SendAction(history));
			message.textWithTags = comment;
			message.action.clearDraft = false;
			message.action.options.silent = silent;
			message.action.replyTo.messageId = commentReply;
			const auto sent = crl::guard(&peer->session(), [=](bool ok) {
				if (ok) {
					Next(batch);
				} else {
					batch->finish(false);
				}
			});
			Api::SendSecretText(message, sent);
		}
	};
	if (!chat->queueForward(start)) {
		batch->finish(false);
	}
}

} // namespace SecretChats

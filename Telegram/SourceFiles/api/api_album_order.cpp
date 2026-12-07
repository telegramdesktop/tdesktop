/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_album_order.h"

#include "api/api_editing.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_groups.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"

namespace Api {
namespace {

AlbumAttachment Attachment(not_null<HistoryItem*> item) {
	const auto media = item->media();
	return {
		.photo = media->photo(),
		.document = media->document(),
		.cover = media->videoCover(),
		.timestamp = media->videoTimestamp(),
		.ttl = int(media->ttlSeconds()),
		.spoiler = media->hasSpoiler(),
	};
}

MTPInputMedia InputMedia(
		const AlbumAttachment &attachment,
		DocumentData *liveVideo) {
	if (const auto photo = attachment.photo) {
		using Flag = MTPDinputMediaPhoto::Flag;
		return MTP_inputMediaPhoto(
			MTP_flags((liveVideo ? Flag::f_live_photo : Flag())
				| (attachment.spoiler ? Flag::f_spoiler : Flag())
				| (attachment.ttl ? Flag::f_ttl_seconds : Flag())),
			photo->mtpInput(),
			MTP_int(attachment.ttl),
			liveVideo ? liveVideo->mtpInput() : MTPInputDocument());
	}
	using Flag = MTPDinputMediaDocument::Flag;
	return MTP_inputMediaDocument(
		MTP_flags((attachment.spoiler ? Flag::f_spoiler : Flag())
			| (attachment.cover ? Flag::f_video_cover : Flag())
			| (attachment.timestamp ? Flag::f_video_timestamp : Flag())
			| (attachment.ttl ? Flag::f_ttl_seconds : Flag())),
		attachment.document->mtpInput(),
		attachment.cover ? attachment.cover->mtpInput() : MTPInputPhoto(),
		MTP_int(attachment.timestamp),
		MTP_int(attachment.ttl),
		MTPstring());
}

} // namespace

bool AlbumOrder::changed() const {
	for (auto i = 0; i != int(order.size()); ++i) {
		if (order[i] != i || attachments[i] != expected[i]) {
			return true;
		}
	}
	return false;
}

bool CanReorderAlbum(not_null<HistoryItem*> item) {
	if (item->groupId().empty()) {
		return false;
	}
	const auto group = item->history()->owner().groups().find(item);
	return group
		&& group->items.size() > 1
		&& ranges::all_of(
		group->items,
		[](not_null<HistoryItem*> part) {
			const auto media = part->media();
			return !part->isSending()
				&& !part->hasFailed()
				&& part->allowsEdit(base::unixtime::now())
				&& part->allowsEditMedia()
				&& part->computeSuggestionActions() == SuggestionActions::None
				&& media
				&& (media->photo() || media->document());
		});
}

std::shared_ptr<AlbumOrder> CaptureAlbumOrder(not_null<HistoryItem*> item) {
	if (!CanReorderAlbum(item)) {
		return nullptr;
	}
	const auto result = std::make_shared<AlbumOrder>();
	const auto group = item->history()->owner().groups().find(item);
	for (const auto &part : group->items) {
		result->order.push_back(int(result->slots.size()));
		result->slots.push_back(part->fullId());
		result->attachments.push_back(Attachment(part));
	}
	result->expected = result->attachments;
	return result;
}

namespace {

void SendAlbumEdits(
		not_null<HistoryItem*> item,
		const TextWithEntities &caption,
		SendOptions options,
		bool spoilered,
		VideoCoverEdit cover,
		std::shared_ptr<AlbumOrder> album,
		const std::vector<int> &order,
		mtpRequestId operationId,
		Fn<void(mtpRequestId)> done,
		Fn<void(const QString &, mtpRequestId)> fail) {
	const auto group = item->history()->owner().groups().find(item);
	const auto count = int(album->order.size());
	auto valid = CanReorderAlbum(item) && int(group->items.size()) == count;
	for (auto i = 0; valid && i != count; ++i) {
		const auto part = group->items[i];
		valid = part->fullId() == album->slots[i]
			&& Attachment(part) == album->expected[i];
	}
	if (!valid) {
		album->stale = true;
		fail(kAlbumOrderFailed, operationId);
		return;
	}

	struct Batch {
		int pending = 0;
		bool failed = false;
	};
	const auto batch = std::make_shared<Batch>();
	for (auto i = 0; i != count; ++i) {
		const auto part = group->items[i];
		const auto source = order[i];
		auto attachment = album->attachments[source];
		if (album->slots[source] == item->fullId()) {
			attachment.spoiler = spoilered;
			if (cover && attachment.document) {
				attachment.cover = cover.photo;
			}
		}
		if (part != item && attachment == album->expected[i]) {
			continue;
		}
		auto send = (part == item) ? options : SendOptions();
		send.scheduled = part->isScheduled() ? part->date() : 0;
		send.scheduleRepeatPeriod = part->scheduleRepeatPeriod();
		send.invertCaption = (part == item)
			? options.invertCaption
			: part->invertMedia();
		const auto finish = [=](const QString &error) {
			if (error.isEmpty() || error == u"MESSAGE_NOT_MODIFIED"_q) {
				album->expected[i] = attachment;
			} else {
				batch->failed = true;
			}
			if (!--batch->pending) {
				if (!batch->failed) {
					done(operationId);
				} else {
					fail(kAlbumOrderFailed, operationId);
				}
			}
		};
		++batch->pending;
		EditAlbumMedia(
			part,
			(part == item) ? &caption : nullptr,
			send,
			InputMedia(attachment, album->liveVideos[source]),
			[=] { finish({}); },
			finish);
	}
}

bool ReadAlbumMedia(
		not_null<Data::Session*> owner,
		const MTPMessageMedia &media,
		const AlbumAttachment &expected,
		DocumentData **liveVideo) {
	auto read = AlbumAttachment();
	if (media.type() == mtpc_messageMediaPhoto) {
		const auto &data = media.c_messageMediaPhoto();
		if (!data.vphoto() || data.vphoto()->type() != mtpc_photo) {
			return false;
		}
		read.photo = owner->processPhoto(*data.vphoto());
		read.spoiler = data.is_spoiler();
		read.ttl = data.vttl_seconds().value_or_empty();
		if (const auto video = data.vvideo()) {
			const auto document = owner->processDocument(*video);
			if (liveVideo) {
				*liveVideo = document;
			}
		}
	} else if (media.type() == mtpc_messageMediaDocument) {
		const auto &data = media.c_messageMediaDocument();
		if (!data.vdocument() || data.vdocument()->type() != mtpc_document) {
			return false;
		}
		read.document = owner->processDocument(*data.vdocument());
		if (const auto cover = data.vvideo_cover()) {
			read.cover = owner->processPhoto(*cover);
		}
		read.timestamp = data.vvideo_timestamp().value_or_empty();
		read.ttl = data.vttl_seconds().value_or_empty();
		read.spoiler = data.is_spoiler();
	} else {
		return false;
	}
	return read == expected;
}

} // namespace

mtpRequestId ApplyAlbumOrder(
		not_null<HistoryItem*> item,
		const TextWithEntities &caption,
		SendOptions options,
		bool spoilered,
		VideoCoverEdit cover,
		std::shared_ptr<AlbumOrder> album,
		Fn<void(mtpRequestId)> done,
		Fn<void(const QString &, mtpRequestId)> fail) {
	const auto session = &item->history()->session();
	const auto editing = item->fullId();
	const auto groupId = item->groupId();
	const auto order = album->order;
	auto ids = QVector<MTPint>();
	auto messages = QVector<MTPInputMessage>();
	auto positions = base::flat_map<MsgId, int>();
	for (auto i = 0; i != int(album->slots.size()); ++i) {
		const auto part = session->data().message(album->slots[i]);
		if (!part || part->groupId() != groupId) {
			album->stale = true;
			crl::on_main(session, [=] { fail(kAlbumOrderFailed, 0); });
			return 0;
		}
		const auto serverId = EditMessageRequestId(part);
		positions.emplace(serverId, i);
		ids.push_back(MTP_int(serverId));
		messages.push_back(MTP_inputMessageID(MTP_int(serverId)));
	}
	const auto checked = [=](const MTPmessages_Messages &result,
			mtpRequestId requestId) {
		const auto current = session->data().message(editing);
		const auto first = album->liveVideos.empty();
		auto videos = first
			? std::vector<DocumentData*>(album->slots.size())
			: album->liveVideos;
		const auto valid = result.match([&](
				const MTPDmessages_messagesNotModified &) {
			return false;
		}, [&](const auto &data) {
			const auto &list = data.vmessages().v;
			if (list.size() != positions.size()) {
				return false;
			}
			for (const auto &message : list) {
				if (message.type() != mtpc_message) {
					return false;
				}
				const auto &part = message.c_message();
				const auto position = positions.find(part.vid().v);
				if (position == end(positions)
					|| !part.vgrouped_id()
					|| part.vgrouped_id()->v != groupId.value
					|| !part.vmedia()) {
					return false;
				}
				const auto i = position->second;
				if (!ReadAlbumMedia(
						&session->data(),
						*part.vmedia(),
						album->expected[i],
						first ? &videos[i] : nullptr)) {
					return false;
				}
			}
			return true;
		});
		if (!current || !valid) {
			album->stale = true;
			fail(kAlbumOrderFailed, requestId);
			return;
		}
		album->liveVideos = std::move(videos);
		SendAlbumEdits(
			current,
			caption,
			options,
			spoilered,
			cover,
			album,
			order,
			requestId,
			done,
			fail);
	};
	const auto request = [&](auto &&method) {
		return session->api().request(std::move(method)).done(checked).fail(
			[=](const MTP::Error &error, mtpRequestId requestId) {
				fail(error.type(), requestId);
			}).send();
	};
	const auto peer = item->history()->peer;
	if (item->isScheduled()) {
		return request(
			MTPmessages_GetScheduledMessages(
				peer->input(),
				MTP_vector(std::move(ids))));
	} else if (item->isBusinessShortcut()) {
		return request(
			MTPmessages_GetQuickReplyMessages(
				MTP_flags(MTPmessages_GetQuickReplyMessages::Flag::f_id),
				MTP_int(item->shortcutId()),
				MTP_vector(std::move(ids)),
				MTP_long(0)));
	} else if (const auto channel = peer->asChannel()) {
		return request(
			MTPchannels_GetMessages(
				channel->inputChannel(),
				MTP_vector(std::move(messages))));
	}
	return request(MTPmessages_GetMessages(MTP_vector(std::move(messages))));
}

} // namespace Api

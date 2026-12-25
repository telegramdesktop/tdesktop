/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_drafts.h"

#include "api/api_text_entities.h"
#include "chat_helpers/message_field.h"
#include "data/data_changes.h"
#include "data/data_session.h"
#include "data/data_web_page.h"
#include "history/history.h"
#include "history/history_item_components.h"
#include "history/history_widget.h"
#include "iv/iv_rich_page.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "storage/localstorage.h"
#include "ui/widgets/fields/input_field.h"

namespace Data {

WebPageDraft WebPageDraft::FromItem(not_null<HistoryItem*> item) {
	const auto previewMedia = item->media();
	const auto previewPage = previewMedia
		? previewMedia->webpage()
		: nullptr;
	using PageFlag = MediaWebPageFlag;
	const auto previewFlags = previewMedia
		? previewMedia->webpageFlags()
		: PageFlag();
	return {
		.id = previewPage ? previewPage->id : 0,
		.url = previewPage ? previewPage->url : QString(),
		.forceLargeMedia = !!(previewFlags & PageFlag::ForceLargeMedia),
		.forceSmallMedia = !!(previewFlags & PageFlag::ForceSmallMedia),
		.invert = item->invertMedia(),
		.manual = !!(previewFlags & PageFlag::Manual),
		.removed = !previewPage,
	};
}

Draft::Draft(
	const TextWithTags &textWithTags,
	FullReplyTo reply,
	SuggestOptions suggest,
	const MessageCursor &cursor,
	WebPageDraft webpage,
	mtpRequestId saveRequestId)
: textWithTags(textWithTags)
, reply(std::move(reply))
, suggest(suggest)
, cursor(cursor)
, webpage(webpage)
, saveRequestId(saveRequestId) {
}

Draft::Draft(
	not_null<const Ui::InputField*> field,
	FullReplyTo reply,
	SuggestOptions suggest,
	WebPageDraft webpage,
	mtpRequestId saveRequestId)
: textWithTags(field->getTextWithTags())
, reply(std::move(reply))
, suggest(suggest)
, cursor(field)
, webpage(webpage) {
}

bool DraftIsNull(const Draft *draft) {
	return !draft
		|| (!draft->hasRichMessage()
			&& !draft->reply.messageId
			&& !draft->suggest.exists
			&& DraftStringIsEmpty(draft->textWithTags.text));
}

bool DraftsAreEqual(const Draft *a, const Draft *b) {
	const auto aIsNull = DraftIsNull(a);
	const auto bIsNull = DraftIsNull(b);
	if (aIsNull) {
		return bIsNull;
	} else if (bIsNull) {
		return false;
	} else if (a->hasRichMessage() != b->hasRichMessage()) {
		return false;
	} else if (a->hasRichMessage()
		&& !Iv::RichPagesEqual(*a->richMessage, *b->richMessage)) {
		return false;
	}
	return (a->textWithTags == b->textWithTags)
		&& (a->reply == b->reply)
		&& (a->suggest == b->suggest)
		&& (a->webpage == b->webpage);
}

RichDraftDiscard PrepareRichDraftDiscard(
		not_null<History*> history,
		DraftKey key,
		const FullReplyTo &reply,
		bool previewShown) {
	const auto local = previewShown ? history->draft(key) : nullptr;
	const auto keepLocal = local && !local->textWithTags.text.isEmpty();
	if (keepLocal && !history->session().supportMode()) {
		return { .cloud = *local, .keepLocal = true };
	}
	return {
		.cloud = Draft(
			TextWithTags(),
			reply,
			SuggestOptions(),
			MessageCursor(),
			WebPageDraft()),
		.keepLocal = keepLocal,
	};
}

void ApplyPeerCloudDraft(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		const MTPDdraftMessage &draft) {
	const auto history = session->data().history(peerId);
	const auto date = draft.vdate().v;
	if (history->skipCloudDraftUpdate(topicRootId, monoforumPeerId, date)) {
		return;
	}
	const auto richMessage = draft.vrich_message()
		? Iv::ParseRichPage(session, *draft.vrich_message())
		: std::shared_ptr<const Iv::RichPage>();
	const auto textWithTags = richMessage
		? TextWithTags()
		: TextWithTags{
			qs(draft.vmessage()),
			TextUtilities::ConvertEntitiesToTextTags(
				Api::EntitiesFromMTP(
					session,
					draft.ventities().value_or_empty()))
		};
	auto replyTo = draft.vreply_to()
		? ReplyToFromMTP(history, *draft.vreply_to())
		: FullReplyTo();
	replyTo.topicRootId = topicRootId;
	replyTo.monoforumPeerId = monoforumPeerId;
	auto webpage = WebPageDraft{
		.invert = draft.is_invert_media(),
		.removed = draft.is_no_webpage(),
	};
	const auto media = draft.vmedia();
	if (!richMessage && media && !webpage.removed) {
		media->match([&](const MTPDinputMediaWebPage &data) {
			const auto url = qs(data.vurl());
			if (url.isEmpty() && !webpage.invert) {
				return;
			}
			webpage.url = url;
			webpage.forceLargeMedia = data.is_force_large_media();
			webpage.forceSmallMedia = data.is_force_small_media();
			webpage.manual = !url.isEmpty()
				&& (webpage.invert
					|| webpage.forceLargeMedia
					|| webpage.forceSmallMedia);
			if (!url.isEmpty() && !webpage.manual) {
				webpage.cloudLink = WebPageDraft::CloudLink::Pending;
			}
		}, [](const auto &) {});
	}
	auto suggest = SuggestOptions();
	if (!history->suggestDraftAllowed()) {
		// Don't apply suggest options in unsupported chats.
	} else if (const auto suggested = draft.vsuggested_post()) {
		const auto &data = suggested->data();
		suggest.exists = 1;
		suggest.date = data.vschedule_date().value_or_empty();
		const auto price = CreditsAmountFromTL(data.vprice());
		suggest.priceWhole = price.whole();
		suggest.priceNano = price.nano();
		suggest.ton = price.ton() ? 1 : 0;
	}
	auto cloudDraft = std::make_unique<Draft>(
		textWithTags,
		replyTo,
		suggest,
		MessageCursor(Ui::kQFixedMax, Ui::kQFixedMax, Ui::kQFixedMax),
		std::move(webpage));
	cloudDraft->date = date;
	cloudDraft->richMessage = richMessage;
	cloudDraft->richMessageSummary = Iv::FlattenRichPageSummary(richMessage);

	if (richMessage && (topicRootId || !session->supportMode())) {
		const auto previous = history->cloudDraft(
			topicRootId,
			monoforumPeerId);
		if (previous && !previous->hasRichMessage()) {
			history->clearLocalDraft(topicRootId, monoforumPeerId);
		}
	}
	history->setCloudDraft(std::move(cloudDraft));
	history->applyCloudDraft(topicRootId, monoforumPeerId);
}

void ClearPeerCloudDraft(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId date) {
	const auto history = session->data().history(peerId);
	if (history->skipCloudDraftUpdate(topicRootId, monoforumPeerId, date)) {
		return;
	}
	const auto key = DraftKey::Local(topicRootId, monoforumPeerId);
	const auto cloud = history->cloudDraft(topicRootId, monoforumPeerId);
	const auto local = (cloud && cloud->hasRichMessage())
		? history->draft(key)
		: nullptr;
	auto kept = (local && !local->textWithTags.text.isEmpty())
		? std::make_unique<Draft>(*local)
		: nullptr;

	history->clearCloudDraft(topicRootId, monoforumPeerId);
	history->applyCloudDraft(topicRootId, monoforumPeerId);
	if (kept) {
		history->setDraft(key, std::move(kept));
	}
}

void SetChatLinkDraft(not_null<PeerData*> peer, TextWithEntities draft) {
	draft = PreventInlineBotQuery(std::move(draft));

	const auto textWithTags = TextWithTags{
		draft.text,
		TextUtilities::ConvertEntitiesToTextTags(draft.entities)
	};
	const auto cursor = MessageCursor{
		int(textWithTags.text.size()),
		int(textWithTags.text.size()),
		Ui::kQFixedMax
	};
	const auto history = peer->owner().history(peer->id);
	const auto topicRootId = MsgId();
	const auto monoforumPeerId = PeerId();
	history->setLocalDraft(std::make_unique<Draft>(
		textWithTags,
		FullReplyTo{
			.topicRootId = topicRootId,
			.monoforumPeerId = monoforumPeerId,
		},
		SuggestOptions(),
		cursor,
		WebPageDraft()));
	history->clearLocalEditDraft(topicRootId, monoforumPeerId);
	history->session().changes().entryUpdated(
		history,
		EntryUpdate::Flag::LocalDraftSet);
}

} // namespace Data

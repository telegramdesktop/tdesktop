/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_common.h"

#include "base/qt/qt_key_modifiers.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_histories.h"
#include "data/data_thread.h"
#include "history/history.h"

namespace Api {

MTPSuggestedPost SuggestToMTP(SuggestOptions suggest) {
	using Flag = MTPDsuggestedPost::Flag;
	return suggest.exists
		? MTP_suggestedPost(
			MTP_flags((suggest.date ? Flag::f_schedule_date : Flag())
				| (suggest.price().empty() ? Flag() : Flag::f_price)),
			StarsAmountToTL(suggest.price()),
			MTP_int(suggest.date))
		: MTPSuggestedPost();
}

bool SendOptions::sendSilent() const {
	return silent ? *silent : Core::App().settings().sendSilentByDefault();
}

SendAction::SendAction(
	not_null<Data::Thread*> thread,
	SendOptions options)
: history(thread->owningHistory())
, options(options)
, replyTo({ .messageId = { history->peer->id, thread->topicRootId() } }) {
	replyTo.topicRootId = replyTo.messageId.msg;
}

SendAction SendAction::FromOutsideChat(
		not_null<Data::Thread*> thread,
		SendOptions options) {
	auto result = SendAction(thread, options);
	result.replyTo.monoforumPeerId = thread->monoforumPeerId();
	result.clearDraft = false;
	result.fromOutsideChat = true;
	return result;
}

SendOptions DefaultSendWhenOnlineOptions() {
	auto result = SendOptions{ .scheduled = kScheduledUntilOnlineTimestamp };
	if (base::IsCtrlPressed()) {
		result.silent = true;
	}
	return result;
}

MTPInputReplyTo SendAction::mtpReplyTo() const {
	return Data::ReplyToForMTP(history, replyTo);
}

} // namespace Api

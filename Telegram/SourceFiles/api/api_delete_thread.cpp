/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_delete_thread.h"

#include "apiwrap.h"
#include "data/data_channel.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "main/main_session.h"

namespace Api {

void DeleteThread(not_null<Data::Thread*> thread) {
	const auto peer = thread->peer();
	const auto api = &thread->session().api();
	const auto weak = base::make_weak(thread);
	const auto done = [=](const MTPmessages_AffectedHistory &result) {
		const auto offset = api->applyAffectedHistory(peer, result);
		const auto strong = weak.get();
		if (!strong) {
			return;
		} else if (offset > 0) {
			DeleteThread(strong);
		} else if (const auto topic = strong->asTopic()) {
			topic->forum()->applyTopicDeleted(topic->rootId());
		} else if (const auto list = strong->asSublist()) {
			list->parent()->applySublistDeleted(list->sublistPeer());
		}
	};
	const auto fail = [=] {
		if (const auto strong = weak.get()) {
			strong->setPendingRemoval(false);
		}
	};
	if (const auto topic = thread->asTopic()) {
		auto request = MTPmessages_DeleteTopicHistory(
			peer->input(),
			MTP_int(topic->rootId()));
		api->request(std::move(request)).done(done).fail(fail).send();
	} else if (const auto list = thread->asSublist()) {
		const auto parent = list->parentChat();
		using Flag = MTPmessages_DeleteSavedHistory::Flag;
		auto request = MTPmessages_DeleteSavedHistory(
			MTP_flags(parent ? Flag::f_parent_peer : Flag(0)),
			parent ? parent->input() : MTPInputPeer(),
			list->sublistPeer()->input(),
			MTP_int(0), // max_id
			MTP_int(0), // min_date
			MTP_int(0)); // max_date
		api->request(std::move(request)).done(done).fail(fail).send();
	}
}

} // namespace Api

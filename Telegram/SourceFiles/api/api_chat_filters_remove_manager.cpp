/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_chat_filters_remove_manager.h"

#include "api/api_chat_filters.h"
#include "apiwrap.h"
#include "data/data_chat_filters.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "dialogs/dialogs_folder_undo.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"

namespace Api {

void RemoveChatFilter(
		not_null<Main::Session*> session,
		FilterId filterId,
		const std::vector<not_null<PeerData*>> &leave,
		Fn<void()> done,
		Fn<void()> fail) {
	const auto api = &session->api();
	const auto failed = [=] {
		if (fail) {
			fail();
		}
	};
	if (leave.empty()) {
		using Flag = MTPmessages_UpdateDialogFilter::Flag;
		auto request = MTPmessages_UpdateDialogFilter(
			MTP_flags(Flag(0)),
			MTP_int(filterId),
			MTPDialogFilter());
		api->request(
			std::move(request)
		).done([=](const MTPBool &result) {
			if (const auto &callback = mtpIsTrue(result) ? done : fail) {
				callback();
			}
		}).fail(failed).send();
	} else {
		auto peers = QVector<MTPInputPeer>();
		for (const auto &peer : leave) {
			peers.push_back(peer->input());
		}
		auto request = MTPchatlists_LeaveChatlist(
			MTP_inputChatlistDialogFilter(MTP_int(filterId)),
			MTP_vector<MTPInputPeer>(std::move(peers)));
		api->request(
			std::move(request)
		).done([=](const MTPUpdates &result) {
			api->applyUpdates(result);
			if (done) {
				done();
			}
		}).fail(failed).send();
	}
}

RemoveComplexChatFilter::RemoveComplexChatFilter() = default;

void RemoveComplexChatFilter::request(
		base::weak_qptr<Ui::RpWidget> widget,
		base::weak_ptr<Window::SessionController> weak,
		FilterId id) {
	const auto session = &weak->session();
	const auto &list = session->data().chatsFilters().list();
	const auto i = ranges::find(list, id, &Data::ChatFilter::id);
	const auto filter = (i != end(list)) ? *i : Data::ChatFilter();
	const auto has = filter.hasMyLinks();
	const auto confirm = [=](Fn<void()> action, bool onlyWhenHas = false) {
		if (!has && onlyWhenHas) {
			action();
			return;
		}
		weak->window().show(Ui::MakeConfirmBox({
			.text = (has
				? tr::lng_filters_delete_sure()
				: tr::lng_filters_remove_sure()),
			.confirmed = [=](Fn<void()> &&close) { close(); action(); },
			.confirmText = (has
				? tr::lng_box_delete()
				: tr::lng_filters_remove_yes()),
			.confirmStyle = &st::attentionBoxButton,
		}));
	};
	const auto simple = [=] {
		confirm([=] { Dialogs::RemoveFolderWithUndo(session, id, {}); });
	};
	const auto suggestRemoving = Api::ExtractSuggestRemoving(filter);
	if (suggestRemoving.empty()) {
		simple();
		return;
	} else if (_removingRequestId) {
		if (_removingId == id) {
			return;
		}
		session->api().request(_removingRequestId).cancel();
	}
	_removingId = id;
	_removingRequestId = session->api().request(
		MTPchatlists_GetLeaveChatlistSuggestions(
			MTP_inputChatlistDialogFilter(
				MTP_int(id)))
	).done(crl::guard(widget, [=, this](const MTPVector<MTPPeer> &result) {
		_removingRequestId = 0;
		const auto suggestRemovePeers = ranges::views::all(
			result.v
		) | ranges::views::transform([=](const MTPPeer &peer) {
			return session->data().peer(peerFromMTP(peer));
		}) | ranges::to_vector;
		const auto remove = [=](std::vector<not_null<PeerData*>> peers) {
			Dialogs::RemoveFolderWithUndo(session, id, std::move(peers));
		};
		const auto chosen = crl::guard(widget, remove);
		confirm(crl::guard(widget, [=] {
			Api::ProcessFilterRemove(
				weak,
				filter.title(),
				filter.iconEmoji(),
				suggestRemoving,
				suggestRemovePeers,
				chosen);
		}), true);
	})).fail(crl::guard(widget, [=, this] {
		_removingRequestId = 0;
		simple();
	})).send();
}

} // namespace Api

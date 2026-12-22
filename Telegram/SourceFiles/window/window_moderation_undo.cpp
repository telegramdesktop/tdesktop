/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_moderation_undo.h"

#include "api/api_chat_participants.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

namespace Window {
namespace {

struct Batch {
	std::vector<Fn<void()>> undo;
	bool cancelled = false;
};

void ReadParticipant(
		not_null<ChannelData*> channel,
		not_null<PeerData*> peer,
		Fn<void(std::optional<Api::ChatParticipant>)> done) {
	auto request = MTPchannels_GetParticipant(
		channel->inputChannel(),
		peer->input());
	channel->session().api().request(
		std::move(request)
	).done([=](const MTPchannels_ChannelParticipant &result) {
		done(Api::ChatParticipant(result.data().vparticipant(), peer));
	}).fail([=] { done(std::nullopt); }).send();
}

void RestorePermissions(
		not_null<ChannelData*> channel,
		not_null<PeerData*> peer,
		ChatRestrictionsInfo previous,
		ChatRestrictionsInfo applied,
		Fn<void(bool)> changed) {
	const auto failed = [=] {
		if (!channel->session().windows().empty()) {
			const auto window = channel->session().tryResolveWindow();
			window->showToast(tr::lng_undo_restrictions_changed(tr::now));
		}
	};
	const auto restore = [=](std::optional<Api::ChatParticipant> current) {
		if (!current
			|| current->id() != peer->id
			|| current->by() != channel->session().userId()
			|| !channel->canBanMembers()) {
			failed();
			return;
		}
		const auto rights = current->restrictions();
		const auto sameUntil = rights.until == applied.until
			|| (ChannelData::IsRestrictedForever(rights.until)
				&& ChannelData::IsRestrictedForever(applied.until));
		if (!sameUntil || rights.flags != applied.flags) {
			failed();
			return;
		}
		const auto expired = !ChannelData::IsRestrictedForever(previous.until)
			&& previous.until <= base::unixtime::now();
		const auto target = expired ? ChatRestrictionsInfo() : previous;
		const auto done = [=] {
			if (changed) {
				changed(bool(target.flags));
			}
		};
		Api::ChatParticipants::Restrict(
			channel,
			peer,
			rights,
			target,
			done,
			[=](const QString &) { failed(); });
	};
	ReadParticipant(channel, peer, restore);
}

void OfferUndo(
		const std::shared_ptr<Batch> &batch,
		not_null<ChannelData*> channel,
		bool ban,
		Fn<void()> undo) {
	if (batch->cancelled) {
		undo();
		return;
	}
	batch->undo.push_back(std::move(undo));
	if (batch->undo.size() != 1) {
		return;
	}
	auto action = UndoAction{
		.text = (ban
			? tr::lng_undo_ban
			: tr::lng_undo_restrictions)(tr::now, tr::marked),
		.undo = [=] {
			batch->cancelled = true;
			for (const auto &restore : base::take(batch->undo)) {
				restore();
			}
		},
		.chat = channel,
	};
	ShowUndoToast(&channel->session(), std::move(action));
}

} // namespace

ModerationAction MakeModerationAction(
		std::optional<ChatRestrictions> restrictions,
		Fn<void(bool)> changed) {
	const auto batch = std::make_shared<Batch>();
	return [=](not_null<PeerData*> peer, not_null<ChannelData*> chat) {
		const auto channel = (!restrictions && chat->isMonoforum())
			? chat->monoforumBroadcast()
			: chat.get();
		if (!channel || batch->cancelled) {
			return;
		}
		const auto apply = [=](std::optional<Api::ChatParticipant> before) {
			if (batch->cancelled) {
				return;
			}
			const auto old = before
				? before->restrictions()
				: ChatRestrictionsInfo();
			const auto rights = restrictions
				? ChatRestrictionsInfo(*restrictions, 0)
				: ChannelData::KickedRestrictedRights(peer);
			const auto reversible = before
				&& before->id() == peer->id
				&& !before->isCreatorOrAdmin()
				&& !before->isKicked()
				&& rights.flags
				&& (old.flags != rights.flags || old.until != rights.until);
			const auto done = [=] {
				if (changed) {
					changed(bool(rights.flags));
				}
				if (reversible) {
					const auto restore = [=] {
						RestorePermissions(
							channel,
							peer,
							old,
							rights,
							changed);
					};
					OfferUndo(batch, channel, !restrictions, restore);
				}
			};
			if (restrictions) {
				Api::ChatParticipants::Restrict(
					channel,
					peer,
					old,
					rights,
					done,
					nullptr);
			} else {
				channel->session().api().chatParticipants().kick(
					channel,
					peer,
					old,
					done);
			}
		};
		ReadParticipant(channel, peer, apply);
	};
}

} // namespace Window

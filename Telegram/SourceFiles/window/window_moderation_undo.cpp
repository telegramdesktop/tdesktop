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

using Restore = Fn<void(Fn<void()> failed)>;

struct Batch {
	std::vector<Restore> undo;
	bool cancelled = false;
	bool notified = false;
};

[[nodiscard]] bool SameRestrictions(
		ChatRestrictionsInfo a,
		ChatRestrictionsInfo b) {
	return a.flags == b.flags
		&& (a.until == b.until
			|| (ChannelData::IsRestrictedForever(a.until)
				&& ChannelData::IsRestrictedForever(b.until)));
}

void ReadParticipant(
		not_null<ChannelData*> channel,
		not_null<PeerData*> peer,
		Fn<void(std::optional<Api::ChatParticipant>)> done,
		Fn<void()> failed = nullptr) {
	auto request = MTPchannels_GetParticipant(
		channel->inputChannel(),
		peer->input());
	channel->session().api().request(
		std::move(request)
	).done([=](const MTPchannels_ChannelParticipant &result) {
		done(Api::ChatParticipant(result.data().vparticipant(), peer));
	}).fail([=](const MTP::Error &error) {
		if (!failed) {
			done(std::nullopt);
		} else if (!MTP::IgnoreError(error)) {
			failed();
		}
	}).send();
}

void RestorePermissions(
		not_null<ChannelData*> channel,
		not_null<PeerData*> peer,
		ChatRestrictionsInfo previous,
		ChatRestrictionsInfo applied,
		Fn<void(bool)> changed,
		Fn<void()> failed) {
	const auto restore = [=](std::optional<Api::ChatParticipant> current) {
		if (!current
			|| current->id() != peer->id
			|| current->by() != channel->session().userId()
			|| !channel->canBanMembers()) {
			failed();
			return;
		}
		const auto rights = current->restrictions();
		if (!SameRestrictions(rights, applied)) {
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
			[=](const MTP::Error &error) {
				if (!MTP::IgnoreError(error)) {
					failed();
				}
			});
	};
	ReadParticipant(channel, peer, restore, failed);
}

void OfferUndo(
		const std::shared_ptr<Batch> &batch,
		not_null<PeerData*> origin,
		bool ban,
		Restore undo) {
	const auto failed = [=] {
		if (!batch->notified && !origin->session().windows().empty()) {
			batch->notified = true;
			const auto window = origin->session().tryResolveWindow();
			window->showToast(tr::lng_undo_restrictions_changed(tr::now));
		}
	};
	if (batch->cancelled) {
		undo(failed);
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
				restore(failed);
			}
		},
		.chat = origin,
	};
	ShowUndoToast(&origin->session(), std::move(action));
}

} // namespace

ModerationAction MakeModerationAction(
		not_null<PeerData*> origin,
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
				&& !SameRestrictions(old, rights);
			const auto done = [=] {
				if (changed) {
					changed(bool(rights.flags));
				}
				if (reversible) {
					const auto restore = [=](Fn<void()> failed) {
						RestorePermissions(
							channel,
							peer,
							old,
							rights,
							changed,
							failed);
					};
					OfferUndo(batch, origin, !restrictions, restore);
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

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "inline_bots/bot_emoji_status_access.h"

#include "apiwrap.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/toast/toast.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

namespace InlineBots {
namespace {

void ToggleEmojiStatusAccess(
		not_null<UserData*> bot,
		bool enabled,
		Fn<void()> done,
		Fn<void(bool)> failed) {
	const auto info = bot->botInfo.get();
	info->emojiStatusAccessPending = true;
	info->canManageEmojiStatus = false;
	const auto finish = [=](bool success, bool notify) {
		info->emojiStatusAccessPending = false;
		info->canManageEmojiStatus = success ? enabled : !enabled;
		if (success) {
			done();
		} else {
			failed(notify);
		}
	};
	auto request = MTPbots_ToggleUserEmojiStatusPermission(
		bot->inputUser(),
		MTP_bool(enabled));
	bot->session().api().request(
		std::move(request)
	).done([=](const MTPBool &result) {
		finish(mtpIsTrue(result), true);
	}).fail([=](const MTP::Error &error) {
		finish(false, !MTP::IgnoreError(error));
	}).send();
}

void RevokeEmojiStatusAccess(
		not_null<UserData*> bot,
		QPointer<QWidget> parent,
		Fn<void(bool)> report) {
	if (!bot->botInfo || !bot->botInfo->canManageEmojiStatus) {
		return;
	}
	const auto failed = [=](bool notify) {
		bot->updateFullForced();
		if (!notify) {
			return;
		}
		const auto text = Lang::Hard::ServerError();
		if (parent && !parent->isHidden()) {
			Ui::Toast::Show(parent.data(), text);
		} else if (!bot->session().windows().empty()) {
			bot->session().tryResolveWindow()->showToast(text);
		}
	};
	ToggleEmojiStatusAccess(bot, false, [=] { report(false); }, failed);
}

} // namespace

void GrantEmojiStatusAccess(
		not_null<UserData*> bot,
		QWidget *parent,
		Fn<void(bool)> report) {
	const auto info = bot->botInfo.get();
	if (!info || info->emojiStatusAccessPending) {
		report(false);
		return;
	} else if (info->canManageEmojiStatus) {
		report(true);
		return;
	}
	const auto weak = QPointer<QWidget>(parent);
	const auto granted = [=] {
		auto action = Window::UndoAction{
			.text = tr::lng_bot_emoji_status_access_granted(
				tr::now,
				lt_bot,
				tr::bold(bot->name()),
				tr::marked),
			.undo = [=] { RevokeEmojiStatusAccess(bot, weak, report); },
		};
		Window::ShowUndoToast(
			&bot->session(),
			std::move(action),
			weak.data());
		report(true);
	};
	const auto failed = [=](bool) { report(false); };
	ToggleEmojiStatusAccess(bot, true, granted, failed);
}

} // namespace InlineBots

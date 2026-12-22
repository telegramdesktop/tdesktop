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
#include "window/window_undo_toast.h"

namespace InlineBots {
namespace {

void RevokeEmojiStatusAccess(
		not_null<UserData*> bot,
		QPointer<QWidget> parent,
		Fn<void(bool)> report) {
	if (!bot->botInfo || !bot->botInfo->canManageEmojiStatus) {
		return;
	}
	const auto failed = [=](bool notify) {
		bot->updateFullForced();
		if (parent && notify) {
			Ui::Toast::Show(parent.data(), Lang::Hard::ServerError());
		}
	};
	auto request = MTPbots_ToggleUserEmojiStatusPermission(
		bot->inputUser(),
		MTP_boolFalse());
	bot->session().api().request(
		std::move(request)
	).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			failed(true);
		} else if (bot->botInfo) {
			bot->botInfo->canManageEmojiStatus = false;
			report(false);
		}
	}).fail([=](const MTP::Error &error) {
		failed(!MTP::IgnoreError(error));
	}).send();
}

} // namespace

void GrantEmojiStatusAccess(
		not_null<UserData*> bot,
		QWidget *parent,
		Fn<void(bool)> report) {
	const auto weak = QPointer<QWidget>(parent);
	auto request = MTPbots_ToggleUserEmojiStatusPermission(
		bot->inputUser(),
		MTP_boolTrue());
	bot->session().api().request(
		std::move(request)
	).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result) || !bot->botInfo) {
			report(false);
			return;
		}
		bot->botInfo->canManageEmojiStatus = true;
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
	}).fail([=] { report(false); }).send();
}

} // namespace InlineBots

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/video_editor_hint.h"

#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "ui/chat/attach/attach_prepare.h"

namespace {

constexpr auto kCountPref = "video_editor_hint_count"_cs;
constexpr auto kMaxCount = 5;

} // namespace

QString VideoEditorHint::text(
		not_null<Main::Session*> session,
		const Ui::PreparedList &list) const {
	return ranges::any_of(list.files, &Ui::PreparedFile::canEditVideo)
		&& (session->local().readPref<int>(kCountPref) < kMaxCount)
			? tr::lng_edit_video_editor_hint(tr::now)
			: QString();
}

void VideoEditorHint::opened(not_null<Main::Session*> session) {
	if (_opened) {
		return;
	}
	_opened = true;
	auto &local = session->local();
	const auto count = local.readPref<int>(kCountPref);
	if (count < kMaxCount) {
		local.writePref<int>(kCountPref, count + 1);
	}
}

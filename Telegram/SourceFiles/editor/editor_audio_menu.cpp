/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/editor_audio_menu.h"

#include "editor/photo_editor_common.h"
#include "lang/lang_keys.h"
#include "ui/controls/menu_volume_item.h"
#include "ui/widgets/popup_menu.h"

#include "styles/style_editor.h"

namespace Editor {

base::unique_qptr<Ui::PopupMenu> CreateAudioMenu(
		not_null<QWidget*> parent,
		std::shared_ptr<AudioTrack> track,
		Fn<void()> volumeChanged,
		Fn<void()> remove) {
	auto result = base::make_unique_q<Ui::PopupMenu>(
		parent,
		st::photoEditorMediaMenu);
	Ui::AddVolumeAction(
		result.get(),
		track->volume,
		[=](float64 value) {
			track->volume = value;
			volumeChanged();
		},
		st::photoEditorAudioVolumeItem);
	result->addSeparator();
	result->addAction(
		tr::lng_photo_editor_audio_remove(tr::now),
		std::move(remove),
		&st::photoEditorMenuDelete);
	return result;
}

} // namespace Editor

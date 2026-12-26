/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/video_cover.h"

#include "chat_helpers/compose/compose_show.h"
#include "core/mime_type.h"
#include "data/data_session.h"
#include "editor/photo_editor_layer_widget.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/chat/attach/attach_prepare.h"

#include "styles/style_boxes.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

namespace Editor {

void EditVideoCover(
		not_null<QWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		CoverSource source,
		QSize dimensions,
		Fn<void(Ui::PreparedFile&&)> done) {
	const auto open = [=](Ui::PreparedList list) {
		if (list.files.empty()
			|| list.files.front().type != Ui::PreparedFile::Type::Photo) {
			show->showToast(tr::lng_bad_photo(tr::now));
			return;
		}
		const auto file = std::make_shared<Ui::PreparedFile>(
			std::move(list.files.front()));
		OpenWithPreparedFile(
			parent,
			show,
			file.get(),
			st::sendMediaPreviewSize,
			[=](bool ok) {
				if (ok) {
					done(std::move(*file));
				}
			},
			PhotoSideLimit(true),
			dimensions);
	};
	if (source == CoverSource::Clipboard) {
		const auto data = QGuiApplication::clipboard()->mimeData();
		auto read = data ? Core::ReadMimeImage(data) : Core::MimeImageData();
		if (!read) {
			show->showToast(tr::lng_bad_photo(tr::now));
			return;
		}
		open(
			Storage::PrepareMediaFromImage(
				std::move(read.image),
				std::move(read.content),
				st::sendMediaPreviewSize));
		return;
	}
	FileDialog::GetOpenPath(
		parent.get(),
		tr::lng_choose_cover(tr::now),
		FileDialog::ImagesFilter(),
		crl::guard(parent, [=](FileDialog::OpenResult &&result) {
			auto list = Storage::PreparedFileFromFilesDialog(
				std::move(result),
				[](const Ui::PreparedList &) { return true; },
				[=](tr::phrase<> text) { show->showToast(text(tr::now)); },
				st::sendMediaPreviewSize,
				show->session().premium());
			if (list) {
				open(std::move(*list));
			}
		}));
}

void EditPreparedVideoCover(
		not_null<QWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		CoverSource source,
		not_null<Ui::PreparedList*> list,
		int index,
		Fn<void()> done) {
	if (index < 0 || index >= int(list->files.size())) {
		return;
	}
	auto &entry = list->files[index];
	if (!entry.information || !entry.isVideoFile()) {
		return;
	}
	if (!entry.id) {
		entry.id = show->session().data().nextLocalMessageId().bare;
	}
	const auto id = entry.id;
	using Video = Ui::PreparedFileInformation::Video;
	EditVideoCover(
		parent,
		show,
		source,
		v::get<Video>(entry.information->media).thumbnail.size(),
		[=](Ui::PreparedFile &&cover) {
			const auto i = ranges::find(
				list->files,
				id,
				&Ui::PreparedFile::id);
			if (i != end(list->files)) {
				i->videoCover = std::make_unique<Ui::PreparedFile>(
					std::move(cover));
				done();
			}
		});
}

} // namespace Editor

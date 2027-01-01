/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/send_files_box_undo.h"

#include "base/random.h"
#include "lang/lang_keys.h"
#include "ui/widgets/fields/input_field.h"

namespace SendFiles {

void RemovedFile::take(
		Ui::PreparedList &list,
		int index,
		not_null<Ui::InputField*> field) {
	auto &files = list.files;
	_files.files.push_back(std::move(files[index]));
	files.erase(begin(files) + index);
	if (!files.empty()
		&& index == files.size()
		&& !files.back().caption.empty()) {
		auto &last = files.back();
		if (!last.id) {
			last.id = base::RandomValue<int64>();
		}
		_previousId = last.id;
		_caption = base::take(last.caption);
		if (!last.isSticker()) {
			_previousField = field->getTextWithTags();
			field->setTextWithTags(_caption);
		}
	}
}

void RemovedFile::restore(
		Ui::PreparedList &list,
		int index,
		not_null<Ui::InputField*> field) {
	auto &files = list.files;
	if (_previousId) {
		const auto i = ranges::find(
			files,
			_previousId,
			&Ui::PreparedFile::id);
		const auto atEnd = (index == files.size());
		const auto restoreCaption = (i != end(files) && i->caption.empty());
		const auto promoted = _previousField
			&& atEnd
			&& restoreCaption
			&& (i + 1 == end(files));
		if (restoreCaption) {
			i->caption = (promoted && !field->isHidden())
				? field->getTextWithAppliedMarkdown()
				: _caption;
		}
		if (_previousField && !atEnd) {
			_files.files.front().caption = *_previousField;
			if (restoreCaption && field->getTextWithTags() == _caption) {
				field->setTextWithTags({});
			}
		} else if (_previousField
			&& (promoted || field->getTextWithTags() == _caption)) {
			field->setTextWithTags(*_previousField);
		}
	}
	files.insert(begin(files) + index, std::move(_files.files.front()));
}

TextWithEntities RemovedFile::text() const {
	using Type = Ui::PreparedFile::Type;
	const auto type = _files.files.front().type;
	return (type == Type::Photo
		? tr::lng_undo_photo_removed
		: type == Type::Video
		? tr::lng_undo_video_removed
		: tr::lng_undo_file_removed)(tr::now, tr::marked);
}

} // namespace SendFiles

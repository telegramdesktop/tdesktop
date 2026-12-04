/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/emoji_pack_source.h"

#include "chat_helpers/tabbed_selector.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_document.h"
#include "ui/widgets/fields/input_field.h"

#include <QtGui/QTextBlock>
#include <QtWidgets/QTextEdit>

namespace ChatHelpers {
namespace {

constexpr auto kFromEmojiPack = QTextFormat::UserProperty + 0x100;

} // namespace

void InsertEmojiFromPicker(
		not_null<Ui::InputField*> field,
		const FileChosen &chosen) {
	const auto sticker = chosen.document->sticker();
	if (!sticker || sticker->alt.isEmpty()) {
		return;
	} else if (!chosen.options.fromStickerSet) {
		Data::InsertCustomEmoji(field, chosen.document);
		return;
	}
	auto cursor = field->textCursor();
	const auto start = cursor.selectionStart();
	cursor.beginEditBlock();
	Data::InsertCustomEmoji(field, chosen.document);
	cursor.setPosition(start);
	cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
	auto format = QTextCharFormat();
	format.setProperty(kFromEmojiPack, true);
	cursor.mergeCharFormat(format);
	cursor.endEditBlock();
}

bool HasEmojiFromPack(not_null<Ui::InputField*> field) {
	if (field->getTextWithTags().tags.isEmpty()) {
		return false;
	}
	const auto document = field->rawTextEdit()->document();
	for (auto block = document->begin()
		; block.isValid()
		; block = block.next()) {
		for (auto i = block.begin(); !i.atEnd(); ++i) {
			const auto format = i.fragment().charFormat();
			if (format.objectType() == Ui::InputField::kCustomEmojiFormat
				&& format.hasProperty(kFromEmojiPack)) {
				return true;
			}
		}
	}
	return false;
}

} // namespace ChatHelpers

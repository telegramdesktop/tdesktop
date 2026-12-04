/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_pack_picker.h"

#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/tabbed_selector.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "window/window_session_controller.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"

void ShowStickerPackPicker(
		std::shared_ptr<ChatHelpers::Show> show,
		Data::StickersType type,
		Fn<void(not_null<DocumentData*>)> chosen) {
	const auto emoji = (type == Data::StickersType::Emoji);
	auto content = Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(emoji
			? tr::lng_emoji_add_existing()
			: tr::lng_stickers_add_existing());
		box->setWidth(st::boxWideWidth);
		box->setCloseByOutsideClick(false);
		using Selector = ChatHelpers::TabbedSelector;
		auto widget = object_ptr<Selector>(
			box,
			show,
			Window::GifPauseReason::Layer,
			emoji ? Selector::Mode::CustomEmojiOnly
				: Selector::Mode::StickersOnly);
		widget->setRoundRadius(0);
		widget->setCurrentPeer(show->session().user().get());
		widget->resize(box->width(), st::emojiPanMinHeight);
		const auto selector = box->addRow(std::move(widget), QMargins());
		selector->showStarted();
		box->setShowFinishedCallback([=] { selector->afterShown(); });
		box->boxClosing() | rpl::on_next([=] {
			selector->beforeHiding();
		}, selector->lifetime());
		auto selections = emoji
			? selector->customEmojiChosen()
			: selector->fileChosen();
		std::move(selections) | rpl::on_next([=](
				const ChatHelpers::FileChosen &entry) {
			if (entry.document->sticker()) {
				chosen(entry.document);
				box->closeBox();
			}
		}, selector->lifetime());
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	});
	show->showBox(std::move(content));
}

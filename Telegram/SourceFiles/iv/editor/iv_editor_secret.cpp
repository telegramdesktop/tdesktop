/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/editor/iv_editor_secret.h"

#include "chat_helpers/compose/compose_show.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "ui/boxes/confirm_box.h"

namespace Iv::Editor {
namespace {

void RetainMediaCaptions(RichPage::Block &block) {
	using Kind = RichPage::BlockKind;
	switch (block.kind) {
	case Kind::File:
	case Kind::Photo:
	case Kind::Video:
	case Kind::Audio:
	case Kind::Map:
	case Kind::GroupedMedia:
		block = RichPage::Block{
			.kind = Kind::Paragraph,
			.text = std::move(block.caption),
		};
		return;
	default:
		break;
	}
	for (auto &child : block.blocks) {
		RetainMediaCaptions(child);
	}
	for (auto &item : block.listItems) {
		for (auto &child : item.blocks) {
			RetainMediaCaptions(child);
		}
	}
}

} // namespace

TextWithEntities SecretChatFallbackText(RichPage page) {
	for (auto &block : page.blocks) {
		RetainMediaCaptions(block);
	}
	return FlattenRichPageToSimpleText(page, false);
}

bool SubmitSecretChatArticle(
		std::shared_ptr<ChatHelpers::Show> show,
		const RichPage &page,
		Fn<bool(TextWithEntities)> send,
		Fn<void()> close) {
	if (auto simple = SerializeAsSimple(page, &show->session())) {
		return send(std::move(*simple));
	}
	auto text = SecretChatFallbackText(page);
	if (text.empty()) {
		show->showToast(tr::lng_secret_article_empty(tr::now));
		return false;
	}
	show->show(Ui::MakeConfirmBox({
		.text = tr::lng_secret_article_send_text(),
		.confirmed = [=, text = std::move(text)](Fn<void()> closeBox) {
			closeBox();
			if (send(text)) {
				close();
			}
		},
		.confirmText = tr::lng_send_button(),
	}));
	return false;
}

} // namespace Iv::Editor

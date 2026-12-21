/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_ttl_button.h"

#include "boxes/secret_chat_ttl_box.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_ttl_validator.h"
#include "secret_chats/secret_chats_instance.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/text/format_values.h"
#include "ui/widgets/popup_menu.h"

#include "styles/style_chat_helpers.h"

namespace HistoryView::Controls {

TTLButton::TTLButton(
	not_null<Ui::RpWidget*> parent,
	std::shared_ptr<Ui::Show> show,
	not_null<PeerData*> peer)
: _show(show)
, _peer(peer)
, _button(parent, st::historyMessagesTTL) {

	if (peer->isSecretChat()) {
		_button.setClickedCallback([=] { showSecretChatTtlBox(); });
	} else {
		const auto validator = TTLMenu::TTLValidator(
			std::move(
			show),
			peer);
		_button.setClickedCallback([=] {
			if (!validator.can()) {
				validator.showToast();
				return;
			}
			validator.showBox();
		});
	}

	_button.setAccessibleName(peer->isSecretChat()
		? tr::lng_secret_chat_ttl_title(tr::now)
		: tr::lng_manage_messages_ttl_title(tr::now));

	peer->session().changes().peerFlagsValue(
		peer,
		Data::PeerUpdate::Flag::MessagesTTL
	) | rpl::on_next([=] {
		const auto ttl = peer->messagesTTL();
		_button.setText(ttl
			? Ui::FormatTTLBadge(ttl)
			: tr::lng_secret_chat_ttl_off(tr::now));
		_button.setAccessibleDescription(ttl
			? Ui::FormatTTL(ttl)
			: tr::lng_settings_ttl_after_off(tr::now));
		_button.accessibilityDescriptionChanged();
	}, _button.lifetime());
}

void TTLButton::showSecretChatTtlBox() {
	const auto secretChat = _peer->asSecretChat();
	if (!secretChat || secretChat->state() != SecretChatState::Ready) {
		return;
	}
	const auto set = [=](TimeId period) {
		secretChat->session().secretChats().postUserAction([=] {
			return secretChat->session().secretChats().setTTL(
				secretChat,
				period);
		});
	};
	_show->showBox(Box(SecretChatTtlBox, secretChat->messagesTTL(), set));
}

void TTLButton::show() {
	_button.show();
}

void TTLButton::hide() {
	_button.hide();
}

void TTLButton::setVisible(bool visible) {
	_button.setVisible(visible);
}

bool TTLButton::isVisible() const {
	return _button.isVisible();
}

bool TTLButton::isHidden() const {
	return _button.isHidden();
}

void TTLButton::move(int x, int y) {
	_button.move(x, y);
}

int TTLButton::width() const {
	return _button.width();
}

} // namespace HistoryView::Controls

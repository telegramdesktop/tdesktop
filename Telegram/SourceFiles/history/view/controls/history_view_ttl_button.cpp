/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_ttl_button.h"

#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_ttl_validator.h"
#include "secret_chats/secret_chats_instance.h"
#include "ui/text/format_values.h"
#include "ui/widgets/popup_menu.h"

#include "styles/style_chat_helpers.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kSecretChatTTLSecondsMax = 30;

[[nodiscard]] std::vector<TimeId> SecretChatTTLValues() {
	auto result = std::vector<TimeId>();
	for (auto i = 1; i <= kSecretChatTTLSecondsMax; ++i) {
		result.push_back(i);
	}
	result.push_back(60);
	result.push_back(3600);
	result.push_back(86400);
	result.push_back(7 * 86400);
	return result;
}

} // namespace

TTLButton::TTLButton(
	not_null<Ui::RpWidget*> parent,
	std::shared_ptr<Ui::Show> show,
	not_null<PeerData*> peer)
: _peer(peer)
, _button(parent, st::historyMessagesTTL) {

	if (peer->isSecretChat()) {
		_button.setClickedCallback([=] { showSecretChatMenu(); });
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

	peer->session().changes().peerFlagsValue(
		peer,
		Data::PeerUpdate::Flag::MessagesTTL
	) | rpl::on_next([=] {
		_button.setText(peer->messagesTTL()
			? Ui::FormatTTLBadge(peer->messagesTTL())
			: QString());
	}, _button.lifetime());
}

void TTLButton::showSecretChatMenu() {
	const auto secretChat = _peer->asSecretChat();
	if (!secretChat || secretChat->state() != SecretChatState::Ready) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(&_button);
	const auto set = [=](TimeId period) {
		secretChat->session().secretChats().setTTL(
			secretChat,
			period);
	};
	_menu->addAction(
		tr::lng_manage_messages_ttl_disable(tr::now),
		[=] { set(0); });
	for (const auto period : SecretChatTTLValues()) {
		_menu->addAction(Ui::FormatTTL(period), [=] { set(period); });
	}
	_menu->popup(QCursor::pos());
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

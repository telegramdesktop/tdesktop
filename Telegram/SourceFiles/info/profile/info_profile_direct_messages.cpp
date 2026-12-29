/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_direct_messages.h"

#include "boxes/peers/edit_peer_info_box.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "dialogs/ui/dialogs_layout.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_blocks.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/abstract_button.h"
#include "window/window_session_controller.h"

#include "styles/style_dialogs.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

#include <QtGui/QContextMenuEvent>

namespace Info::Profile {
namespace {

class DirectMessagesButton final : public Ui::AbstractButton {
public:
	DirectMessagesButton(
		QWidget *parent,
		not_null<History*> history,
		Fn<void()> edit);

private:
	void onStateChanged(State was, StateChangeSource source) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void paintEvent(QPaintEvent *e) override;

	Dialogs::Row _row;
	Fn<void()> _edit;
	base::unique_qptr<Ui::PopupMenu> _menu;

};

DirectMessagesButton::DirectMessagesButton(
	QWidget *parent,
	not_null<History*> history,
	Fn<void()> edit)
: Ui::AbstractButton(parent)
, _row(history, 0, 0)
, _edit(std::move(edit)) {
	_row.recountHeight(1., 0);
	resize(width(), _row.height());
}

void DirectMessagesButton::onStateChanged(
		State was,
		StateChangeSource source) {
	if (isDown() == bool(was & StateFlag::Down)) {
		return;
	} else if (!isDown()) {
		_row.stopLastRipple();
	} else if (source == StateChangeSource::ByPress) {
		_row.addRipple(
			mapFromGlobal(QCursor::pos()),
			size(),
			[=] { update(); });
	}
}

void DirectMessagesButton::contextMenuEvent(QContextMenuEvent *e) {
	const auto channel = _row.history()->peer->monoforumBroadcast();
	if (!channel || !channel->canEditInformation()) {
		return;
	}
	_menu.emplace(this, st::popupMenuWithIcons);
	_menu->addAction(
		tr::lng_menu_settings(tr::now),
		_edit,
		&st::menuIconSettings);
	_menu->popup(e->globalPos());
}

void DirectMessagesButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto context = Dialogs::Ui::PaintContext{
		.st = &st::communityInfoDialogRow,
		.currentBg = st::windowBg,
		.now = crl::now(),
		.width = width(),
		.selected = isOver(),
		.displayUnreadInfo = true,
	};
	Dialogs::Ui::RowPainter::Paint(p, &_row, nullptr, context);
}

void AddRow(
		not_null<Ui::VerticalLayout*> layout,
		not_null<Window::SessionNavigation*> navigation,
		not_null<ChannelData*> inbox,
		Fn<void()> edit) {
	const auto history = inbox->owner().history(inbox);
	const auto button = layout->add(
		object_ptr<DirectMessagesButton>(layout, history, std::move(edit)));
	button->setAccessibleName(tr::lng_manage_monoforum(tr::now));
	button->setClickedCallback([=] {
		navigation->showPeerHistory(
			history,
			Window::SectionShow::Way::Forward);
	});
	inbox->session().changes().entryUpdates(
		history,
		Data::EntryUpdate::Flag::Repaint
	) | rpl::on_next([=] { button->update(); }, button->lifetime());
	history->requestChatListMessage();
}

} // namespace

void AddDirectMessages(
		Ui::VerticalBlocks &blocks,
		not_null<Window::SessionNavigation*> navigation,
		not_null<ChannelData*> channel,
		Fn<void()> editInBox) {
	using Flag = Data::PeerUpdate::Flag;
	const auto parent = blocks.layout();
	auto wrap = object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent));
	const auto raw = wrap.data();
	channel->session().changes().peerFlagsValue(
		channel,
		Flag::MonoforumLink | Flag::Rights
	) | rpl::map([=]() -> rpl::producer<ChannelData*> {
		const auto inbox = channel->monoforumLink();
		const auto allowed = editInBox
			? channel->canEditInformation()
			: channel->canAccessMonoforum();
		if (!allowed || !inbox) {
			return rpl::single<ChannelData*>(nullptr);
		}
		return inbox->flagsValue() | rpl::map([=] {
			return inbox->monoforumDisabled() ? nullptr : inbox;
		});
	}) | rpl::flatten_latest(
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](ChannelData *inbox) {
		raw->entity()->clear();
		if (inbox) {
			const auto edit = editInBox ? editInBox : [=] {
				ShowEditDirectMessages(navigation, channel);
			};
			AddRow(raw->entity(), navigation, inbox, edit);
		}
		raw->toggle(inbox != nullptr, anim::type::instant);
	}, raw->lifetime());
	blocks.addSeparator();
	blocks.add(std::move(wrap), raw->toggledValue());
	blocks.addSeparator();
}

} // namespace Info::Profile

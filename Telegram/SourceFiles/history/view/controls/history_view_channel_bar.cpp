/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_channel_bar.h"

#include "api/api_news_feed.h"
#include "apiwrap.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_mute.h"
#include "ui/boxes/confirm_box.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_peer_menu.h"

#include <QtGui/QScreen>

#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

namespace HistoryView {
namespace {

[[nodiscard]] rpl::producer<QString> StateLabel(ChannelBarState state) {
	switch (state) {
	case ChannelBarState::AddToNews:
		return tr::lng_channel_add_to_news(tr::upper);
	case ChannelBarState::AddedToNews:
		return tr::lng_channel_added_to_news(tr::upper);
	case ChannelBarState::AddedToChats:
		return tr::lng_channel_added_to_chats(tr::upper);
	case ChannelBarState::None:
		break;
	}
	Unexpected("State in StateLabel.");
}

[[nodiscard]] ChannelBarState CurrentState(not_null<ChannelData*> channel) {
	if (!Api::UsesNewsSubscription(channel)) {
		return ChannelBarState::None;
	} else if (channel->inNews()) {
		return ChannelBarState::AddedToNews;
	} else if (!channel->amIn()) {
		return ChannelBarState::AddToNews;
	} else if (!channel->canPostMessages()) {
		return ChannelBarState::AddedToChats;
	}
	return ChannelBarState::None;
}

[[nodiscard]] QRect MenuBounds(not_null<QWidget*> widget) {
	const auto window = widget->window();
	const auto result = QRect(window->mapToGlobal(QPoint()), window->size());
	const auto screen = window->screen();
	const auto bounded = screen
		? result.intersected(screen->availableGeometry())
		: result;
	return bounded.isEmpty() ? result : bounded;
}

void DismissOnChanges(
		not_null<Ui::PopupMenu*> menu,
		not_null<History*> history) {
	using PeerFlag = Data::PeerUpdate::Flag;
	const auto changes = &history->session().changes();
	rpl::merge(
		changes->peerUpdates(
			history->peer,
			PeerFlag::ChannelAmIn | PeerFlag::Rights | PeerFlag::Notifications
		) | rpl::to_empty,
		changes->historyUpdates(
			history,
			Data::HistoryUpdate::Flag::Folder
		) | rpl::to_empty
	) | rpl::on_next([=] {
		menu->hideMenu();
	}, menu->lifetime());
}

void RemoveFromNews(
		not_null<ChannelData*> channel,
		std::shared_ptr<ChatHelpers::Show> show) {
	if (CurrentState(channel) != ChannelBarState::AddedToNews) {
		return;
	} else if (channel->hasUsername()) {
		channel->session().api().leaveChannel(channel);
		return;
	}
	show->showBox(Ui::MakeConfirmBox({
		.text = tr::lng_channel_remove_from_news_sure(),
		.confirmed = [=](Fn<void()> close) {
			if (CurrentState(channel) == ChannelBarState::AddedToNews) {
				channel->session().api().leaveChannel(channel);
			}
			close();
		},
		.confirmText = tr::lng_box_remove(),
		.confirmStyle = &st::attentionBoxButton,
		.title = tr::lng_channel_remove_from_news(),
	}));
}

void FillNewsMenu(
		not_null<Ui::PopupMenu*> menu,
		not_null<ChannelData*> channel,
		std::shared_ptr<ChatHelpers::Show> show) {
	const auto addAction = Ui::Menu::CreateAddActionCallback(menu);
	addAction(tr::lng_channel_add_to_chats(tr::now), [=] {
		if (CurrentState(channel) == ChannelBarState::AddedToNews) {
			channel->session().api().joinChannel(
				channel,
				ApiWrap::JoinChannelMode::Chats);
		}
	}, &st::menuIconChatsAdd);
	addAction({
		.text = tr::lng_channel_remove_from_news(tr::now),
		.handler = [=] { RemoveFromNews(channel, show); },
		.icon = &st::menuIconNewsRemoveAttention,
		.isAttention = true,
	});
}

void FillChatsMenu(
		not_null<Ui::PopupMenu*> menu,
		not_null<History*> history,
		not_null<ChannelData*> channel,
		std::shared_ptr<ChatHelpers::Show> show) {
	const auto allowed = [=] {
		return (CurrentState(channel) == ChannelBarState::AddedToChats);
	};
	const auto canArchive = [=] {
		return Window::CanArchive(history, channel);
	};
	const auto addAction = Ui::Menu::CreateAddActionCallback(menu);
	const auto muted = history->muted();
	addAction((muted
		? tr::lng_channel_notify(tr::now)
		: tr::lng_channel_do_not_notify(tr::now)), [=] {
		if (allowed() && history->muted() == muted) {
			MuteMenu::ToggleMuteForever(history);
		}
	}, muted ? &st::menuIconUnmute : &st::menuIconMute);
	const auto archived = Window::IsArchived(history);
	const auto archive = addAction((archived
		? tr::lng_archived_remove(tr::now)
		: tr::lng_archived_add(tr::now)), [=] {
		if (allowed()
			&& canArchive()
			&& Window::IsArchived(history) == archived) {
			Window::ToggleHistoryArchived(show, history, !archived);
		}
	}, archived ? &st::menuIconUnarchive : &st::menuIconArchive);
	archive->setEnabled(canArchive());
	addAction({
		.text = tr::lng_channel_remove_from_chats(tr::now),
		.handler = [=] {
			if (allowed()) {
				channel->session().api().moveChannelToNews(channel);
			}
		},
		.icon = &st::menuIconChatsRemoveAttention,
		.isAttention = true,
	});
}

} // namespace

ChannelBarButton::ChannelBarButton(
	QWidget *parent,
	const QString &text,
	const style::FlatButton &st)
: FlatButton(parent, text, st)
, _st(st) {
}

ChannelBarButton::~ChannelBarButton() = default;

ChannelBarState ChannelBarButton::channelState() const {
	return _channelState;
}

void ChannelBarButton::setChannelState(ChannelBarState state, bool muted) {
	hideMenu();
	_muted = muted;
	if (_channelState != state) {
		_channelState = state;
		if (state == ChannelBarState::None) {
			_labelLifetime.destroy();
		} else {
			_labelLifetime = StateLabel(
				state
			) | rpl::on_next([=](const QString &label) {
				_label = label;
				setText(label);
			});
		}
	}
	update();
}

void ChannelBarButton::showMenu(Fn<void(not_null<Ui::PopupMenu*>)> fill) {
	if (_menu) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	fill(_menu.get());
	_menu->setForcedVerticalOrigin(Ui::PopupMenu::VerticalOrigin::Bottom);

	const auto bar = QRect(mapToGlobal(QPoint()), size());
	const auto bounds = MenuBounds(this);
	const auto anchor = QPoint(bar.x() + bar.width() / 2, bar.y());
	if (!_menu->prepareGeometryFor(anchor)) {
		_menu = nullptr;
		return;
	}
	if (_menu->inner().width() > bounds.width()) {
		const auto &padding = st::popupMenuWithIcons.scrollPadding;
		_menu->setForceWidth(
			bounds.width() - padding.left() - padding.right());
		_menu->prepareGeometryFor(anchor);
	}
	const auto inner = _menu->inner();
	const auto left = std::clamp(
		bar.x() + (bar.width() - inner.width()) / 2,
		bounds.x(),
		std::max(bounds.x(), bounds.x() + bounds.width() - inner.width()));
	_menu->move(left - inner.x(), bar.y() - inner.height() - inner.y());
	_menu->popupPrepared();
}

void ChannelBarButton::hideMenu() {
	if (_menu) {
		_menu->hideMenu();
	}
}

void ChannelBarButton::paintEvent(QPaintEvent *e) {
	if (_channelState == ChannelBarState::None) {
		FlatButton::paintEvent(e);
		return;
	}
	auto p = QPainter(this);

	const auto over = isOver();
	const auto inner = QRect(0, height() - _st.height, width(), _st.height);
	p.fillRect(inner, over ? _st.overBgColor : _st.bgColor);

	paintRipple(p, 0, 0);

	const auto &font = over ? _st.overFont : _st.font;
	p.setFont(font);
	p.setRenderHint(QPainter::TextAntialiasing);

	const auto add = (_channelState == ChannelBarState::AddToNews);
	const auto chats = (_channelState == ChannelBarState::AddedToChats);
	const auto leading = add
		? &st::historyChannelBarAddIcon
		: !chats
		? nullptr
		: _muted
		? &st::historyChannelBarMutedIcon
		: &st::historyChannelBarUnmutedIcon;
	const auto leadingSkip = add
		? st::historyChannelBarAddSkip
		: chats
		? st::historyChannelBarBellSkip
		: 0;
	const auto trailing = add ? nullptr : &st::historyChannelBarArrowIcon;
	const auto trailingSkip = add ? 0 : st::historyChannelBarArrowSkip;
	const auto leadingWidth = leading ? leading->width() : 0;
	const auto trailingWidth = trailing ? trailing->width() : 0;
	const auto edge = std::max(
		st::historyGiftToChannel.width,
		st::historyDirectMessage.width);
	const auto available = std::max(
		width()
			- 2 * edge
			- leadingWidth
			- leadingSkip
			- trailingSkip
			- trailingWidth,
		0);
	const auto full = font->width(_label);
	const auto fits = (full <= available);
	const auto label = fits ? _label : font->elided(_label, available);
	const auto labelWidth = fits ? full : font->width(label);
	const auto group = leadingWidth
		+ leadingSkip
		+ labelWidth
		+ trailingSkip
		+ trailingWidth;
	const auto outer = width();
	const auto left = (outer - group) / 2;
	const auto textLeft = left + leadingWidth + leadingSkip;
	if (leading) {
		leading->paint(
			p,
			left,
			inner.y() + (_st.height - leading->height()) / 2,
			outer);
	}
	p.setPen(add
		? (over ? _st.overColor : _st.color)
		: st::historyChannelBarFg);
	auto option = QTextOption(style::al_top);
	option.setWrapMode(QTextOption::NoWrap);
	p.drawText(
		style::rtlrect(
			textLeft,
			inner.y() + _st.textTop,
			labelWidth,
			_st.height - _st.textTop,
			outer),
		label,
		option);
	if (trailing) {
		trailing->paint(
			p,
			textLeft + labelWidth + trailingSkip,
			inner.y() + (_st.height - trailing->height()) / 2,
			outer);
	}
}

void ChannelBarButton::hideEvent(QHideEvent *e) {
	hideMenu();
	FlatButton::hideEvent(e);
}

void UpdateJoinBarButton(
		not_null<ChannelBarButton*> button,
		not_null<ChannelData*> channel) {
	if (Api::UsesNewsSubscription(channel)) {
		button->setChannelState(channel->inNews()
			? ChannelBarState::AddedToNews
			: ChannelBarState::AddToNews);
		return;
	}
	button->setChannelState(ChannelBarState::None);
	button->setText(channel->isBroadcast()
		? tr::lng_profile_join_channel(tr::now, tr::upper)
		: (channel->requestToJoin() && !channel->amCreator())
		? tr::lng_profile_apply_to_join_group(tr::now, tr::upper)
		: tr::lng_profile_join_group(tr::now, tr::upper));
}

void UpdateMuteBarButton(
		not_null<ChannelBarButton*> button,
		not_null<History*> history) {
	const auto muted = history->muted();
	if (Api::UsesNewsSubscription(history->peer)) {
		button->setChannelState(ChannelBarState::AddedToChats, muted);
		return;
	}
	button->setChannelState(ChannelBarState::None);
	button->setText(muted
		? tr::lng_channel_unmute(tr::now, tr::upper)
		: tr::lng_channel_mute(tr::now, tr::upper));
}

bool HandleChannelBarClick(
		not_null<ChannelBarButton*> button,
		not_null<History*> history,
		std::shared_ptr<ChatHelpers::Show> show) {
	const auto channel = history->peer->asBroadcast();
	if (!channel) {
		return false;
	}
	const auto state = button->channelState();
	if (state != CurrentState(channel)) {
		return true;
	} else if (state == ChannelBarState::None) {
		return false;
	} else if (state == ChannelBarState::AddToNews) {
		channel->session().api().joinChannel(
			channel,
			ApiWrap::JoinChannelMode::News);
	} else {
		button->showMenu([=](not_null<Ui::PopupMenu*> menu) {
			if (state == ChannelBarState::AddedToNews) {
				FillNewsMenu(menu, channel, show);
			} else {
				FillChatsMenu(menu, history, channel, show);
			}
			DismissOnChanges(menu, history);
		});
	}
	return true;
}

} // namespace HistoryView

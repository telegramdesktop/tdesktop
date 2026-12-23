/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_quick_action.h"

#include "apiwrap.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_community.h"
#include "data/data_histories.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "dialogs/ui/dialogs_quick_action_context.h"
#include "dialogs/dialogs_entry.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "main/main_session.h"
#include "menu/menu_mark_as_read.h"
#include "menu/menu_mute.h"
#include "ui/toast/toast.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"

namespace Dialogs {
namespace {

[[nodiscard]] style::font FitSwipeActionFont(
		const QString &text,
		int availableWidth) {
	constexpr auto kNormalFontSize = 13;
	constexpr auto kMinFontSize = 5;
	for (auto i = kNormalFontSize; i >= kMinFontSize; --i) {
		auto font = style::font(
			style::ConvertScale(i, style::Scale()),
			st::semiboldFont->flags(),
			st::semiboldFont->family());
		if (font->width(text) <= availableWidth || i == kMinFontSize) {
			return font;
		}
	}
	Unexpected("FitSwipeActionFont: can't find font.");
}

const style::font &SwipeActionFont(
		const QString &label,
		int availableWidth) {
	struct Entry final {
		QString label;
		int availableWidth = 0;
		style::font font;
	};
	static auto Fonts = std::vector<Entry>();
	for (const auto &entry : Fonts) {
		if (entry.label == label && entry.availableWidth == availableWidth) {
			return entry.font;
		}
	}
	Fonts.emplace_back(Entry{
		.label = label,
		.availableWidth = availableWidth,
		.font = FitSwipeActionFont(label, availableWidth),
	});
	return Fonts.back().font;
}

[[nodiscard]] Data::CommunityInfo *QuickActionCommunity(
		not_null<History*> history) {
	const auto channel = history->peer->asChannel();
	return (channel && channel->isCommunity())
		? channel->communityInfo()
		: nullptr;
}

[[nodiscard]] ChannelData *QuickActionUngroupCommunity(
		not_null<History*> history,
		Ui::QuickDialogAction action) {
	const auto info = QuickActionCommunity(history);
	if (!info || action == Dialogs::Ui::QuickDialogAction::Disabled) {
		return nullptr;
	} else if (action == Dialogs::Ui::QuickDialogAction::Mute
		|| action == Dialogs::Ui::QuickDialogAction::Pin) {
		return nullptr;
	} else if (action == Dialogs::Ui::QuickDialogAction::Read
		&& MarkAsReadMenu::IsUnreadThread(history)) {
		return nullptr;
	}
	return info->channel();
}

[[nodiscard]] bool MarkReadWithUndo(not_null<History*> history) {
	constexpr auto kUserThreshold = 5;
	constexpr auto kDefaultThreshold = 10;
	const auto peer = history->peer;
	const auto threshold = (peer->isUser() && !peer->isBot())
		? kUserThreshold
		: kDefaultThreshold;
	if (history->unreadCount() < threshold) {
		return false;
	}
	const auto last = history->lastServerMessage();
	const auto till = last
		? last->id
		: history->loadedAtBottom() ? history->maxMsgId() : MsgId();
	if (!till
		|| history->asForum()
		|| peer->monoforum()
		|| history->migrateSibling()) {
		return false;
	}
	const auto session = &history->session();
	const auto clear = [=] {
		if (history->pendingReadTill() == till) {
			history->setPendingReadTill(0);
		}
	};
	history->setPendingReadTill(till);
	auto action = Window::UndoAction{
		.text = tr::lng_quick_dialog_action_toast_read_success(
			tr::now,
			tr::marked),
		.commit = [=] {
			if (history->pendingReadTill() == till) {
				history->owner().histories().readInboxTill(history, till);
				clear();
			}
		},
		.undo = clear,
		.dismissRequests = session->changes().realtimeHistoryUpdates(
			Data::HistoryUpdate::Flag::UnreadView
		) | rpl::filter([=](const Data::HistoryUpdate &update) {
			return update.history == history
				&& history->pendingReadTill() != till;
		}) | rpl::to_empty,
	};
	Window::ShowUndoToast(session, std::move(action));
	return true;
}

} // namespace

void PerformQuickDialogAction(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		Ui::QuickDialogAction action,
		FilterId filterId) {
	const auto history = peer->owner().history(peer);
	if (const auto community = QuickActionUngroupCommunity(history, action)) {
		Window::PeerMenuUngroupCommunity(controller, community);
	} else if (action == Dialogs::Ui::QuickDialogAction::Mute) {
		const auto muted = MuteMenu::ToggleMuteForever(history);
		controller->showToast({
			.text = { muted
				? tr::lng_quick_dialog_action_toast_mute_success(tr::now)
				: tr::lng_quick_dialog_action_toast_unmute_success(tr::now) },
			.iconLottie = muted
				? u"toast/mute"_q
				: u"toast/unmute"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	} else if (action == Dialogs::Ui::QuickDialogAction::Pin) {
		const auto entry = (Dialogs::Entry*)(history);
		const auto isPinned = entry->isPinnedDialog(filterId);
		const auto onToggled = isPinned
			? Fn<void()>(nullptr)
			: [=] {
				controller->showToast({
					.text = { tr::lng_quick_dialog_action_toast_pin_success(
						tr::now) },
					.iconLottie = u"toast/pin"_q,
					.iconLottieSize = st::toastLottieIconSize,
				});
			};
		Window::TogglePinnedThread(controller, entry, filterId, onToggled);
		if (isPinned) {
			controller->showToast({
				.text = { tr::lng_quick_dialog_action_toast_unpin_success(
					tr::now) },
				.iconLottie = u"toast/unpin"_q,
				.iconLottieSize = st::toastLottieIconSize,
			});
		}
	} else if (action == Dialogs::Ui::QuickDialogAction::Read) {
		if (MarkAsReadMenu::IsUnreadThread(history)) {
			if (const auto info = QuickActionCommunity(history)) {
				MarkAsReadMenu::MarkAsReadChatList(info->chatsList());
			} else if (MarkReadWithUndo(history)) {
				return;
			} else {
				MarkAsReadMenu::MarkAsReadThread(history);
			}
			controller->showToast(
				tr::lng_quick_dialog_action_toast_read_success(tr::now));
		} else if (history->pendingReadTill()) {
			history->setPendingReadTill(0);
		} else {
			peer->owner().histories().changeDialogUnreadMark(history, true);
			controller->showToast(
				tr::lng_quick_dialog_action_toast_unread_success(tr::now));
		}
	} else if (action == Dialogs::Ui::QuickDialogAction::Archive) {
		const auto isArchived = Window::IsArchived(history);
		Window::ToggleHistoryArchived(
			controller->uiShow(),
			history,
			!isArchived);
	} else if (action == Dialogs::Ui::QuickDialogAction::Delete) {
		Window::DeleteAndLeaveHandler(controller, peer)();
	}
}

QString ResolveQuickDialogLottieIconName(Ui::QuickDialogActionLabel action) {
	switch (action) {
	case Ui::QuickDialogActionLabel::Mute:
		return u"swipe_mute"_q;
	case Ui::QuickDialogActionLabel::Unmute:
		return u"swipe_unmute"_q;
	case Ui::QuickDialogActionLabel::Pin:
		return u"swipe_pin"_q;
	case Ui::QuickDialogActionLabel::Unpin:
		return u"swipe_unpin"_q;
	case Ui::QuickDialogActionLabel::Read:
		return u"swipe_read"_q;
	case Ui::QuickDialogActionLabel::Unread:
		return u"swipe_unread"_q;
	case Ui::QuickDialogActionLabel::Archive:
		return u"swipe_archive"_q;
	case Ui::QuickDialogActionLabel::Unarchive:
		return u"swipe_unarchive"_q;
	case Ui::QuickDialogActionLabel::Delete:
		return u"swipe_delete"_q;
	case Ui::QuickDialogActionLabel::Ungroup:
		return u"swipe_ungroup"_q;
	default:
		return u"swipe_disabled"_q;
	}
}

Ui::QuickDialogActionLabel ResolveQuickDialogLabel(
		not_null<History*> history,
		Ui::QuickDialogAction action,
		FilterId filterId) {
	if (QuickActionUngroupCommunity(history, action)) {
		return Ui::QuickDialogActionLabel::Ungroup;
	} else if (action == Dialogs::Ui::QuickDialogAction::Mute) {
		if (history->peer->isSelf()) {
			return Ui::QuickDialogActionLabel::Disabled;
		}
		const auto isMuted = rpl::variable<bool>(
			MuteMenu::ThreadDescriptor(history).isMutedValue()).current();
		return isMuted
			? Ui::QuickDialogActionLabel::Unmute
			: Ui::QuickDialogActionLabel::Mute;
	} else if (action == Dialogs::Ui::QuickDialogAction::Pin) {
		const auto entry = (Dialogs::Entry*)(history);
		return entry->isPinnedDialog(filterId)
			? Ui::QuickDialogActionLabel::Unpin
			: Ui::QuickDialogActionLabel::Pin;
	} else if (action == Dialogs::Ui::QuickDialogAction::Read) {
		const auto unread = MarkAsReadMenu::IsUnreadThread(history);
		if (history->isForum() && !unread) {
			return Ui::QuickDialogActionLabel::Disabled;
		}
		return unread
			? Ui::QuickDialogActionLabel::Read
			: Ui::QuickDialogActionLabel::Unread;
	} else if (action == Dialogs::Ui::QuickDialogAction::Archive) {
		if (!Window::CanArchive(history, history->peer)) {
			return Ui::QuickDialogActionLabel::Disabled;
		}
		return Window::IsArchived(history)
			? Ui::QuickDialogActionLabel::Unarchive
			: Ui::QuickDialogActionLabel::Archive;
	} else if (action == Dialogs::Ui::QuickDialogAction::Delete) {
		return Ui::QuickDialogActionLabel::Delete;
	}
	return Ui::QuickDialogActionLabel::Disabled;
}

QString ResolveQuickDialogLabel(Ui::QuickDialogActionLabel action) {
	switch (action) {
	case Ui::QuickDialogActionLabel::Mute:
		return tr::lng_settings_quick_dialog_action_mute(tr::now);
	case Ui::QuickDialogActionLabel::Unmute:
		return tr::lng_settings_quick_dialog_action_unmute(tr::now);
	case Ui::QuickDialogActionLabel::Pin:
		return tr::lng_settings_quick_dialog_action_pin(tr::now);
	case Ui::QuickDialogActionLabel::Unpin:
		return tr::lng_settings_quick_dialog_action_unpin(tr::now);
	case Ui::QuickDialogActionLabel::Read:
		return tr::lng_settings_quick_dialog_action_read(tr::now);
	case Ui::QuickDialogActionLabel::Unread:
		return tr::lng_settings_quick_dialog_action_unread(tr::now);
	case Ui::QuickDialogActionLabel::Archive:
		return tr::lng_settings_quick_dialog_action_archive(tr::now);
	case Ui::QuickDialogActionLabel::Unarchive:
		return tr::lng_settings_quick_dialog_action_unarchive(tr::now);
	case Ui::QuickDialogActionLabel::Delete:
		return tr::lng_settings_quick_dialog_action_delete(tr::now);
	case Ui::QuickDialogActionLabel::Ungroup:
		return tr::lng_community_ungroup(tr::now);
	default:
		return tr::lng_settings_quick_dialog_action_disabled(tr::now);
	};
}

const style::color &ResolveQuickActionBg(
		Ui::QuickDialogActionLabel action) {
	switch (action) {
	case Ui::QuickDialogActionLabel::Delete:
	case Ui::QuickDialogActionLabel::Ungroup:
		return st::attentionButtonFg;
	case Ui::QuickDialogActionLabel::Disabled:
		return st::windowSubTextFgOver;
	case Ui::QuickDialogActionLabel::Mute:
	case Ui::QuickDialogActionLabel::Unmute:
	case Ui::QuickDialogActionLabel::Pin:
	case Ui::QuickDialogActionLabel::Unpin:
	case Ui::QuickDialogActionLabel::Read:
	case Ui::QuickDialogActionLabel::Unread:
	case Ui::QuickDialogActionLabel::Archive:
	case Ui::QuickDialogActionLabel::Unarchive:
	default:
		return st::windowBgActive;
	};
}

const style::color &ResolveQuickActionBgActive(
		Ui::QuickDialogActionLabel action) {
	return st::windowSubTextFgOver;
}

void DrawQuickAction(
		QPainter &p,
		const QRect &rect,
		not_null<Lottie::Icon*> icon,
		Ui::QuickDialogActionLabel label,
		float64 iconRatio,
		bool twoLines) {
	const auto iconSize = st::dialogsQuickActionSize * iconRatio;
	const auto innerHeight = iconSize * 2;
	const auto top = (rect.height() - innerHeight) / 2;
	icon->paint(p, rect.x() + (rect.width() - iconSize) / 2, top);
	p.setPen(st::premiumButtonFg);
	p.setBrush(Qt::NoBrush);
	const auto availableWidth = rect.width();
	auto text = ResolveQuickDialogLabel(label);
	p.setFont(SwipeActionFont(text, availableWidth));
	if (twoLines) {
		const auto index = text.indexOf(' ');
		if (index != -1) {
			text.replace(index, 1, '\n');
		}
	}
	p.drawText(
		QRect(rect.x(), top, availableWidth, innerHeight),
		std::move(text),
		style::al_bottom);
}

void DrawQuickAction(
		QPainter &p,
		const QRect &rect,
		const style::icon &icon,
		const QString &label) {
	const auto iconSize = st::dialogsQuickActionSize;
	const auto innerHeight = iconSize * 2;
	const auto top = rect.y() + (rect.height() - innerHeight) / 2;
	icon.paintInCenter(
		p,
		QRect(
			rect.x() + (rect.width() - iconSize) / 2,
			top,
			iconSize,
			iconSize));
	p.setPen(st::premiumButtonFg);
	p.setBrush(Qt::NoBrush);
	p.setFont(SwipeActionFont(label, rect.width()));
	p.drawText(
		QRect(rect.x(), top, rect.width(), innerHeight),
		label,
		style::al_bottom);
}

} // namespace Dialogs

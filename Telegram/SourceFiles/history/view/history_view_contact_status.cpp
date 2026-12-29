/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_contact_status.h"

#include "api/api_blocked_peers.h"
#include "apiwrap.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "boxes/peers/edit_contact_box.h"
#include "chat_helpers/message_field.h" // PaidSendButtonText
#include "core/click_handler_types.h"
#include "core/ui_integration.h"
#include "data/business/data_business_chatbots.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_emoji_statuses.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_premium.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/userpic_button.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/generic_box.h"
#include "ui/text/format_values.h" // Ui::FormatPhone
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/tooltip.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/ui_utility.h"
#include "window/main_window.h"
#include "window/window_controller.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

namespace HistoryView {
namespace {

constexpr auto kAddTooltipDelay = crl::time(1000);

[[nodiscard]] bool BarCurrentlyHidden(not_null<PeerData*> peer) {
	const auto settings = peer->barSettings();
	if (!settings) {
		return false;
	} else if (!(*settings)) {
		return true;
	}
	if (const auto user = peer->asUser()) {
		if (user->isBlocked()) {
			return true;
		} else if (user->isContact()
			&& !((*settings) & PeerBarSetting::ShareContact)) {
			return true;
		}
	} else if (!((*settings) & PeerBarSetting::ReportSpam)) {
		return true;
	}
	return false;
}

void FinalizeSetBotPhotoFirstOpenState(not_null<PeerData*> peer) {
	using State = BotInfo::SetBotPhotoOpenState;

	const auto user = peer->asUser();
	const auto info = user ? user->botInfo.get() : nullptr;
	if (!info || (info->setBotPhotoOpenState != State::Unknown)) {
		return;
	}
	info->setBotPhotoOpenState = peer->owner().history(peer)->lastMessage()
		? State::OpenedWithHistory
		: State::OpenedEmpty;
}

[[nodiscard]] rpl::producer<TextWithEntities> ResolveIsCustom(
		not_null<Data::Session*> owner,
		DocumentId id) {
	return owner->customEmojiManager().resolve(
		id
	) | rpl::map([=](not_null<DocumentData*> document) {
		const auto sticker = document->sticker();
		Assert(sticker != nullptr);

		const auto &manager = document->owner().customEmojiManager();
		const auto setId = manager.coloredSetId();
		const auto text = (setId == sticker->set.id)
			? QString()
			: sticker->alt;
		if (text.isEmpty()) {
			return TextWithEntities();
		}
		return TextWithEntities{
			.text = text,
			.entities = { EntityInText(
				EntityType::CustomEmoji,
				0,
				text.size(),
				Data::SerializeCustomEmojiId(document)) },
		};
	}) | rpl::map_error_to_done();
}

[[nodiscard]] rpl::producer<TextWithEntities> PeerCustomStatus(
		not_null<PeerData*> peer) {
	if (peer->isChat()) {
		return rpl::single(TextWithEntities());
	}
	const auto owner = &peer->owner();
	return Info::Profile::ShownEmojiStatusIdValue(
		peer
	) | rpl::map([=](const EmojiStatusId &id) {
		return id.collectible
			? rpl::single(Ui::Text::SingleCustomEmoji(
				Data::EmojiStatusCustomId(id)))
			: id.documentId
			? ResolveIsCustom(owner, id.documentId)
			: rpl::single(TextWithEntities());
	}) | rpl::flatten_latest() | rpl::distinct_until_changed();
}

[[nodiscard]] object_ptr<Ui::AbstractButton> MakeIconButton(
		QWidget *parent,
		const style::icon &icon) {
	auto result = object_ptr<Ui::RippleButton>(
		parent,
		st::historyContactStatusButton.ripple);
	const auto raw = result.data();
	raw->paintRequest(
	) | rpl::on_next([=, &icon] {
		auto p = QPainter(raw);
		p.fillRect(raw->rect(), st::historyContactStatusButton.bgColor);
		raw->paintRipple(p, 0, 0);
		icon.paintInCenter(p, raw->rect());
	}, raw->lifetime());
	return result;
}

[[nodiscard]] object_ptr<Ui::RippleButton> SetupSetBotPhotoButton(
		object_ptr<Ui::RippleButton> button) {
	const auto raw = button.data();

	const auto icon = Ui::CreateChild<Ui::RpWidget>(raw);
	icon->setAttribute(Qt::WA_TransparentForMouseEvents);
	icon->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(icon);
		st::historySetBotPhotoIcon.paintInCenter(p, icon->rect());
	}, icon->lifetime());

	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		raw,
		tr::lng_managed_bot_set_photo(tr::now),
		st::historySetBotPhotoLabel);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);

	raw->sizeValue(
	) | rpl::on_next([=](QSize size) {
		const auto closeWidth = st::historyReplyCancel.width;
		const auto iconWidth = st::historySetBotPhotoIconSize;
		const auto margin = st::historySetBotPhotoLabelMarginRight;
		const auto available = size.width() - closeWidth - margin;
		const auto labelNatural = label->naturalWidth();
		const auto labelWidth = std::max(
			0,
			std::min(labelNatural, available - iconWidth));
		const auto totalContent = iconWidth + labelWidth;
		const auto contentLeft = std::max(0, (available - totalContent) / 2);
		icon->setGeometry(
			contentLeft,
			0,
			iconWidth,
			size.height());
		label->resizeToWidth(labelWidth);
		label->moveToLeft(
			contentLeft + iconWidth,
			(size.height() - label->height()) / 2,
			size.width());
		icon->raise();
		label->raise();
	}, raw->lifetime());

	return button;
}

} // namespace

class ContactStatus::BgButton final : public Ui::RippleButton {
public:
	BgButton(QWidget *parent, const style::FlatButton &st);

protected:
	void paintEvent(QPaintEvent *e) override;

	void onStateChanged(State was, StateChangeSource source) override;

private:
	const style::FlatButton &_st;

};

class ContactStatus::Bar final : public Ui::RpWidget {
public:
	Bar(
		QWidget *parent,
		not_null<QWidget*> tooltipParent,
		const QString &name);

	void showState(
		State state,
		TextWithEntities status,
		Ui::Text::MarkedContext context);

	[[nodiscard]] rpl::producer<> unarchiveClicks() const;
	[[nodiscard]] rpl::producer<> addClicks() const;
	[[nodiscard]] rpl::producer<> blockClicks() const;
	[[nodiscard]] rpl::producer<> notSpamClicks() const;
	[[nodiscard]] rpl::producer<> shareClicks() const;
	[[nodiscard]] rpl::producer<> reportClicks() const;
	[[nodiscard]] rpl::producer<> closeClicks() const;
	[[nodiscard]] rpl::producer<> requestInfoClicks() const;
	[[nodiscard]] rpl::producer<> emojiStatusClicks() const;
	[[nodiscard]] rpl::producer<> setBotPhotoClicks() const;

private:
	int resizeGetHeight(int newWidth) override;

	void refreshAddText(int newWidth);
	void showAddTooltip();
	void hideAddTooltip();
	void emojiStatusRepaint();

	const not_null<QWidget*> _tooltipParent;
	QString _name;
	object_ptr<Ui::FlatButton> _add;
	object_ptr<Ui::FlatButton> _unarchive;
	object_ptr<Ui::AbstractButton> _unarchiveIcon;
	object_ptr<Ui::FlatButton> _block;
	object_ptr<Ui::FlatButton> _notSpam;
	object_ptr<Ui::FlatButton> _share;
	object_ptr<Ui::FlatButton> _report;
	object_ptr<Ui::AbstractButton> _reportIcon;
	object_ptr<Ui::IconButton> _close;
	object_ptr<BgButton> _requestChatBg;
	object_ptr<Ui::FlatLabel> _requestChatInfo;
	object_ptr<Ui::PaddingWrap<Ui::FlatLabel>> _emojiStatusInfo;
	object_ptr<Ui::PaddingWrap<Ui::FlatLabel>> _explanationInfo;
	object_ptr<Ui::PlainShadow> _infoShadow;
	object_ptr<Ui::RippleButton> _setBotPhoto;
	base::unique_qptr<Ui::ImportantTooltip> _addTooltip;
	base::Timer _addTooltipTimer;
	bool _emojiStatusRepaintScheduled = false;
	bool _addWithName = false;
	bool _addElided = false;
	bool _narrow = false;
	rpl::event_stream<> _emojiStatusClicks;

};

ContactStatus::BgButton::BgButton(
	QWidget *parent,
	const style::FlatButton &st)
: RippleButton(parent, st.ripple)
, _st(st) {
}

void ContactStatus::BgButton::onStateChanged(
		State was,
		StateChangeSource source) {
	RippleButton::onStateChanged(was, source);
	update();
}

void ContactStatus::BgButton::paintEvent(QPaintEvent *e) {
	QPainter p(this);

	p.fillRect(e->rect(), isOver() ? _st.overBgColor : _st.bgColor);
	paintRipple(p, 0, 0);
}

ContactStatus::Bar::Bar(
	QWidget *parent,
	not_null<QWidget*> tooltipParent,
	const QString &name)
: RpWidget(parent)
, _tooltipParent(tooltipParent)
, _name(name)
, _add(
	this,
	QString(),
	st::historyContactStatusButton)
, _unarchive(
	this,
	tr::lng_new_contact_unarchive(tr::now, tr::upper),
	st::historyContactStatusButton)
, _unarchiveIcon(MakeIconButton(this, st::menuIconUnarchive))
, _block(
	this,
	tr::lng_new_contact_block(tr::now, tr::upper),
	st::historyContactStatusBlock)
, _notSpam(
	this,
	tr::lng_new_contact_not_spam(tr::now, tr::upper),
	st::historyContactStatusButton)
, _share(
	this,
	tr::lng_new_contact_share(tr::now, tr::upper),
	st::historyContactStatusButton)
, _report(
	this,
	QString(),
	st::historyContactStatusBlock)
, _reportIcon(MakeIconButton(this, st::menuIconReportAttention))
, _close(this, st::historyReplyCancel)
, _requestChatBg(this, st::historyContactStatusButton)
, _requestChatInfo(
	this,
	QString(),
	st::historyContactStatusLabel)
, _emojiStatusInfo(
	this,
	object_ptr<Ui::FlatLabel>(this, u""_q, st::historyEmojiStatusInfoLabel),
	QMargins(
		st::historyContactStatusMinSkip,
		st::topBarArrowPadding.top(),
		st::historyContactStatusMinSkip,
		st::topBarArrowPadding.top()))
, _explanationInfo(
	this,
	object_ptr<Ui::FlatLabel>(this, u""_q, st::historyEmojiStatusInfoLabel),
	QMargins(
		st::historyContactStatusMinSkip,
		st::topBarArrowPadding.top(),
		st::historyContactStatusMinSkip,
		st::topBarArrowPadding.top()))
, _infoShadow(this)
, _setBotPhoto(
	SetupSetBotPhotoButton(
		object_ptr<BgButton>(this, st::historyContactStatusButton))) {
	_close->setAccessibleName(tr::lng_cancel(tr::now));
	_unarchiveIcon->setAccessibleName(tr::lng_new_contact_unarchive(tr::now));
	_reportIcon->setAccessibleName(tr::lng_report_spam(tr::now));
	_requestChatInfo->setAttribute(Qt::WA_TransparentForMouseEvents);
	_addTooltipTimer.setCallback([=] {
		showAddTooltip();
	});
	_add->events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Enter) {
			if (_addElided) {
				_addTooltipTimer.callOnce(kAddTooltipDelay);
			}
		} else if (type == QEvent::Leave
			|| type == QEvent::MouseButtonPress) {
			hideAddTooltip();
		}
	}, _add->lifetime());
	_emojiStatusInfo->paintRequest(
	) | rpl::on_next([=, raw = _emojiStatusInfo.data()](QRect clip) {
		_emojiStatusRepaintScheduled = false;
		QPainter(raw).fillRect(clip, st::historyComposeButtonBg);
	}, lifetime());
	_explanationInfo->paintRequest(
	) | rpl::on_next([raw = _explanationInfo.data()](QRect clip) {
		QPainter(raw).fillRect(clip, st::historyComposeButtonBg);
	}, lifetime());
}

void ContactStatus::Bar::showState(
		State state,
		TextWithEntities status,
		Ui::Text::MarkedContext context) {
	using Type = State::Type;
	const auto type = state.type;
	_add->setVisible(type == Type::AddOrBlock || type == Type::Add);
	const auto unarchive = (type == Type::UnarchiveOrBlock)
		|| (type == Type::UnarchiveOrReport);
	_unarchive->setVisible(!_narrow && unarchive);
	_unarchiveIcon->setVisible(_narrow && unarchive);
	_block->setVisible(type == Type::AddOrBlock
		|| type == Type::UnarchiveOrBlock
		|| type == Type::BotInvite
		|| type == Type::Spam);
	const auto spam = (type == Type::Spam);
	_notSpam->setVisible(spam);
	_share->setVisible(type == Type::SharePhoneNumber);
	_close->setVisible(
		(!_narrow && type != Type::RequestChatInfo)
		|| type == Type::SetBotPhoto);
	const auto report = (type == Type::ReportSpam)
		|| (type == Type::UnarchiveOrReport)
		|| (type == Type::BotInvite);
	_report->setVisible(!_narrow && report);
	_reportIcon->setVisible(_narrow && report);
	_requestChatInfo->setVisible(type == Type::RequestChatInfo);
	_requestChatBg->setVisible(type == Type::RequestChatInfo);
	_setBotPhoto->setVisible(type == Type::SetBotPhoto);
	const auto has = !spam && !status.empty();
	const auto emojiShadow = has
		&& (type == Type::AddOrBlock || type == Type::UnarchiveOrBlock);
	_infoShadow->setVisible(emojiShadow || type == Type::BotInvite || spam);
	const auto inviter = (type == Type::BotInvite)
		? state.botInviter
		: nullptr;
	if (inviter) {
		const auto owner = state.botOwner;
		_explanationInfo->entity()->setMarkedText((owner && owner != inviter)
			? tr::lng_new_contact_bot_invited_owner(
				tr::now,
				lt_user,
				tr::bold(inviter->name()),
				lt_owner,
				tr::bold(owner->name()),
				tr::marked)
			: tr::lng_action_bot_invited_you(
				tr::now,
				lt_user,
				tr::bold(inviter->name()),
				tr::marked));
	} else if (spam) {
		_explanationInfo->entity()->setText(
			tr::lng_new_contact_spam_about(tr::now));
	}
	_explanationInfo->setVisible(inviter || spam);
	if (has) {
		context.repaint = [=] { emojiStatusRepaint(); };
		_emojiStatusInfo->entity()->setMarkedText(
			tr::lng_new_contact_about_status(
				tr::now,
				lt_emoji,
				status,
				lt_link,
				tr::link(
					tr::lng_new_contact_about_status_link(tr::now)),
				tr::marked),
			context);
		_emojiStatusInfo->entity()->overrideLinkClickHandler([=] {
			_emojiStatusClicks.fire({});
		});
		_emojiStatusInfo->entity()->setAnimationsPausedCallback([] {
			return Ui::FlatLabel::WhichAnimationsPaused::CustomEmoji;
		});
	}
	_emojiStatusInfo->setVisible(has);
	_addWithName = (type == Type::Add);
	_block->setText((type == Type::BotInvite)
		? tr::lng_new_contact_block_bot(tr::now, tr::upper)
		: tr::lng_new_contact_block(tr::now, tr::upper));
	_report->setText((type == Type::ReportSpam)
		? tr::lng_report_spam_and_leave(tr::now, tr::upper)
		: tr::lng_report_spam(tr::now, tr::upper));
	_requestChatInfo->setMarkedText(
		(state.requestChatIsBroadcast
			? tr::lng_new_contact_from_request_channel
			: tr::lng_new_contact_from_request_group)(
			tr::now,
			lt_user,
			tr::bold(_name),
			lt_name,
			tr::bold(state.requestChatName),
			tr::marked));
	resizeToWidth(width());
}

rpl::producer<> ContactStatus::Bar::unarchiveClicks() const {
	return rpl::merge(
		_unarchive->clicks(),
		_unarchiveIcon->clicks()
	) | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::addClicks() const {
	return _add->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::blockClicks() const {
	return _block->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::notSpamClicks() const {
	return _notSpam->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::shareClicks() const {
	return _share->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::reportClicks() const {
	return rpl::merge(
		_report->clicks(),
		_reportIcon->clicks()
	) | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::closeClicks() const {
	return _close->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::requestInfoClicks() const {
	return _requestChatBg->clicks() | rpl::to_empty;
}

rpl::producer<> ContactStatus::Bar::emojiStatusClicks() const {
	return _emojiStatusClicks.events();
}

rpl::producer<> ContactStatus::Bar::setBotPhotoClicks() const {
	return _setBotPhoto->clicks() | rpl::to_empty;
}

void ContactStatus::Bar::refreshAddText(int newWidth) {
	const auto compose = [](const QString &name) {
		return Ui::Text::Upper(
			tr::lng_new_contact_add_name(tr::now, lt_user, name));
	};
	auto text = tr::lng_new_contact_add(tr::now, tr::upper);
	auto elided = false;
	if (_addWithName) {
		const auto font = st::historyContactStatusButton.font;
		const auto available = newWidth
			- _close->width()
			- 2 * st::historyContactStatusMinSkip;
		const auto name = Ui::Text::Upper(_name);
		text = compose(name);
		if (available > 0 && font->width(text) > available) {
			elided = true;
			const auto rest = font->width(compose(QString()));
			text = compose(font->elided(
				name,
				std::max(available - rest, 0),
				Qt::ElideMiddle));
			if (font->width(text) > available) {
				text = font->elided(text, available);
			}
		}
	}
	_add->setText(text);
	_addElided = elided;
	if (!elided) {
		hideAddTooltip();
	}
}

void ContactStatus::Bar::showAddTooltip() {
	if (!_addElided || !_add->isVisible()) {
		return;
	}
	const auto parent = _tooltipParent.get();
	if (!_addTooltip) {
		_addTooltip = base::make_unique_q<Ui::ImportantTooltip>(
			parent,
			Ui::MakeNiceTooltipLabel(
				parent,
				rpl::single(TextWithEntities{ _name }),
				std::max(
					std::min(
						st::boxWideWidth,
						parent->width()
							- 2 * st::historyContactStatusMinSkip),
					st::defaultImportantTooltipLabel.minWidth
						+ st::lineWidth),
				st::defaultImportantTooltipLabel),
			st::defaultImportantTooltip);
		_addTooltip->setAttribute(Qt::WA_TransparentForMouseEvents);
		_addTooltip->toggleFast(false);
	}
	_addTooltip->pointAt(
		Ui::MapFrom(parent, _add.data(), _add->rect()),
		RectPart::Bottom);
	_addTooltip->raise();
	_addTooltip->toggleAnimated(true);
}

void ContactStatus::Bar::hideAddTooltip() {
	_addTooltipTimer.cancel();
	if (_addTooltip) {
		_addTooltip->toggleAnimated(false);
	}
}

int ContactStatus::Bar::resizeGetHeight(int newWidth) {
	refreshAddText(newWidth);
	const auto spam = !_notSpam->isHidden();
	auto top = 0;
	if (spam) {
		_explanationInfo->resizeToWidth(newWidth);
		_explanationInfo->move(0, 0);
		top = _explanationInfo->height();
		_infoShadow->setGeometry(0, top, newWidth, st::lineWidth);
	}
	_close->moveToRight(0, top, newWidth);
	const auto narrow = (newWidth < _close->width() * 2);
	if (_narrow != narrow) {
		_narrow = narrow;
		_close->setVisible(
			(_requestChatInfo->isHidden() && !_narrow)
			|| !_setBotPhoto->isHidden());
		const auto report = !_report->isHidden() || !_reportIcon->isHidden();
		_report->setVisible(!_narrow && report);
		_reportIcon->setVisible(_narrow && report);
		const auto unarchive = !_unarchive->isHidden()
			|| !_unarchiveIcon->isHidden();
		_unarchive->setVisible(!_narrow && unarchive);
		_unarchiveIcon->setVisible(_narrow && unarchive);
	}

	if (!_setBotPhoto->isHidden()) {
		const auto closeHeight = _close->height();
		_setBotPhoto->setGeometry(0, 0, newWidth, closeHeight);
		_close->raise();
		return closeHeight;
	}

	if (!_unarchiveIcon->isHidden()) {
		const auto half = newWidth / 2;
		_unarchiveIcon->setGeometry(0, 0, half, _close->height());
		_reportIcon->setGeometry(half, 0, newWidth - half, _close->height());
	} else if (!_reportIcon->isHidden()) {
		_reportIcon->setGeometry(0, 0, newWidth, _close->height());
	}

	const auto closeWidth = _close->width();
	const auto closeHeight = _close->height();
	const auto available = newWidth - closeWidth;
	const auto skip = st::historyContactStatusMinSkip;
	if (available <= 2 * skip) {
		return top + closeHeight;
	}
	const auto buttonWidth = [&](const object_ptr<Ui::FlatButton> &button) {
		return button->textWidth() + 2 * skip;
	};

	auto accumulatedLeft = 0;
	const auto placeButton = [&](
			const object_ptr<Ui::FlatButton> &button,
			int buttonWidth,
			int rightTextMargin = 0) {
		button->setGeometry(accumulatedLeft, top, buttonWidth, closeHeight);
		button->setTextMargins({ 0, 0, rightTextMargin, 0 });
		accumulatedLeft += buttonWidth;
	};
	const auto placeOne = [&](const object_ptr<Ui::FlatButton> &button) {
		if (button->isHidden()) {
			return;
		}
		const auto thatWidth = buttonWidth(button);
		const auto margin = std::clamp(
			thatWidth + closeWidth - available,
			0,
			closeWidth);
		placeButton(button, newWidth, margin);
	};
	const auto &leftButton = spam
		? _block
		: !_unarchive->isHidden()
		? _unarchive
		: (_add->isHidden() && !_block->isHidden())
		? _report
		: _add;
	const auto &rightButton = spam
		? _notSpam
		: _block->isHidden()
		? _report
		: _block;
	if (!leftButton->isHidden() && !rightButton->isHidden()) {
		const auto leftWidth = buttonWidth(leftButton);
		const auto rightWidth = buttonWidth(rightButton);
		const auto half = newWidth / 2;
		if (leftWidth <= half
			&& rightWidth + 2 * closeWidth <= newWidth - half) {
			placeButton(leftButton, half);
			placeButton(rightButton, newWidth - half);
		} else if (leftWidth + rightWidth <= available) {
			const auto margin = std::clamp(
				leftWidth + rightWidth + closeWidth - available,
				0,
				closeWidth);
			const auto realBlockWidth = rightWidth + 2 * closeWidth - margin;
			if (leftWidth > realBlockWidth) {
				placeButton(leftButton, leftWidth);
				placeButton(rightButton, newWidth - leftWidth, margin);
			} else {
				placeButton(leftButton, newWidth - realBlockWidth);
				placeButton(rightButton, realBlockWidth, margin);
			}
		} else {
			const auto forLeft = (available * leftWidth)
				/ (leftWidth + rightWidth);
			placeButton(leftButton, forLeft);
			placeButton(rightButton, newWidth - forLeft, closeWidth);
		}
	} else {
		placeOne(_add);
		placeOne(_share);
		placeOne(_report);
	}
	if (spam) {
		return top + closeHeight;
	} else if (_requestChatInfo->isHidden()) {
		_explanationInfo->resizeToWidth(newWidth);
		_explanationInfo->move(0, closeHeight);
		const auto inviteHeight = _explanationInfo->isHidden()
			? 0
			: _explanationInfo->height();
		_emojiStatusInfo->resizeToWidth(newWidth);
		_emojiStatusInfo->move(0, closeHeight + inviteHeight);
		_infoShadow->setGeometry(
			0,
			closeHeight,
			newWidth,
			st::lineWidth);
		_infoShadow->move(0, _close->height());
		return closeHeight
			+ inviteHeight
			+ (_emojiStatusInfo->isHidden()
				? 0
				: _emojiStatusInfo->height());
	}
	const auto vskip = st::topBarArrowPadding.top();
	_requestChatInfo->resizeToWidth(available - 2 * skip);
	_requestChatInfo->move(skip, vskip);
	const auto newHeight = _requestChatInfo->height() + 2 * vskip;
	_requestChatBg->setGeometry(0, 0, newWidth, newHeight);
	return newHeight;
}

void ContactStatus::Bar::emojiStatusRepaint() {
	if (_emojiStatusRepaintScheduled) {
		return;
	}
	_emojiStatusRepaintScheduled = true;
	_emojiStatusInfo->entity()->update();
}

SlidingBar::SlidingBar(
	not_null<Ui::RpWidget*> parent,
	object_ptr<Ui::RpWidget> wrapped)
: _wrapped(parent, std::move(wrapped))
, _shadow(parent) {
	setup(parent);
	_wrapped.hide(anim::type::instant);
	_shadow.hide();
}

void SlidingBar::setup(not_null<Ui::RpWidget*> parent) {
	parent->widthValue(
	) | rpl::on_next([=](int width) {
		_wrapped.resizeToWidth(width);
	}, _wrapped.lifetime());

	_wrapped.geometryValue(
	) | rpl::on_next([=](QRect geometry) {
		_shadow.setGeometry(
			geometry.x(),
			geometry.y() + geometry.height(),
			geometry.width(),
			st::lineWidth);
	}, _shadow.lifetime());

	_shadow.showOn(rpl::combine(
		_wrapped.shownValue(),
		_wrapped.heightValue(),
		rpl::mappers::_1 && rpl::mappers::_2 > 0
	) | rpl::filter([=](bool shown) {
		return (shown == _shadow.isHidden());
	}));
}

void SlidingBar::toggleContent(bool visible) {
	_contentShown = visible;
	if (_shown) {
		_wrapped.toggle(visible, anim::type::normal);
	}
}

void SlidingBar::raise() {
	_wrapped.raise();
	_shadow.raise();
}

void SlidingBar::setVisible(bool visible) {
	_shown = visible;
	if (!_shown) {
		_wrapped.hide(anim::type::instant);
	} else if (_contentShown) {
		_wrapped.show(anim::type::instant);
	} else if (!_wrapped.isHidden() && !_wrapped.animating()) {
		_wrapped.hide(anim::type::instant);
	}
}

void SlidingBar::move(int x, int y) {
	_wrapped.move(x, y);
	_shadow.move(x, y + _wrapped.height());
}

int SlidingBar::height() const {
	return _wrapped.height();
}

rpl::producer<int> SlidingBar::heightValue() const {
	return _wrapped.heightValue();
}

ContactStatus::ContactStatus(
	not_null<Window::SessionController*> window,
	not_null<Ui::RpWidget*> parent,
	not_null<PeerData*> peer,
	bool showInForum)
: _controller(window)
, _inner(Ui::CreateChild<Bar>(
	parent.get(),
	window->widget()->body(),
	peer->shortName()))
, _bar(parent, object_ptr<Bar>::fromRaw(_inner)) {
	FinalizeSetBotPhotoFirstOpenState(peer);
	setupState(peer, showInForum);
	setupHandlers(peer);
}

auto ContactStatus::PeerState(not_null<PeerData*> peer)
-> rpl::producer<State> {
	using SettingsChange = PeerData::BarSettings::Change;
	using Type = State::Type;
	if (const auto user = peer->asUser()) {
		using FlagsChange = UserData::Flags::Change;
		using Flag = UserDataFlag;

		auto changes = user->flagsValue(
		) | rpl::filter([](FlagsChange flags) {
			return flags.diff
				& (Flag::Contact | Flag::MutualContact | Flag::Blocked);
		});
		auto managedBotChanges = user->session().changes().peerFlagsValue(
			user,
			Data::PeerUpdate::Flag::ManagedBot);
		auto photoOrBarChanges = user->session().changes().peerFlagsValue(
			user,
			Data::PeerUpdate::Flag::Photo
				| Data::PeerUpdate::Flag::BarSettings);
		return rpl::combine(
			std::move(changes),
			user->barSettingsValue(),
			std::move(photoOrBarChanges),
			std::move(managedBotChanges)
		) | rpl::map([=](
				FlagsChange flags,
				SettingsChange settings,
				const auto &,
				const auto &) -> State {
			if (flags.value & Flag::Blocked) {
				return { Type::None };
			} else if (user->isBot()
				&& (settings.value & PeerBarSetting::HasBotInviter)) {
				return {
					.type = Type::BotInvite,
					.botInviter = user->botInviter(),
					.botOwner = user->botOwner(),
				};
			} else if (user->isContact()) {
				if (settings.value & PeerBarSetting::ShareContact) {
					return { Type::SharePhoneNumber };
				} else {
					return { Type::None };
				}
			} else if (settings.value & PeerBarSetting::RequestChat) {
				return {
					.type = Type::RequestChatInfo,
					.requestChatName = peer->requestChatTitle(),
					.requestDate = peer->requestChatDate(),
					.requestChatIsBroadcast = !!(settings.value
						& PeerBarSetting::RequestChatIsBroadcast),
				};
			} else if (settings.value & PeerBarSetting::Spam) {
				return { Type::Spam };
			} else if (settings.value & PeerBarSetting::AutoArchived) {
				return { Type::UnarchiveOrBlock };
			} else if (settings.value & PeerBarSetting::BlockContact) {
				return { Type::AddOrBlock };
			} else if (settings.value & PeerBarSetting::AddContact) {
				return { Type::Add };
			} else if (user->botManagerId()) {
				if (const auto info = user->botInfo.get()) {
					if (info->canEditInformation) {
						const auto hasUserpic = user->hasUserpic();
						if (hasUserpic) {
							info->setBotPhotoHidden = true;
						}
						using State = BotInfo::SetBotPhotoOpenState;
						if (info->setBotPhotoOpenState == State::OpenedEmpty
							&& !info->setBotPhotoHidden
							&& !hasUserpic) {
							return { Type::SetBotPhoto };
						}
					}
				}
				return { Type::None };
			} else {
				return { Type::None };
			}
		});
	}

	return peer->barSettingsValue(
	) | rpl::map([=](SettingsChange settings) {
		using Type = State::Type;
		return (settings.value & PeerBarSetting::AutoArchived)
			? State{ Type::UnarchiveOrReport }
			: (settings.value & PeerBarSetting::ReportSpam)
			? State{ Type::ReportSpam }
			: State{ Type::None };
	});
}

void ContactStatus::setupState(not_null<PeerData*> peer, bool showInForum) {
	if (!BarCurrentlyHidden(peer)) {
		peer->session().api().requestPeerSettings(peer);
	}

	_context = Core::TextContext({ .session = &peer->session() });
	_inner->showState({}, {}, _context);
	const auto channel = peer->asChannel();
	auto resolvedStatus = PeerCustomStatus(
		peer
	) | rpl::map([](TextWithEntities &&status) {
		return std::make_optional(std::move(status));
	});
	rpl::combine(
		PeerState(peer),
		rpl::single(
			std::optional<TextWithEntities>()
		) | rpl::then(std::move(resolvedStatus)),
		((channel && !showInForum)
			? Data::PeerFlagValue(channel, ChannelData::Flag::Forum)
			: (rpl::single(false) | rpl::type_erased))
	) | rpl::on_next([=](
			State state,
			std::optional<TextWithEntities> status,
			bool hiddenByForum) {
		if (!status
			&& (state.type != State::Type::Spam)
			&& (_state.type == State::Type::None)) {
			return;
		}
		_state = state;
		_status = status.value_or(TextWithEntities());
		_hiddenByForum = hiddenByForum;
		if (state.type == State::Type::None || hiddenByForum) {
			_bar.toggleContent(false);
		} else {
			_inner->showState(state, _status, _context);
			_bar.toggleContent(true);
		}
	}, _bar.lifetime());
}

void ContactStatus::setupHandlers(not_null<PeerData*> peer) {
	if (const auto user = peer->asUser()) {
		setupAddHandler(user);
		setupBlockHandler(user);
		setupNotSpamHandler(user);
		setupShareHandler(user);
		setupSetBotPhotoHandler(user);
	}
	setupUnarchiveHandler(peer);
	setupReportHandler(peer);
	setupCloseHandler(peer);
	setupRequestInfoHandler(peer);
	setupEmojiStatusHandler(peer);
}

void ContactStatus::setupAddHandler(not_null<UserData*> user) {
	_inner->addClicks(
	) | rpl::on_next([=] {
		_controller->window().show(Box(EditContactBox, _controller, user));
	}, _bar.lifetime());
}

void ContactStatus::setupBlockHandler(not_null<UserData*> user) {
	_inner->blockClicks(
	) | rpl::on_next([=] {
		const auto suggestReport = (_state.type == State::Type::BotInvite)
			? std::variant<v::null_t, bool>(false)
			: std::variant<v::null_t, bool>(v::null);
		_controller->window().show(Box(
			Window::PeerMenuBlockUserBox,
			&_controller->window(),
			user,
			suggestReport,
			Window::ClearChat{}));
	}, _bar.lifetime());
}

void ContactStatus::setupNotSpamHandler(not_null<UserData*> user) {
	_inner->notSpamClicks(
	) | rpl::filter([=] {
		return (_state.type == State::Type::Spam)
			&& user->isSpamMarked()
			&& !user->notSpamRequestId();
	}) | rpl::on_next([=] {
		const auto show = _controller->uiShow();
		const auto release = [=](mtpRequestId requestId) {
			if (user->notSpamRequestId() == requestId) {
				user->setNotSpamRequestId(0);
			}
		};
		user->setNotSpamRequestId(user->session().api().request(
			MTPmessages_ReportNotSpam(user->input())
		).done([=](const MTPBool &result, mtpRequestId requestId) {
			if (mtpIsTrue(result)) {
				show->showToast({
					.title = tr::lng_new_contact_not_spam_title(tr::now),
					.text = tr::lng_new_contact_not_spam_text(
						tr::now,
						tr::marked),
					.icon = &st::toastCheckIcon,
				});
			} else {
				release(requestId);
			}
		}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
			MTP::ShowErrorFallback(show, error);
			release(requestId);
		}).send());
	}, _bar.lifetime());
}

void ContactStatus::setupShareHandler(not_null<UserData*> user) {
	_inner->shareClicks(
	) | rpl::on_next([=] {
		const auto show = _controller->uiShow();
		const auto share = [=](Fn<void()> &&close) {
			user->setBarSettings(0);
			user->session().api().request(MTPcontacts_AcceptContact(
				user->inputUser()
			)).done([=](const MTPUpdates &result) {
				user->session().api().applyUpdates(result);
				show->showToast(tr::lng_new_contact_share_done(
					tr::now,
					lt_user,
					user->shortName()));
			}).send();
			close();
		};
		show->showBox(Ui::MakeConfirmBox({
			.text = tr::lng_new_contact_share_sure(
				tr::now,
				lt_phone,
				tr::marked(
					Ui::FormatPhone(user->session().user()->phone())),
				lt_user,
				tr::bold(user->name()),
				tr::marked),
			.confirmed = share,
			.confirmText = tr::lng_box_ok(),
		}));
	}, _bar.lifetime());
}

void ContactStatus::setupUnarchiveHandler(not_null<PeerData*> peer) {
	_inner->unarchiveClicks(
	) | rpl::on_next([=, show = _controller->uiShow()] {
		using namespace Window;
		ToggleHistoryArchived(show, peer->owner().history(peer), false);
		peer->owner().notifySettings().resetToDefault(peer);
		if (const auto settings = peer->barSettings()) {
			const auto flags = PeerBarSetting::AutoArchived
				| PeerBarSetting::BlockContact
				| PeerBarSetting::ReportSpam;
			peer->setBarSettings(*settings & ~flags);
		}
	}, _bar.lifetime());
}

void ContactStatus::setupReportHandler(not_null<PeerData*> peer) {
	_inner->reportClicks(
	) | rpl::on_next([=] {
		if (const auto user = peer->asUser()) {
			if (_state.type == State::Type::BotInvite) {
				showBotInviteReportBox(user);
			}
			return;
		}
		Expects(!peer->isUser());

		const auto show = _controller->uiShow();
		const auto callback = crl::guard(_inner, [=](Fn<void()> &&close) {
			close();

			peer->session().api().request(MTPmessages_ReportSpam(
				peer->input()
			)).send();

			crl::on_main(&peer->session(), [=] {
				if (const auto from = peer->migrateFrom()) {
					peer->session().api().deleteConversation(from, false);
				}
				peer->session().api().deleteConversation(peer, false);
			});

			show->showToast(tr::lng_report_spam_done(tr::now));

			// Destroys _bar.
			_controller->showBackFromStack();
		});
		if (const auto user = peer->asUser()) {
			peer->session().api().blockedPeers().block(user);
		}
		auto text = ((peer->isChat() || peer->isMegagroup())
			? tr::lng_report_spam_sure_group
			: tr::lng_report_spam_sure_channel)();
		show->showBox(Ui::MakeConfirmBox({
			.text= std::move(text),
			.confirmed = callback,
			.confirmText = tr::lng_report_spam_ok(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	}, _bar.lifetime());
}

void ContactStatus::showBotInviteReportBox(not_null<UserData*> bot) {
	const auto inviter = _state.botInviter;
	if (!inviter) {
		return;
	}
	const auto show = _controller->uiShow();
	const auto report = [=](Fn<void()> &&close) {
		close();
		bot->session().api().request(MTPmessages_ReportSpam(
			bot->input()
		)).send();
		bot->setBarSettings(0);
		show->showToast(tr::lng_report_spam_done(tr::now));
	};
	show->showBox(Ui::MakeConfirmBox({
		.text = tr::lng_report_spam_sure_bot_inviter(
			tr::now,
			lt_user,
			tr::bold(inviter->name()),
			tr::marked),
		.confirmed = report,
		.confirmText = tr::lng_report_spam_ok(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

void ContactStatus::setupCloseHandler(not_null<PeerData*> peer) {
	_inner->closeClicks(
	) | rpl::filter([=] {
		return (_state.type != State::Type::None);
	}) | rpl::on_next([=] {
		if (_state.type == State::Type::SetBotPhoto) {
			if (const auto user = peer->asUser()) {
				if (const auto info = user->botInfo.get()) {
					info->setBotPhotoHidden = true;
				}
			}
			_state = {};
			_bar.toggleContent(false);
			return;
		}
		peer->setBarSettings(0);
		peer->session().api().request(
			MTPmessages_HidePeerSettingsBar(peer->input())
		).send();
	}, _bar.lifetime());
}

void ContactStatus::setupRequestInfoHandler(not_null<PeerData*> peer) {
	const auto request = _bar.lifetime().make_state<mtpRequestId>(0);
	_inner->requestInfoClicks(
	) | rpl::filter([=] {
		return !(*request);
	}) | rpl::on_next([=] {
		_controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			box->setTitle((_state.requestChatIsBroadcast
				? tr::lng_from_request_title_channel
				: tr::lng_from_request_title_group)());

			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				tr::lng_from_request_body(
					lt_name,
					rpl::single(tr::bold(_state.requestChatName)),
					lt_date,
					rpl::single(tr::marked(langDateTimeFull(
						base::unixtime::parse(_state.requestDate)
					))),
					tr::marked),
				st::boxLabel));

			box->addButton(tr::lng_from_request_understand(), [=] {
				if (*request) {
					return;
				}
				peer->setBarSettings(0);
				*request = peer->session().api().request(
					MTPmessages_HidePeerSettingsBar(peer->input())
				).send();
				box->closeBox();
			});
		}));
	}, _bar.lifetime());
}

void ContactStatus::setupEmojiStatusHandler(not_null<PeerData*> peer) {
	_inner->emojiStatusClicks(
	) | rpl::on_next([=] {
		Settings::ShowEmojiStatusPremium(_controller, peer);
	}, _bar.lifetime());
}

void ContactStatus::setupSetBotPhotoHandler(not_null<UserData*> user) {
	_inner->setBotPhotoClicks(
	) | rpl::on_next([=] {
		_controller->showEditPeerBox(user);
	}, _bar.lifetime());
}

void ContactStatus::show() {
	if (!_shown) {
		_shown = true;
		if (_state.type != State::Type::None && !_hiddenByForum) {
			_inner->showState(_state, _status, _context);
			_bar.toggleContent(true);
		}
	}
	_bar.show();
}

void ContactStatus::hide() {
	_bar.hide();
}

class BusinessBotStatus::Bar final : public Ui::RpWidget {
public:
	Bar(QWidget *parent);

	void showState(State state);

	[[nodiscard]] rpl::producer<> pauseClicks() const;
	[[nodiscard]] rpl::producer<> resumeClicks() const;
	[[nodiscard]] rpl::producer<> removeClicks() const;
	[[nodiscard]] rpl::producer<> manageClicks() const;

private:
	void paintEvent(QPaintEvent *e) override;
	int resizeGetHeight(int newWidth) override;

	void showMenu();

	UserData *_bot = nullptr;
	object_ptr<Ui::UserpicButton> _userpic = { nullptr };
	object_ptr<Ui::FlatLabel> _name;
	object_ptr<Ui::FlatLabel> _status;
	object_ptr<Ui::RoundButton> _togglePaused;
	object_ptr<Ui::IconButton> _settings;
	rpl::event_stream<> _removeClicks;
	rpl::event_stream<> _manageClicks;
	base::unique_qptr<Ui::PopupMenu> _menu;
	bool _paused = false;

};

BusinessBotStatus::Bar::Bar(QWidget *parent)
: RpWidget(parent)
, _name(this, st::historyBusinessBotName)
, _status(this, st::historyBusinessBotStatus)
, _togglePaused(
	this,
	rpl::single(QString()),
	st::historyBusinessBotToggle)
, _settings(this, st::historyBusinessBotSettings) {
	_name->setAttribute(Qt::WA_TransparentForMouseEvents);
	_status->setAttribute(Qt::WA_TransparentForMouseEvents);
	_togglePaused->setFullRadius(true);
	_settings->setClickedCallback([=] {
		showMenu();
	});
}

void BusinessBotStatus::Bar::showState(State state) {
	Expects(state.bot != nullptr);

	if (_bot != state.bot) {
		_bot = state.bot;
		_userpic = object_ptr<Ui::UserpicButton>(
			this,
			state.bot,
			st::historyBusinessBotPhoto);
		_userpic->setAttribute(Qt::WA_TransparentForMouseEvents);
		_userpic->show();
	}
	_name->setText(state.bot->name());
	_status->setText(state.paused
		? tr::lng_chatbot_status_paused(tr::now)
		: state.canReply
		? tr::lng_chatbot_status_can_reply(tr::now)
		: tr::lng_chatbot_status_views(tr::now));
	_togglePaused->setText(state.paused
		? tr::lng_chatbot_button_resume()
		: tr::lng_chatbot_button_pause());
	_togglePaused->setVisible(state.canReply || state.paused);
	_paused = state.paused;
	resizeToWidth(width());
}

rpl::producer<> BusinessBotStatus::Bar::pauseClicks() const {
	return _togglePaused->clicks() | rpl::filter([=] {
		return !_paused;
	}) | rpl::to_empty;
}

rpl::producer<> BusinessBotStatus::Bar::resumeClicks() const {
	return _togglePaused->clicks() | rpl::filter([=] {
		return _paused;
	}) | rpl::to_empty;
}

rpl::producer<> BusinessBotStatus::Bar::removeClicks() const {
	return _removeClicks.events();
}

rpl::producer<> BusinessBotStatus::Bar::manageClicks() const {
	return _manageClicks.events();
}

void BusinessBotStatus::Bar::showMenu() {
	if (_menu) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuExpandedSeparator);
	_menu->setDestroyedCallback([
		weak = base::make_weak(this),
		weakButton = base::make_weak(_settings.data()),
		menu = _menu.get()] {
		if (weak && weak->_menu == menu) {
			if (weakButton) {
				weakButton->setForceRippled(false);
			}
		}
	});
	_settings->setForceRippled(true);

	const auto addAction = Ui::Menu::CreateAddActionCallback(_menu);

	addAction(tr::lng_chatbot_menu_manage(tr::now), crl::guard(this, [=] {
		_manageClicks.fire({});
	}), &st::menuIconSettings);
	addAction({
		.text = (_togglePaused->isHidden()
			? tr::lng_chatbot_menu_revoke(tr::now)
			: tr::lng_chatbot_menu_remove(tr::now)),
		.handler = crl::guard(this, [=] { _removeClicks.fire({}); }),
		.icon = &st::menuIconDisableAttention,
		.isAttention = true,
	});

	_menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	_menu->popup(mapToGlobal(QPoint(
		width() + st::topBarMenuPosition.x(),
		st::topBarMenuPosition.y())));
}

void BusinessBotStatus::Bar::paintEvent(QPaintEvent *e) {
	QPainter p(this);
	p.fillRect(e->rect(), st::historyContactStatusButton.bgColor);
}

int BusinessBotStatus::Bar::resizeGetHeight(int newWidth) {
	const auto &st = st::defaultPeerList.item;
	_settings->moveToRight(0, 0, newWidth);
	if (_userpic) {
		_userpic->moveToLeft(
			st.photoPosition.x(),
			st.photoPosition.y(),
			newWidth);
	}
	auto available = newWidth - _settings->width() - st.namePosition.x();
	if (!_togglePaused->isHidden()) {
		_togglePaused->moveToRight(
			_settings->width(),
			(st.height - _togglePaused->height()) / 2,
			newWidth);
		available -= _togglePaused->width();
	}
	_name->resizeToWidth(available);
	_name->moveToLeft(st.namePosition.x(), st.namePosition.y(), newWidth);
	_status->resizeToWidth(available);
	_status->moveToLeft(
		st.statusPosition.x(),
		st.statusPosition.y(),
		newWidth);
	return st.height;
}

BusinessBotStatus::BusinessBotStatus(
	not_null<Window::SessionController*> window,
	not_null<Ui::RpWidget*> parent,
	not_null<PeerData*> peer)
: _controller(window)
, _inner(Ui::CreateChild<Bar>(parent.get()))
, _bar(parent, object_ptr<Bar>::fromRaw(_inner)) {
	setupState(peer);
	setupHandlers(peer);
}

auto BusinessBotStatus::PeerState(not_null<PeerData*> peer)
-> rpl::producer<State> {
	using SettingsChange = PeerData::BarSettings::Change;
	return peer->barSettingsValue(
	) | rpl::map([=](SettingsChange settings) -> State {
		using Flag = PeerBarSetting;
		return {
			.bot = peer->businessBot(),
			.manageUrl = peer->businessBotManageUrl(),
			.canReply = ((settings.value & Flag::BusinessBotCanReply) != 0),
			.paused = ((settings.value & Flag::BusinessBotPaused) != 0),
		};
	});
}

void BusinessBotStatus::setupState(not_null<PeerData*> peer) {
	if (!BarCurrentlyHidden(peer)) {
		peer->session().api().requestPeerSettings(peer);
	}
	PeerState(
		peer
	) | rpl::on_next([=](State state) {
		_state = state;
		if (!state.bot) {
			_bar.toggleContent(false);
		} else {
			_inner->showState(state);
			_bar.toggleContent(true);
		}
	}, _bar.lifetime());
}

void BusinessBotStatus::setupHandlers(not_null<PeerData*> peer) {
	_inner->pauseClicks(
	) | rpl::on_next([=] {
		peer->owner().chatbots().togglePaused(peer, true);
	}, _bar.lifetime());

	_inner->resumeClicks(
	) | rpl::on_next([=] {
		peer->owner().chatbots().togglePaused(peer, false);
	}, _bar.lifetime());

	_inner->removeClicks(
	) | rpl::on_next([=] {
		peer->owner().chatbots().removeFrom(peer);
	}, _bar.lifetime());

	_inner->manageClicks(
	) | rpl::on_next([=] {
		UrlClickHandler::Open(
			_state.manageUrl,
			QVariant::fromValue(ClickHandlerContext{
				.sessionWindow = base::make_weak(_controller),
				.botStartAutoSubmit = true,
			}));
	}, _bar.lifetime());
}

void BusinessBotStatus::show() {
	if (!_shown) {
		_shown = true;
		if (_state.bot) {
			_inner->showState(_state);
			_bar.toggleContent(true);
		}
	}
	_bar.show();
}

void BusinessBotStatus::hide() {
	_bar.hide();
}

TopicReopenBar::TopicReopenBar(
	not_null<Ui::RpWidget*> parent,
	not_null<Data::ForumTopic*> topic)
: _topic(topic)
, _reopen(Ui::CreateChild<Ui::FlatButton>(
	parent.get(),
	tr::lng_forum_topic_reopen(tr::now),
	st::historyContactStatusButton))
, _bar(parent, object_ptr<Ui::FlatButton>::fromRaw(_reopen)) {
	setupState();
	setupHandler();
}

void TopicReopenBar::setupState() {
	const auto channel = _topic->channel();
	auto canToggle = !channel
		? (rpl::single(false) | rpl::type_erased)
		: (_topic->my() || channel->amCreator())
		? (rpl::single(true) | rpl::type_erased)
		: channel->adminRightsValue(
		) | rpl::map([=] { return _topic->canToggleClosed(); });

	rpl::combine(
		_topic->session().changes().topicFlagsValue(
			_topic,
			Data::TopicUpdate::Flag::Closed),
		std::move(canToggle)
	) | rpl::on_next([=](const auto &, bool can) {
		_bar.toggleContent(can && _topic->closed());
	}, _bar.lifetime());
}

void TopicReopenBar::setupHandler() {
	_reopen->setClickedCallback([=] {
		_topic->setClosedAndSave(false);
	});
}

class PaysStatus::Bar final : public Ui::RpWidget {
public:
	Bar(QWidget *parent, not_null<PeerData*> peer);

	void showState(State state);

	[[nodiscard]] rpl::producer<> removeClicks() const;

private:
	void paintEvent(QPaintEvent *e) override;
	int resizeGetHeight(int newWidth) override;

	not_null<PeerData*> _peer;
	object_ptr<Ui::FlatLabel> _label;
	object_ptr<Ui::LinkButton> _remove;
	rpl::event_stream<> _removeClicks;

};

PaysStatus::Bar::Bar(QWidget *parent, not_null<PeerData*> peer)
: RpWidget(parent)
, _peer(peer)
, _label(this, st::paysStatusLabel)
, _remove(this, tr::lng_payment_bar_button(tr::now)) {
	_label->setAttribute(Qt::WA_TransparentForMouseEvents);
}

void PaysStatus::Bar::showState(State state) {
	_label->setMarkedText(tr::lng_payment_bar_text(
		tr::now,
		lt_name,
		TextWithEntities{ _peer->shortName() },
		lt_cost,
		PaidSendButtonText(tr::now, state.perMessage),
		tr::marked));
	resizeToWidth(width());
}

rpl::producer<> PaysStatus::Bar::removeClicks() const {
	return _remove->clicks() | rpl::to_empty;
}

void PaysStatus::Bar::paintEvent(QPaintEvent *e) {
	QPainter p(this);
	p.fillRect(e->rect(), st::historyContactStatusButton.bgColor);
}

int PaysStatus::Bar::resizeGetHeight(int newWidth) {
	const auto skip = st::defaultPeerListItem.photoPosition.y();
	_label->resizeToWidth(newWidth - skip);
	_label->moveToLeft(skip, skip, newWidth);
	_remove->move(
		(newWidth - _remove->width()) / 2,
		skip + _label->height() + skip);
	return _remove->y() + _remove->height() + skip;
}

PaysStatus::PaysStatus(
	not_null<Window::SessionController*> window,
	not_null<Ui::RpWidget*> parent,
	not_null<UserData*> user)
: _controller(window)
, _user(user)
, _paidAlready(std::make_shared<rpl::variable<int>>())
, _inner(Ui::CreateChild<Bar>(parent.get(), user))
, _bar(parent, object_ptr<Bar>::fromRaw(_inner)) {
	setupState();
	setupHandlers();
}

void PaysStatus::setupState() {
	_user->session().api().requestPeerSettings(_user);

	_user->session().changes().peerFlagsValue(
		_user,
		Data::PeerUpdate::Flag::PaysPerMessage
	) | rpl::on_next([=] {
		_state = State{ _user->paysPerMessage() };
		if (_state.perMessage > 0) {
			_inner->showState(_state);
			_bar.toggleContent(true);
		} else {
			_bar.toggleContent(false);
		}
	}, _bar.lifetime());
}

void PaysStatus::setupHandlers() {
	_inner->removeClicks(
	) | rpl::on_next([=] {
		Window::PeerMenuConfirmToggleFee(
			_controller,
			_paidAlready,
			_user->session().user(),
			_user,
			true);
	}, _bar.lifetime());
}

void PaysStatus::show() {
	if (!_shown) {
		_shown = true;
		if (_state.perMessage > 0) {
			_inner->showState(_state);
			_bar.toggleContent(true);
		}
	}
	_bar.show();
}

void PaysStatus::hide() {
	_bar.hide();
}

} // namespace HistoryView

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_hidden_card.h"

#include "data/data_changes.h"
#include "data/data_peer.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/effects/ripple_animation.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/widgets/buttons.h"
#include "ui/painter.h"
#include "ui/userpic_view.h"

#include "styles/style_basic.h"
#include "styles/style_dialogs.h"
#include "styles/style_menu_icons.h"

namespace Dialogs {
namespace {

[[nodiscard]] int HeaderHeight() {
	return std::max({
		st::newsHiddenCardUndo.height,
		st::newsHiddenCardIcon.height(),
		st::semiboldFont->height,
	});
}

[[nodiscard]] int OptionHeight() {
	const auto &padding = st::newsHiddenCardOptionPadding;
	return padding.top()
		+ std::max({
			st::menuIconDislike.height(),
			Ui::Emoji::GetCustomSizeNormal(),
			st::normalFont->height,
		})
		+ padding.bottom();
}

[[nodiscard]] int CardHeight() {
	const auto &padding = st::newsHiddenCardPadding;
	const auto skip = st::newsHiddenCardSkip;
	return padding.top()
		+ HeaderHeight()
		+ skip
		+ OptionHeight()
		+ skip
		+ OptionHeight()
		+ padding.bottom();
}

[[nodiscard]] QRect CardRect(int width) {
	const auto &padding = st::newsRowPadding;
	return QRect(
		padding.left(),
		padding.top(),
		std::max(width - padding.left() - padding.right(), 0),
		CardHeight());
}

[[nodiscard]] QRect InnerRect(QRect card) {
	const auto inner = card.marginsRemoved(st::newsHiddenCardPadding);
	return QRect(
		inner.x(),
		inner.y(),
		std::max(inner.width(), 0),
		std::max(inner.height(), 0));
}

[[nodiscard]] QString ChannelPhrase(
		const style::font &font,
		int available,
		tr::phrase<lngtag_channel> phrase,
		const QString &name) {
	auto result = phrase(tr::now, lt_channel, name);
	if (font->width(result) <= available) {
		return result;
	}
	const auto room = available
		- font->width(phrase(tr::now, lt_channel, QString()));
	return (room >= font->elidew)
		? phrase(tr::now, lt_channel, font->elided(name, room))
		: font->elided(result, available);
}

} // namespace

class NewsHiddenCard::Option final : public Ui::RippleButton {
public:
	Option(QWidget *parent, PeerData *peer);

	void refresh();

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	[[nodiscard]] QString text(int available) const;
	void validateLoading(bool loading);

	PeerData * const _peer = nullptr;
	Ui::PeerUserpicView _userpic;
	rpl::lifetime _loading;

};

NewsHiddenCard::Option::Option(QWidget *parent, PeerData *peer)
: RippleButton(parent, st::newsHiddenCardOptionRipple)
, _peer(peer) {
	refresh();
}

void NewsHiddenCard::Option::refresh() {
	setAccessibleName(_peer
		? tr::lng_news_hidden_from_channel(tr::now, lt_channel, _peer->name())
		: tr::lng_news_hidden_like_this(tr::now));
	update();
}

void NewsHiddenCard::Option::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = st::newsHiddenCardOptionRadius;
		p.setPen(Qt::NoPen);
		p.setBrush(isOver()
			? st::newsHiddenCardOptionBgOver
			: st::newsHiddenCardOptionBg);
		p.drawRoundedRect(rect(), radius, radius);
	}
	paintRipple(p, 0, 0);

	const auto &padding = st::newsHiddenCardOptionPadding;
	const auto &icon = st::menuIconDislike;
	const auto slot = icon.width();
	if (_peer) {
		const auto size = Ui::Emoji::GetCustomSizeNormal();
		_peer->paintUserpicLeft(
			p,
			_userpic,
			padding.left() + (slot - size) / 2,
			(height() - size) / 2,
			width(),
			size);
		validateLoading(Ui::PeerUserpicLoading(_userpic));
	} else {
		icon.paint(p, padding.left(), (height() - icon.height()) / 2, width());
	}

	const auto &font = st::normalFont;
	const auto left = padding.left() + slot + st::newsHiddenCardOptionSkip;
	const auto available = std::max(width() - left - padding.right(), 0);
	p.setPen(st::windowFg);
	p.setFont(font);
	Ui::DrawTextLeft(
		p,
		left,
		(height() - font->height) / 2,
		width(),
		text(available));
}

QImage NewsHiddenCard::Option::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(
		size(),
		st::newsHiddenCardOptionRadius);
}

QString NewsHiddenCard::Option::text(int available) const {
	const auto &font = st::normalFont;
	return _peer
		? ChannelPhrase(
			font,
			available,
			tr::lng_news_hidden_from_channel,
			_peer->name())
		: font->elided(tr::lng_news_hidden_like_this(tr::now), available);
}

void NewsHiddenCard::Option::validateLoading(bool loading) {
	if (!loading) {
		_loading.destroy();
	} else if (!_loading) {
		_peer->session().downloaderTaskFinished(
		) | rpl::on_next([=] {
			update();
		}, _loading);
	}
}

NewsHiddenCard::NewsHiddenCard(QWidget *parent, not_null<PeerData*> peer)
: RpWidget(parent)
, _peer(peer)
, _undo(Ui::CreateChild<Ui::RoundButton>(
	this,
	tr::lng_news_hidden_undo(),
	st::newsHiddenCardUndo))
, _fromChannel(Ui::CreateChild<Option>(this, peer.get()))
, _likeThis(Ui::CreateChild<Option>(this, nullptr)) {
	setAttribute(Qt::WA_OpaquePaintEvent);
	setCursor(style::cur_default);

	_undo->setClickedCallback([=] {
		crl::on_main(this, [=] {
			_undoRequests.fire({});
		});
	});
	_fromChannel->setClickedCallback([=] {
		setState(State::NoChannel);
	});
	_likeThis->setClickedCallback([=] {
		setState(State::FewerLikeThis);
	});

	_undo->widthValue() | rpl::on_next([=] {
		if (width() > 0) {
			resizeToWidth(width());
		}
		update();
	}, lifetime());

	using Flag = Data::PeerUpdate::Flag;
	rpl::merge(
		Lang::Updated(),
		_peer->session().changes().peerUpdates(
			_peer,
			Flag::Name | Flag::Photo
		) | rpl::to_empty
	) | rpl::on_next([=] {
		refresh();
	}, lifetime());
}

rpl::producer<> NewsHiddenCard::undoRequests() const {
	return _undoRequests.events();
}

rpl::producer<bool> NewsHiddenCard::confirmations() const {
	return _confirmations.events();
}

int NewsHiddenCard::resizeGetHeight(int newWidth) {
	const auto inner = InnerRect(CardRect(newWidth));
	const auto header = HeaderHeight();
	_undo->moveToRight(
		newWidth - inner.x() - inner.width(),
		inner.y() + (header - _undo->height()) / 2,
		newWidth);

	const auto option = OptionHeight();
	const auto skip = st::newsHiddenCardSkip;
	const auto first = inner.y() + header + skip;
	_fromChannel->setGeometryToLeft(
		inner.x(),
		first,
		inner.width(),
		option,
		newWidth);
	_likeThis->setGeometryToLeft(
		inner.x(),
		first + option + skip,
		inner.width(),
		option,
		newWidth);

	const auto &padding = st::newsRowPadding;
	return padding.top() + CardHeight() + padding.bottom();
}

void NewsHiddenCard::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::dialogsBg);

	const auto card = CardRect(width());
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = st::newsHiddenCardRadius;
		p.setPen(Qt::NoPen);
		p.setBrush(st::newsHiddenCardBg);
		p.drawRoundedRect(style::rtlrect(card, width()), radius, radius);
	}
	if (_state == State::Hidden) {
		paintHeader(p, card);
	} else {
		paintConfirmation(p, card);
	}
}

void NewsHiddenCard::setState(State state) {
	if (_state == state) {
		return;
	}
	_state = state;
	_undo->hide();
	_fromChannel->hide();
	_likeThis->hide();
	update();
	_confirmations.fire(state == State::NoChannel);
}

void NewsHiddenCard::refresh() {
	_fromChannel->refresh();
	_likeThis->refresh();
	update();
}

void NewsHiddenCard::paintHeader(QPainter &p, QRect card) const {
	const auto inner = InnerRect(card);
	const auto header = HeaderHeight();
	const auto &icon = st::newsHiddenCardIcon;
	icon.paint(
		p,
		inner.x(),
		inner.y() + (header - icon.height()) / 2,
		width());

	const auto &font = st::semiboldFont;
	const auto left = inner.x() + icon.width() + st::newsHiddenCardIconSkip;
	const auto right = inner.x()
		+ inner.width()
		- _undo->width()
		- st::newsRowHeaderSkip;
	p.setPen(st::dialogsNameFg);
	p.setFont(font);
	Ui::DrawTextLeft(
		p,
		left,
		inner.y() + (header - font->height) / 2,
		width(),
		font->elided(
			tr::lng_news_hidden_title(tr::now),
			std::max(right - left, 0)));
}

void NewsHiddenCard::paintConfirmation(QPainter &p, QRect card) const {
	const auto inner = InnerRect(card);
	const auto &icon = st::newsHiddenCardCheck;
	const auto &font = st::normalFont;
	const auto skip = st::newsHiddenCardCheckSkip;
	const auto group = icon.height() + skip + font->height;
	const auto top = card.y() + (card.height() - group) / 2;
	icon.paint(
		p,
		card.x() + (card.width() - icon.width()) / 2,
		top,
		width());

	const auto text = (_state == State::NoChannel)
		? ChannelPhrase(
			font,
			inner.width(),
			tr::lng_news_hidden_no_channel,
			_peer->name())
		: font->elided(tr::lng_news_hidden_fewer(tr::now), inner.width());
	const auto textWidth = font->width(text);
	p.setPen(st::windowSubTextFg);
	p.setFont(font);
	Ui::DrawTextLeft(
		p,
		inner.x() + (inner.width() - textWidth) / 2,
		top + icon.height() + skip,
		width(),
		text,
		textWidth);
}

} // namespace Dialogs

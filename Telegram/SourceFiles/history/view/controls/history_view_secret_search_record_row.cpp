/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_secret_search_record_row.h"

#include "base/unixtime.h"
#include "data/data_peer.h"
#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "ui/painter.h"
#include "ui/text/format_values.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"

namespace HistoryView {

SecretSearchRecordRow::SecretSearchRecordRow(
	not_null<PeerData*> peer,
	MsgId msgId,
	const QString &text,
	TimeId date,
	bool out,
	std::shared_ptr<TimeId> deadline)
: PeerListRow(peer, msgId.bare)
, _msgId(msgId)
, _deadline(std::move(deadline))
, _name(
		st::semiboldTextStyle,
		out ? tr::lng_from_you(tr::now) : peer->name())
, _date(Ui::FormatDialogsDate(base::unixtime::parse(date)))
, _text(st::dialogsTextStyle, text) {
}

bool SecretSearchRecordRow::available() const {
	const auto secret = peer()->asSecretChat();
	const auto chat = secret
		? peer()->session().secretChats().chatByRawId(secret->rawId())
		: nullptr;
	return chat
		&& _deadline
		&& (!*_deadline || *_deadline > base::unixtime::now())
		&& chat->recordAccessible(_msgId);
}

void SecretSearchRecordRow::paint(
		QPainter &p,
		QRect fullRect,
		bool selected) {
	const auto st = &st::defaultDialogRow;
	p.fillRect(fullRect, selected ? st::dialogsBgOver : st::dialogsBg);
	if (!available()) {
		return;
	}
	const auto photo = QRect(
		st->padding.left(),
		st->padding.top(),
		st->photoSize,
		st->photoSize);
	paintUserpic(
		p,
		st::searchInChatPeerList.item,
		photo.left(),
		photo.top(),
		fullRect.width());
	const auto right = fullRect.width() - st->padding.right();
	const auto dateWidth = st::dialogsDateFont->width(_date);
	p.setPen(selected ? st::dialogsNameFgOver : st::dialogsNameFg);
	_name.drawLeftElided(
		p,
		st->nameLeft,
		st->nameTop,
		right - st->nameLeft - dateWidth - st::dialogsDateSkip,
		fullRect.width());
	p.setFont(st::dialogsDateFont);
	p.setPen(selected ? st::dialogsDateFgOver : st::dialogsDateFg);
	Ui::DrawTextRight(
		p,
		st->padding.right(),
		st->nameTop,
		fullRect.width(),
		_date,
		dateWidth);
	p.setPen(selected ? st::dialogsTextFgOver : st::dialogsTextFg);
	_text.drawLeftElided(
		p,
		st->textLeft,
		st->textTop,
		right - st->textLeft,
		fullRect.width());
}

} // namespace HistoryView

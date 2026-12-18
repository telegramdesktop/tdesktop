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
		st::dialogsTextStyle,
		out ? tr::lng_from_you(tr::now) : peer->name())
, _date(
		st::dialogsTextStyle,
		langDateTime(base::unixtime::parse(date)))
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
	const auto left = st->textLeft;
	const auto width = fullRect.width()
		- left
		- st->padding.right();
	const auto nameFg = selected
		? st::dialogsNameFgOver
		: st::dialogsNameFg;
	const auto textFg = selected
		? st::dialogsTextFgOver
		: st::dialogsTextFg;
	const auto dateWidth = _date.maxWidth();
	p.setPen(dateWidth ? nameFg : textFg);
	_name.drawLeft(
		p,
		left,
		st->textTop,
		width - dateWidth,
		fullRect.width());
	p.setPen(selected
		? st::dialogsTextFgServiceOver
		: st::dialogsTextFgService);
	_date.drawRight(
		p,
		fullRect.width() - st->padding.right(),
		st->textTop,
		dateWidth,
		fullRect.width());
	p.setPen(textFg);
	_text.drawLeftElided(
		p,
		left,
		st->textTop + st::dialogsTextStyle.font->height,
		width,
		fullRect.width());
}

} // namespace HistoryView

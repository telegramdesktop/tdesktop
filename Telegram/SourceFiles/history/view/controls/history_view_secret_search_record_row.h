/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "boxes/peer_list_box.h"

namespace HistoryView {

class SecretSearchRecordRow final : public PeerListRow {
public:
	SecretSearchRecordRow(
		not_null<PeerData*> peer,
		MsgId msgId,
		const QString &text,
		TimeId date,
		bool out,
		std::shared_ptr<TimeId> deadline);

	[[nodiscard]] MsgId msgId() const {
		return _msgId;
	}

	[[nodiscard]] bool available() const;

	void paint(QPainter &p, QRect fullRect, bool selected);

private:
	MsgId _msgId = 0;
	std::shared_ptr<TimeId> _deadline;
	Ui::Text::String _name;
	Ui::Text::String _date;
	Ui::Text::String _text;

};

} // namespace HistoryView

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/rp_widget.h"

class QPainter;
class PeerData;

namespace Ui {
class RoundButton;
} // namespace Ui

namespace Dialogs {

class NewsHiddenCard final : public Ui::RpWidget {
public:
	NewsHiddenCard(QWidget *parent, not_null<PeerData*> peer);

	[[nodiscard]] rpl::producer<> undoRequests() const;
	[[nodiscard]] rpl::producer<bool> confirmations() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	class Option;

	enum class State : uchar {
		Hidden,
		FewerLikeThis,
		NoChannel,
	};

	void setState(State state);
	void refresh();
	void paintHeader(QPainter &p, QRect card) const;
	void paintConfirmation(QPainter &p, QRect card) const;

	const not_null<PeerData*> _peer;
	const not_null<Ui::RoundButton*> _undo;
	const not_null<Option*> _fromChannel;
	const not_null<Option*> _likeThis;
	rpl::event_stream<> _undoRequests;
	rpl::event_stream<bool> _confirmations;
	State _state = State::Hidden;

};

} // namespace Dialogs

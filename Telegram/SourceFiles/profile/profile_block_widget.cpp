/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "profile/profile_block_widget.h"

#include "ui/painter.h"

#include "styles/style_profile.h"

namespace Profile {

BlockWidget::BlockWidget(
	QWidget *parent,
	PeerData *peer,
	const QString &title) : RpWidget(parent)
, _peer(peer)
, _title(title) {
}

int BlockWidget::contentTop() const {
	return emptyTitle() ? 0 : (st::profileBlockMarginTop + st::profileBlockTitleHeight);
}

void BlockWidget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	paintTitle(p);
	paintContents(p);
}

void BlockWidget::paintTitle(QPainter &p) {
	if (emptyTitle()) return;

	p.setFont(st::profileBlockTitleFont);
	p.setPen(st::profileBlockTitleFg);
	int titleLeft = st::profileBlockTitlePosition.x();
	int titleTop = st::profileBlockMarginTop + st::profileBlockTitlePosition.y();
	Ui::DrawTextLeft(p, titleLeft, titleTop, width(), _title);
}

} // namespace Profile

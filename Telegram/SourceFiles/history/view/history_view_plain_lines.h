/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/history_view_element.h"
#include "history/view/history_view_reply.h"
#include "ui/text/text.h"

namespace HistoryView {

struct Reply::PlainLayout {
	QRect rect;
	int iconSkip = 0;
	int nameWidth = 0;
	int firstLeft = 0;
	int firstWidth = 0;
	int secondWidth = 0;
};

struct PlainLines : RuntimeComponent<PlainLines, Element> {
	Ui::Text::String forward;
	ClickHandlerPtr forwardLink;
	QRect forwardRect;
	Reply::PlainLayout reply;
	mutable bool forwardHit = false;
};

} // namespace HistoryView

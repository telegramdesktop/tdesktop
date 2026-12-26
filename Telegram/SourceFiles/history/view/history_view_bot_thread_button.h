/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/abstract_button.h"

class History;
class HistoryItem;

namespace Data {
class ForumTopic;
} // namespace Data

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView {

class BotThreadButton final : public Ui::AbstractButton {
public:
	BotThreadButton(
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> controller,
		not_null<Data::ForumTopic*> topic);

	static void TrackLastTopic(
		not_null<History*> history,
		Fn<void()> refresh,
		rpl::lifetime &lifetime);
	static void Refresh(
		std::unique_ptr<BotThreadButton> &button,
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> controller,
		HistoryItem *last);

	[[nodiscard]] int reservedHeight() const;
	void place(int width, int top, bool wide);

private:
	void paintEvent(QPaintEvent *e) override;

	const not_null<Window::SessionController*> _controller;
	const base::weak_ptr<Data::ForumTopic> _topic;

};

} // namespace HistoryView

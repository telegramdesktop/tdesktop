/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_news_interests.h"
#include "base/unique_qptr.h"
#include "ui/rp_widget.h"

namespace ChatHelpers {
enum class PauseReason;
} // namespace ChatHelpers

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs {

class NewsInterestsSelector final : public Ui::RpWidget {
public:
	NewsInterestsSelector(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		ChatHelpers::PauseReason pauseReason);
	~NewsInterestsSelector();

	[[nodiscard]] rpl::producer<> layoutChanges() const;

protected:
	int resizeGetHeight(int newWidth) override;

private:
	class Pill;

	void refresh();

	const not_null<Window::SessionController*> _controller;
	const ChatHelpers::PauseReason _pauseReason;
	std::vector<Api::NewsInterestCategory> _categories;
	std::vector<base::unique_qptr<Pill>> _pills;
	rpl::event_stream<> _layoutChanges;

};

class NewsInterestsBlock final : public Ui::RpWidget {
public:
	NewsInterestsBlock(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	void setSeparator(bool separator);
	[[nodiscard]] rpl::producer<> layoutChanges() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	const not_null<NewsInterestsSelector*> _selector;
	QString _heading;
	rpl::event_stream<> _layoutChanges;
	bool _separator = false;

};

void NewsInterestsBox(
	not_null<Ui::GenericBox*> box,
	not_null<Window::SessionController*> controller);

} // namespace Dialogs

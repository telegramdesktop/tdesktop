/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_news_interests.h"
#include "base/unique_qptr.h"
#include "ui/effects/animations.h"
#include "ui/widgets/buttons.h"
#include "ui/rp_widget.h"

namespace ChatHelpers {
enum class PauseReason;
} // namespace ChatHelpers

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs {

class NewsInterestsSelector final : public Ui::RpWidget {
public:
	NewsInterestsSelector(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		ChatHelpers::PauseReason pauseReason,
		not_null<rpl::variable<base::flat_set<int>>*> selected);
	~NewsInterestsSelector();

	[[nodiscard]] rpl::producer<> layoutChanges() const;

protected:
	int resizeGetHeight(int newWidth) override;

private:
	class Pill;

	void refresh();
	void applySelected();

	const not_null<Window::SessionController*> _controller;
	const ChatHelpers::PauseReason _pauseReason;
	const not_null<rpl::variable<base::flat_set<int>>*> _selected;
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
	[[nodiscard]] const base::flat_set<int> &chosen() const;
	[[nodiscard]] rpl::producer<int> chosenCountValue() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	rpl::variable<base::flat_set<int>> _chosen;
	const not_null<NewsInterestsSelector*> _selector;
	QString _heading;
	rpl::event_stream<> _layoutChanges;
	bool _separator = false;

};

class NewsInterestsSaveButton final : public Ui::RippleButton {
public:
	NewsInterestsSaveButton(
		not_null<Ui::RpWidget*> parent,
		rpl::producer<int> count);

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	void setCount(int count);
	[[nodiscard]] int badgeWidth() const;
	void updateSize();
	void updatePosition();

	const not_null<Ui::RpWidget*> _parent;
	Ui::Animations::Simple _shownAnimation;
	QString _text;
	QString _countText;
	int _textWidth = 0;
	int _countWidth = 0;
	bool _shown = false;

};

} // namespace Dialogs

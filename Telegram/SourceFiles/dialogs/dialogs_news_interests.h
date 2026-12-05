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

namespace Data {
class ChatFilter;
} // namespace Data

namespace Ui {
class FlatLabel;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs {

class NewsPill;

[[nodiscard]] QString NewsLanguageName(const QString &code);
[[nodiscard]] bool NewsFolderShown(
	const Data::ChatFilter &filter,
	const base::flat_set<int> &saved);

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
	void refresh();
	void applySelected();

	const not_null<Window::SessionController*> _controller;
	const ChatHelpers::PauseReason _pauseReason;
	const not_null<rpl::variable<base::flat_set<int>>*> _selected;
	std::vector<Api::NewsInterestCategory> _categories;
	std::vector<base::unique_qptr<NewsPill>> _pills;
	rpl::event_stream<> _layoutChanges;

};

class NewsLanguagesSelector final : public Ui::RpWidget {
public:
	NewsLanguagesSelector(
		QWidget *parent,
		not_null<rpl::variable<base::flat_set<QString>>*> selected,
		Fn<void()> more);
	NewsLanguagesSelector(
		QWidget *parent,
		not_null<rpl::variable<base::flat_set<QString>>*> selected,
		const std::vector<QString> &codes);
	~NewsLanguagesSelector();

protected:
	int resizeGetHeight(int newWidth) override;

private:
	void setupSelection();
	void addPill(const QString &code);

	const not_null<rpl::variable<base::flat_set<QString>>*> _selected;
	std::vector<QString> _codes;
	std::vector<base::unique_qptr<NewsPill>> _pills;

};

class NewsFoldersSelector final : public Ui::RpWidget {
public:
	NewsFoldersSelector(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		ChatHelpers::PauseReason pauseReason,
		not_null<rpl::variable<base::flat_set<int>>*> selected);
	~NewsFoldersSelector();

	void refresh(const base::flat_set<int> &saved);
	[[nodiscard]] const std::vector<int> &ids() const;

protected:
	int resizeGetHeight(int newWidth) override;

private:
	void applySelected();

	const not_null<Window::SessionController*> _controller;
	const ChatHelpers::PauseReason _pauseReason;
	const not_null<rpl::variable<base::flat_set<int>>*> _selected;
	std::vector<int> _ids;
	std::vector<base::unique_qptr<NewsPill>> _pills;

};

class NewsSettingsBlock : public Ui::RpWidget {
public:
	explicit NewsSettingsBlock(QWidget *parent);

	void setSeparator(bool separator);
	[[nodiscard]] rpl::producer<> layoutChanges() const;

protected:
	void setHeading(rpl::producer<QString> text);
	void setWrappedHeading(rpl::producer<QString> text);
	void refreshLayout();

	[[nodiscard]] virtual int resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) = 0;

	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	QString _heading;
	Ui::FlatLabel *_label = nullptr;
	rpl::lifetime _headingLifetime;
	rpl::event_stream<> _layoutChanges;
	int _headingTop = 0;
	bool _separator = false;

};

class NewsInterestsBlock final : public NewsSettingsBlock {
public:
	NewsInterestsBlock(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] const base::flat_set<int> &chosen() const;
	[[nodiscard]] rpl::producer<int> chosenCountValue() const;

protected:
	int resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) override;

private:
	rpl::variable<base::flat_set<int>> _chosen;
	const not_null<NewsInterestsSelector*> _selector;

};

class NewsTranslationBlock final : public NewsSettingsBlock {
public:
	explicit NewsTranslationBlock(QWidget *parent);

	[[nodiscard]] const QString &target() const;
	[[nodiscard]] rpl::producer<> translateRequests() const;
	[[nodiscard]] rpl::producer<> notNowRequests() const;

	void showLanguages(const std::vector<QString> &codes);
	[[nodiscard]] bool languagesShown() const;
	[[nodiscard]] const base::flat_set<QString> &chosen() const;

protected:
	int resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) override;

private:
	const QString _target;
	const not_null<Ui::RoundButton*> _accept;
	const not_null<Ui::RoundButton*> _notNow;
	rpl::variable<base::flat_set<QString>> _chosen;
	NewsLanguagesSelector *_languages = nullptr;
	rpl::event_stream<> _translateRequests;
	rpl::event_stream<> _notNowRequests;

};

class NewsSourcesBlock final : public NewsSettingsBlock {
public:
	NewsSourcesBlock(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		int archived,
		Fn<void(bool include)> answer);

	[[nodiscard]] const base::flat_set<int> &chosen() const;
	[[nodiscard]] rpl::producer<int> chosenCountValue() const;

protected:
	int resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) override;

private:
	rpl::variable<base::flat_set<int>> _chosen;
	Ui::RpWidget *_content = nullptr;

};

class NewsInterestsSaveButton final : public Ui::RippleButton {
public:
	NewsInterestsSaveButton(
		not_null<Ui::RpWidget*> parent,
		rpl::producer<std::optional<int>> state);

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	void setState(std::optional<int> state, const QString &text);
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

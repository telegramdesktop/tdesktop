/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "ui/controls/warning_tooltip.h"
#include "window/section_memento.h"
#include "window/section_widget.h"

namespace Api {
enum class NewsFeedType : uchar;
} // namespace Api

namespace Info::Profile {
class TabsStrip;
} // namespace Info::Profile

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class ElasticScroll;
class SlidingTabs;
} // namespace Ui

namespace Dialogs {

class NewsList;

class NewsMemento final : public Window::SectionMemento {
public:
	object_ptr<Window::SectionWidget> createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) override;

};

class NewsSection final : public Window::SectionWidget {
public:
	NewsSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~NewsSection();

	[[nodiscard]] Fn<void()> startSettingsVisit();
	void showSettingsSaved();
	void reloadAdded();

	bool showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) override;
	bool showBackInternal() override;
	QPixmap grabForShowAnimation(
		const Window::SectionSlideParams &params) override;
	void checkActivation() override;

	bool floatPlayerHandleWheelEvent(QEvent *e) override;
	QRect floatPlayerAvailableRect() override;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

	void showFinishedHook() override;
	void doSetInnerFocus() override;

private:
	class TopBar;
	struct List {
		Ui::ElasticScroll *scroll = nullptr;
		NewsList *list = nullptr;
	};

	static constexpr auto kTabsCount = 2;

	static void UpdateListVisibleArea(const List &list);
	static void SetupNewPostsButton(const List &tab);

	void setupList(int index, Api::NewsFeedType type);
	[[nodiscard]] List createTab(
		not_null<Ui::ElasticScroll*> scroll,
		Api::NewsFeedType type);
	[[nodiscard]] List createList(
		not_null<Ui::ElasticScroll*> scroll,
		Api::NewsFeedType type,
		int topSkip = 0);
	void setupSearch();
	void keepForYou();
	void showTab(int index);
	void updateSearchQuery(const QString &query);
	void sendSearch();
	void updateSearchVisibility();
	void updateControlsGeometry();
	void closeSearch();
	void requestClose();
	void retireSettingsSaved();

	const object_ptr<TopBar> _topBar;
	const object_ptr<Ui::SlidingTabs> _body;
	const object_ptr<Ui::RpWidget> _stripBand;
	const object_ptr<Info::Profile::TabsStrip> _strip;
	std::array<List, kTabsCount> _lists;
	List _results;
	QString _searchQuery;
	base::Timer _searchTimer;
	Ui::WarningTooltip _settingsSaved;
	base::has_weak_ptr _settingsSavedGuard;
	int _active = 0;
	bool _settingsSavedPending = false;
	rpl::lifetime _protection;

};

[[nodiscard]] NewsSection *FindNewsSection(
	not_null<Main::Session*> session);

} // namespace Dialogs

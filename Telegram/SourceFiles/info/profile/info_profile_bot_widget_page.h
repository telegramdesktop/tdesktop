/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/event_filter.h"
#include "base/unique_qptr.h"
#include "data/data_user.h"
#include "info/info_content_widget.h"
#include "tgw/tgw_media.h"

class QMouseEvent;

namespace Tgw {
class RendererCore;
class Runtime;
} // namespace Tgw

namespace Ui {
class BoxShadow;
class FlatLabel;
class IconButton;
class PopupMenu;
class RoundButton;
class VerticalLayout;
} // namespace Ui

namespace Info::Profile {

class Badge;
class Memento;

struct BotWidgetPageDescriptor {
	not_null<UserData*> bot;
	BotProfileWidget widget;
	QByteArray html;
	Tgw::MessageContext context;
};

[[nodiscard]] std::optional<BotWidgetPageDescriptor> LookupBotWidgetPage(
	not_null<UserData*> bot);

void WatchBotWidgetChanges(
	not_null<ContentWidget*> content,
	not_null<Controller*> controller,
	not_null<UserData*> user,
	const BotWidgetPageDescriptor *page);

[[nodiscard]] bool ShowBotWidgetPageWhenReady(
	not_null<Window::SessionController*> controller,
	not_null<QWidget*> parent,
	not_null<Window::SectionMemento*> memento,
	const Window::SectionShow &params,
	QRect layer,
	QRect section,
	bool third,
	bool sectionAnimated);

class BotWidgetPage final : public ContentWidget {
public:
	BotWidgetPage(
		QWidget *parent,
		not_null<Controller*> controller,
		const BotWidgetPageDescriptor &descriptor);
	~BotWidgetPage();

	bool showInternal(not_null<ContentMemento*> memento) override;
	void setInternalState(
		const QRect &geometry,
		not_null<Memento*> memento);

	void setIsStackBottom(bool isStackBottom) override;
	void enableBackButton() override;
	void applyAdditionalScroll(int additionalScroll) override;
	rpl::producer<QString> title() override;

	void prime(Fn<void()> ready);

private:
	enum class Action : uchar {
		None,
		Restart,
		Start,
		OpenApp,
	};

	std::shared_ptr<ContentMemento> doCreateMemento() override;

	void setupRuntime(const BotWidgetPageDescriptor &descriptor);
	void setupBody();
	void setupChrome();
	void setupWarning();
	void warningChanged();
	void invalidateActions();
	void setupGeometry();
	void refreshNavigation();
	void applyAction(Action action);
	void actionClicked(Action action);
	void startBot(Action action);
	[[nodiscard]] bool disclosed() const;
	[[nodiscard]] bool actionCurrent(Action action) const;
	void showMenu();
	void showNativeProfile();
	void updateChromeGeometry();
	void layoutTitle(QRect area, int inset);
	void paintBacking(const Ui::BoxShadow &shadow);
	[[nodiscard]] Action chooseAction() const;
	void refreshTheme();
	void refreshGeometry();
	void resizeBody();
	void restoreScroll(int top);
	void scrolled(int top);
	void documentChanged();
	void startPrimed();
	void checkPrimed();
	[[nodiscard]] bool applyRenderTarget();
	void routeWheels(not_null<Ui::RpWidget*> control);
	void paintBody(QRect clip);
	[[nodiscard]] base::EventFilterResult bodyEvent(not_null<QEvent*> e);
	void pointerMoved(not_null<QMouseEvent*> e);
	[[nodiscard]] base::EventFilterResult pointerPressed(
		not_null<QMouseEvent*> e);
	[[nodiscard]] base::EventFilterResult pointerReleased(
		not_null<QMouseEvent*> e);
	void pointerLeft();
	void cancelInput();
	void updateCursor();
	void syncInput();
	[[nodiscard]] int viewportHeight() const;
	[[nodiscard]] std::optional<int> documentHeight() const;
	[[nodiscard]] bool layerRounding() const;
	[[nodiscard]] bool stopped() const;

	const not_null<UserData*> _bot;
	const BotProfileWidget _widget;
	const not_null<Ui::RpWidget*> _body;
	const not_null<Ui::RpWidget*> _backing;
	const not_null<Ui::RpWidget*> _title;
	const not_null<Ui::FlatLabel*> _name;
	const not_null<Ui::FlatLabel*> _status;
	const not_null<Ui::VerticalLayout*> _warning;
	std::unique_ptr<Badge> _badge;
	base::unique_qptr<Ui::IconButton> _back;
	base::unique_qptr<Ui::IconButton> _close;
	base::unique_qptr<Ui::IconButton> _menuToggle;
	base::unique_qptr<Ui::RoundButton> _action;
	base::unique_qptr<Ui::PopupMenu> _menu;
	Fn<void()> _primed;
	std::unique_ptr<Tgw::Runtime> _runtime;
	base::weak_ptr<Tgw::RendererCore> _pressed;
	base::weak_ptr<Tgw::RendererCore> _entered;
	std::array<QImage, 4> _corners;
	std::optional<int> _restoreTop;
	int _chromeTop = 0;
	int _chromeBottom = 0;
	int _width = 0;
	int _scrollTop = 0;
	int _warningGeneration = 0;
	Action _actionKind = Action::None;
	const bool _wallet = false;
	bool _backEnabled = false;
	bool _geometryReady = false;
	bool _hovered = false;
	bool _handCursor = false;
	bool _startPending = false;
	bool _warningRequired = false;
	bool _warningPainted = false;

};

} // namespace Info::Profile

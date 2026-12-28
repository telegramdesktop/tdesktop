/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "window/section_widget.h"

namespace Settings {
class SidebarSearch;
} // namespace Settings

namespace Storage {
enum class SharedMediaType : signed char;
} // namespace Storage

namespace Ui {
namespace Controls {
struct SwipeHandlerArgs;
} // namespace Controls
class FadeShadow;
class PlainShadow;
class PopupMenu;
class IconButton;
class RoundRect;
struct StringWithNumbers;
} // namespace Ui

namespace Window {
enum class SlideDirection;
} // namespace Window

namespace Info {
namespace Profile {
class Widget;
} // namespace Profile

namespace Media {
class Widget;
} // namespace Media

class Key;
class Controller;
class Section;
class Memento;
class MoveMemento;
class ContentMemento;
class ContentWidget;
class TopBar;
class WideSettings;
struct MementoThreadLifetime;

enum class Wrap {
	Layer,
	Narrow,
	Side,
	Search,
	StoryAlbumEdit,
};

struct SelectedItem {
	explicit SelectedItem(GlobalMsgId globalId) : globalId(globalId) {
	}

	GlobalMsgId globalId;
	bool canDelete = false;
	bool canForward = false;
	bool canToggleStoryPin = false;
	bool canUnpinStory = false;
	bool storyInProfile = false;
};

struct SelectedStickerPacks {
	int count = 0;
	bool canShare = false;
	bool canRemove = false;
	bool sending = false;
};

struct SelectedItems {
	SelectedItems() = default;
	explicit SelectedItems(Storage::SharedMediaType type);

	Fn<Ui::StringWithNumbers(int)> title;
	std::vector<SelectedItem> list;
	std::optional<SelectedStickerPacks> stickerPacks;
};

enum class SelectionAction {
	Clear,
	Forward,
	Delete,
	Archive,
	ToggleStoryPin,
	ToggleStoryToProfile,
	ToggleStoryToArchive,
};

class WrapWidget final : public Window::SectionWidget {
public:
	WrapWidget(
		QWidget *parent,
		not_null<Window::SessionController*> window,
		Wrap wrap,
		not_null<Memento*> memento,
		WideSettings *sidebarFor = nullptr);

	[[nodiscard]] Key key() const;
	Dialogs::RowDescriptor activeChat() const override;
	[[nodiscard]] Wrap wrap() const {
		return _wrap.current();
	}
	[[nodiscard]] rpl::producer<Wrap> wrapValue() const;
	void setWrap(Wrap wrap);

	[[nodiscard]] rpl::producer<bool> contentTillBottomValue() const;
	[[nodiscard]] rpl::producer<> contentChanged() const;

	[[nodiscard]] not_null<Controller*> controller() {
		return _controller.get();
	}
	[[nodiscard]] ::Settings::SidebarSearch *sidebarSearch() const {
		return _sidebarSearch;
	}
	[[nodiscard]] const object_ptr<ContentWidget> &content() const {
		return _content;
	}

	bool hasTopBarShadow() const override;
	QPixmap grabForShowAnimation(
		const Window::SectionSlideParams &params) override;

	void forceContentRepaint();
	void refreshContent(not_null<ContentWidget*> expected);

	bool showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) override;
	bool showBackFromStackInternal(const Window::SectionShow &params);
	bool closeByBackButton();
	void removeFromStack(const std::vector<Section> &sections);
	std::shared_ptr<Window::SectionMemento> createMemento() override;
	[[nodiscard]] SendMenu::Details sendMenuDetails() const override;
	bool processChosenSticker(ChatHelpers::FileChosen &&chosen) override;

	rpl::producer<int> desiredHeightValue() const override;

	// Float player interface.
	bool floatPlayerHandleWheelEvent(QEvent *e) override;
	QRect floatPlayerAvailableRect() override;

	object_ptr<Ui::RpWidget> createTopBarSurrogate(QWidget *parent);

	[[nodiscard]] bool hasBackButton() const;
	[[nodiscard]] bool closeByOutsideClick() const;

	void updateGeometry(
		QRect newGeometry,
		bool expanding,
		bool contentTillBottom,
		int additionalScroll,
		int maxVisibleHeight);
	[[nodiscard]] int scrollBottomSkip() const;
	[[nodiscard]] int scrollTillBottom(int forHeight) const;
	[[nodiscard]] rpl::producer<int> scrollTillBottomChanges() const;
	[[nodiscard]] rpl::producer<bool> grabbingForExpanding() const;
	[[nodiscard]] const Ui::RoundRect *bottomSkipRounding() const;

	[[nodiscard]] rpl::producer<> removeRequests() const override {
		return _removeRequests.events();
	}

	[[nodiscard]] rpl::producer<SelectedItems> selectedListValue() const;

	void replaceSwipeHandler(Ui::Controls::SwipeHandlerArgs *incompleteArgs);

	~WrapWidget();

protected:
	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

	void doSetInnerFocus() override;
	void showFinishedHook() override;

	void showAnimatedHook(
		const Window::SectionSlideParams &params) override;

private:
	using SlideDirection = Window::SlideDirection;
	using SectionSlideParams = Window::SectionSlideParams;
	friend class WideSettings;
	struct StackItem {
		std::shared_ptr<ContentMemento> section;
	//	std::shared_ptr<ContentMemento> anotherTab;
	};

	void startInjectingActivePeerProfiles();
	void injectActiveProfile(Dialogs::Key key);
	void injectActivePeerProfile(not_null<PeerData*> peer);
	void injectActiveProfileMemento(
		std::shared_ptr<ContentMemento> memento);
	void checkBeforeClose(Fn<void()> close);
	void checkBeforeCloseByEscape(Fn<void()> close);
	void restoreHistoryStack(
		std::vector<std::shared_ptr<ContentMemento>> stack);
	bool hasStackHistory() const {
		return !_historyStack.empty();
	}
	void showNewContent(not_null<ContentMemento*> memento);
	void showNewContent(
		not_null<ContentMemento*> memento,
		const Window::SectionShow &params);
	void subscribeToThreadDestroyed();
	void subscribeToStackThreadsDestroyed();
	void removeThreadFromStack(not_null<Data::Thread*> thread);
	bool returnToFirstStackFrame(
		not_null<ContentMemento*> memento,
		const Window::SectionShow &params);
	void setupTop();
	void setupTopBarMenuToggle();
	void createTopBar();
	void setupShortcuts();

	[[nodiscard]] bool willHaveBackButton(
		const Window::SectionShow &params) const;

	QRect contentGeometry() const;
	rpl::producer<int> desiredHeightForContent() const;
	void finishShowContent();
	rpl::producer<bool> topShadowToggledValue() const;
	void updateContentGeometry();

	void showContent(object_ptr<ContentWidget> content);
	object_ptr<ContentWidget> createContent(
		not_null<ContentMemento*> memento,
		not_null<Controller*> controller);
	std::unique_ptr<Controller> createController(
		not_null<Window::SessionController*> window,
		not_null<ContentMemento*> memento);

	bool requireTopBarSearch() const;

	void addTopBarMenuButton();
	[[nodiscard]] bool topBarMenuHasActions() const;
	void addProfileCallsButton();
	void showTopBarMenu();

	WideSettings *const _sidebarFor;
	::Settings::SidebarSearch *_sidebarSearch = nullptr;
	QPointer<WrapWidget> _settingsSidebar;
	const bool _isSeparatedWindow = false;

	rpl::variable<Wrap> _wrap;
	// Declared before _content, so that it outlives it: the content widgets
	// hold the controller by a raw pointer and are destroyed first.
	std::unique_ptr<Controller> _controller;
	object_ptr<ContentWidget> _content = { nullptr };
	bool _mementoTaken = false;
	int _additionalScroll = 0;
	int _maxVisibleHeight = 0;
	bool _expanding = false;
	rpl::variable<bool> _grabbingForExpanding = false;
	rpl::variable<bool> _contentTillBottom = false;
	object_ptr<TopBar> _topBar = { nullptr };
	object_ptr<Ui::RpWidget> _topBarSurrogate = { nullptr };
	Ui::Animations::Simple _topBarOverrideAnimation;

	object_ptr<Ui::FadeShadow> _topShadow;
	object_ptr<Ui::FadeShadow> _bottomShadow;
	base::unique_qptr<Ui::IconButton> _topBarMenuToggle;
	base::unique_qptr<Ui::PopupMenu> _topBarMenu;

	std::vector<StackItem> _historyStack;
	rpl::event_stream<> _removeRequests;
	rpl::lifetime _threadDestroyedLifetime;
	std::vector<std::unique_ptr<MementoThreadLifetime>> _mementoThreadLifetimes;
	bool _shortcutsSetup = false;

	rpl::event_stream<rpl::producer<int>> _desiredHeights;
	rpl::event_stream<rpl::producer<bool>> _desiredShadowVisibilities;
	rpl::event_stream<rpl::producer<bool>> _desiredBottomShadowVisibilities;
	rpl::event_stream<rpl::producer<SelectedItems>> _selectedLists;
	rpl::event_stream<rpl::producer<int>> _scrollTillBottomChanges;
	rpl::event_stream<> _contentChanges;

};

} // namespace Info

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/global_menu_mac.h"

#include "base/platform/base_platform_info.h"
#include "base/invoke_queued.h"
#include "boxes/about_box.h"
#include "boxes/contacts_box.h"
#include "core/application.h"
#include "core/sandbox.h"
#include "core/update_checker.h"
#include "history/admin_log/history_admin_log_inner.h"
#include "history/view/history_view_list_widget.h"
#include "history/history_inner_widget.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "platform/mac/menu_action_mac.h"
#include "ui/controls/undo_shortcut.h"
#include "ui/layers/show.h"
#include "ui/widgets/fields/input_field.h"
#include "window/main_window.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QTextEdit>

#include <Cocoa/Cocoa.h>

namespace Platform {
namespace {

struct ComputedState {
	bool logoutEnabled = false;
	bool undoEnabled = false;
	bool redoEnabled = false;
	bool cutEnabled = false;
	bool copyEnabled = false;
	bool pasteEnabled = false;
	bool deleteEnabled = false;
	bool selectAllEnabled = false;
	bool contactsEnabled = false;
	bool addContactEnabled = false;
	bool newGroupEnabled = false;
	bool newChannelEnabled = false;
	bool showTelegramEnabled = false;
	Ui::MarkdownEnabledState markdown;

	friend inline bool operator==(
		const ComputedState &,
		const ComputedState &) = default;
};

class Manager final {
public:
	void create();
	void destroy();
	void requestUpdate();
	[[nodiscard]] auto markdownStateChanges() const
		-> rpl::producer<Ui::MarkdownEnabledState>;

private:
	void buildMenu();
	void buildAppleMenu(NSMenu *main);
	void checkForUpdates(not_null<Window::Controller*> window);
	void buildFileMenu(NSMenu *file);
	void buildEditMenu(NSMenu *edit);
	void buildWindowMenu(NSMenu *window);
	void retranslate();
	void ensureLanguageBound();
	void recomputeState();
	[[nodiscard]] bool clipboardHasText();
	[[nodiscard]] Window::Controller *resolveActiveWindow() const;

	template <typename Callback>
	void withActiveWindow(Callback callback) {
		const auto window = resolveActiveWindow();
		if (!window) {
			return;
		}
		if (window->widget()->isHidden()) {
			window->widget()->showFromTray();
		} else {
			window->activate();
		}
		callback(window);
	}

	NSMenu *_menuBar = nullptr;
	// Coalesces requestUpdate() bursts into one recomputeState() per Qt
	// event-loop turn. Posted events drain on every CFRunLoop
	// BeforeWaiting before the next NSEvent dispatches, so menu state
	// is fresh by the time Cmd+C reaches AppKit's performKeyEquivalent.
	std::unique_ptr<SingleQueuedInvokation> _scheduledUpdate;
	NSMenu *_file = nullptr;
	NSMenu *_edit = nullptr;
	NSMenu *_window = nullptr;
	NSMenuItem *_about = nullptr;
	NSMenuItem *_checkForUpdates = nullptr;
	NSMenuItem *_preferences = nullptr;
	NSMenuItem *_services = nullptr;
	NSMenuItem *_hide = nullptr;
	NSMenuItem *_hideOthers = nullptr;
	NSMenuItem *_showAll = nullptr;
	NSMenuItem *_quit = nullptr;
	NSMenuItem *_logout = nullptr;
	NSMenuItem *_undo = nullptr;
	NSMenuItem *_redo = nullptr;
	NSMenuItem *_cut = nullptr;
	NSMenuItem *_copy = nullptr;
	NSMenuItem *_paste = nullptr;
	NSMenuItem *_delete = nullptr;
	NSMenuItem *_selectAll = nullptr;
	NSMenuItem *_contacts = nullptr;
	NSMenuItem *_addContact = nullptr;
	NSMenuItem *_newGroup = nullptr;
	NSMenuItem *_newChannel = nullptr;
	NSMenuItem *_showTelegram = nullptr;
	NSMenuItem *_fullScreen = nullptr;
	NSMenuItem *_emoji = nullptr;
	NSMenuItem *_bold = nullptr;
	NSMenuItem *_italic = nullptr;
	NSMenuItem *_underline = nullptr;
	NSMenuItem *_strikeOut = nullptr;
	NSMenuItem *_blockquote = nullptr;
	NSMenuItem *_monospace = nullptr;
	NSMenuItem *_clearFormat = nullptr;

	NSPasteboard *_pasteboard = nullptr;
	int _pasteboardChangeCount = -1;
	bool _pasteboardHasText = false;

	std::optional<ComputedState> _lastState;

	rpl::event_stream<Ui::MarkdownEnabledState> _markdownChanges;
	rpl::lifetime _updateCheck;
	rpl::lifetime _lifetime;
	bool _languageBound = false;

};

[[nodiscard]] bool OverrideShortcut(
		Qt::Key key,
		Qt::KeyboardModifiers modifiers) {
	const auto event = NSApp.currentEvent;
	const auto focused = QGuiApplication::focusObject();
	if (!focused
		|| event.type != NSEventTypeKeyDown
		|| !(event.modifierFlags & NSEventModifierFlagCommand)) {
		return false;
	}
	auto request = QKeyEvent(QEvent::ShortcutOverride, key, modifiers);
	request.ignore();
	QCoreApplication::sendEvent(focused, &request);
	if (!request.isAccepted()) {
		return false;
	}
	[NSApp.keyWindow sendEvent:event];
	return true;
}

void SendKeySequence(
		Qt::Key key,
		Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
	const auto focused = QApplication::focusWidget();
	const auto copy = (key == Qt::Key_C)
		&& (modifiers == Qt::ControlModifier);
	const auto remove = (key == Qt::Key_Delete);
	if (qobject_cast<QLineEdit*>(focused)
		|| qobject_cast<QTextEdit*>(focused)
		|| qobject_cast<QLabel*>(focused)
		|| dynamic_cast<HistoryInner*>(focused)
		|| ((copy || remove)
			&& dynamic_cast<HistoryView::ListWidget*>(focused))
		|| (copy && dynamic_cast<AdminLog::InnerWidget*>(focused))) {
		QApplication::postEvent(
			focused,
			new QKeyEvent(QEvent::KeyPress, key, modifiers));
		QApplication::postEvent(
			focused,
			new QKeyEvent(QEvent::KeyRelease, key, modifiers));
	}
}

[[nodiscard]] QString BundleApplicationName() {
	const id name = [[NSBundle mainBundle]
		objectForInfoDictionaryKey:@"CFBundleName"];
	return [name isKindOfClass:[NSString class]]
		? QString::fromNSString(name)
		: u"Telegram"_q;
}

[[nodiscard]] NSMenu *AddSubmenu(NSMenu *menu, NSString *title) {
	const auto item = [menu addItemWithTitle:title
		action:nil
		keyEquivalent:@""];
	item.submenu = [[[NSMenu alloc] initWithTitle:title] autorelease];
	return item.submenu;
}

void SetMenuTitle(NSMenu *menu, const QString &title) {
	const auto parent = menu.supermenu;
	const auto index = [parent indexOfItemWithSubmenu:menu];
	const auto text = title.toNSString();
	[parent itemAtIndex:index].title = text;
	menu.title = text;
}

Window::Controller *Manager::resolveActiveWindow() const {
	if (!Core::IsAppLaunched()) {
		return nullptr;
	}
	const auto active = Core::App().activeWindow();
	return active ? active : Core::App().activePrimaryWindow();
}

bool Manager::clipboardHasText() {
	const auto current = static_cast<int>([_pasteboard changeCount]);
	if (_pasteboardChangeCount != current) {
		_pasteboardChangeCount = current;
		_pasteboardHasText = !QGuiApplication::clipboard()->text().isEmpty();
	}
	return _pasteboardHasText;
}

void Manager::retranslate() {
	const auto name = BundleApplicationName();
	SetMenuTitle(_file, tr::lng_mac_menu_file(tr::now));
	SetMenuTitle(_edit, tr::lng_mac_menu_edit(tr::now));
	SetMenuTitle(_window, tr::lng_mac_menu_window(tr::now));
	_about.title = tr::lng_mac_menu_about_telegram(
		tr::now,
		lt_telegram,
		name).toNSString();
	if (_checkForUpdates) {
		const auto text = tr::lng_settings_check_now(tr::now);
		_checkForUpdates.title = (text + QChar(0x2026)).toNSString();
	}
	_services.title = tr::lng_mac_menu_services(tr::now).toNSString();
	_services.submenu.title = _services.title;
	_hide.title = tr::lng_mac_menu_hide_telegram(
		tr::now,
		lt_telegram,
		name).toNSString();
	_hideOthers.title = tr::lng_mac_menu_hide_others(tr::now).toNSString();
	_showAll.title = tr::lng_mac_menu_show_all(tr::now).toNSString();
	_quit.title = tr::lng_mac_menu_quit_telegram(
		tr::now,
		lt_telegram,
		name).toNSString();
	_preferences.title = tr::lng_mac_menu_preferences(tr::now).toNSString();
	_logout.title = tr::lng_mac_menu_logout(tr::now).toNSString();
	_undo.title = tr::lng_mac_menu_undo(tr::now).toNSString();
	_redo.title = tr::lng_mac_menu_redo(tr::now).toNSString();
	_cut.title = tr::lng_mac_menu_cut(tr::now).toNSString();
	_copy.title = tr::lng_mac_menu_copy(tr::now).toNSString();
	_paste.title = tr::lng_mac_menu_paste(tr::now).toNSString();
	_delete.title = tr::lng_mac_menu_delete(tr::now).toNSString();
	_selectAll.title = tr::lng_mac_menu_select_all(tr::now).toNSString();
	_contacts.title = tr::lng_mac_menu_contacts(tr::now).toNSString();
	_addContact.title = tr::lng_mac_menu_add_contact(tr::now).toNSString();
	_newGroup.title = tr::lng_mac_menu_new_group(tr::now).toNSString();
	_newChannel.title = tr::lng_mac_menu_new_channel(tr::now).toNSString();
	_showTelegram.title = tr::lng_mac_menu_show(tr::now).toNSString();
	_fullScreen.title = tr::lng_mac_menu_fullscreen(tr::now).toNSString();
	_emoji.title = tr::lng_mac_menu_emoji_and_symbols(tr::now).toNSString();
	_bold.title = tr::lng_menu_formatting_bold(tr::now).toNSString();
	_italic.title = tr::lng_menu_formatting_italic(tr::now).toNSString();
	_underline.title = tr::lng_menu_formatting_underline(
		tr::now).toNSString();
	_strikeOut.title = tr::lng_menu_formatting_strike_out(
		tr::now).toNSString();
	_blockquote.title = tr::lng_menu_formatting_blockquote(
		tr::now).toNSString();
	_monospace.title = tr::lng_menu_formatting_monospace(
		tr::now).toNSString();
	_clearFormat.title = tr::lng_menu_formatting_clear(tr::now).toNSString();
}

void Manager::ensureLanguageBound() {
	if (_languageBound || !Core::IsAppLaunched()) {
		return;
	}
	_languageBound = true;
	retranslate();
	Lang::Updated() | rpl::on_next([this] { retranslate(); }, _lifetime);
}

void Manager::recomputeState() {
	const auto window = resolveActiveWindow();
	if (!window) {
		return;
	}
	const auto widget = window->widget();
	if (!widget->positionInited()) {
		return;
	}

	const auto focused = QApplication::focusWidget();
	auto canUndo = false;
	auto canRedo = false;
	auto canCut = false;
	auto canCopy = false;
	auto canPaste = false;
	auto canDelete = false;
	auto canSelectAll = false;
	const auto clipboardHasText = this->clipboardHasText();
	auto markdownState = Ui::MarkdownEnabledState();
	if (const auto edit = qobject_cast<QLineEdit*>(focused)) {
		canCut = canCopy = canDelete = edit->hasSelectedText();
		canSelectAll = !edit->text().isEmpty();
		canUndo = edit->isUndoAvailable();
		canRedo = edit->isRedoAvailable();
		canPaste = clipboardHasText;
	} else if (const auto edit = qobject_cast<QTextEdit*>(focused)) {
		canCut = canCopy = canDelete = edit->textCursor().hasSelection();
		canSelectAll = !edit->document()->isEmpty();
		canUndo = edit->document()->isUndoAvailable();
		canRedo = edit->document()->isRedoAvailable();
		canPaste = clipboardHasText;
		if (canCopy) {
			if (const auto inputField = dynamic_cast<Ui::InputField*>(
					focused->parentWidget())) {
				markdownState = inputField->markdownEnabledState();
			}
		}
	} else if (const auto label = qobject_cast<QLabel*>(focused)) {
		const auto flags = label->textInteractionFlags();
		const auto selectable = flags
			& (Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
		if (selectable) {
			canCopy = label->hasSelectedText();
			canSelectAll = !label->text().isEmpty();
		}
	} else if (const auto list = dynamic_cast<HistoryInner*>(focused)) {
		canCopy = list->canCopySelected();
		canDelete = list->canDeleteSelected();
	} else if (const auto list = dynamic_cast<HistoryView::ListWidget*>(
			focused)) {
		canCopy = list->canCopySelected();
		canDelete = list->canDeleteSelected();
	} else if (const auto list = dynamic_cast<AdminLog::InnerWidget*>(
			focused)) {
		canCopy = list->canCopySelected();
	}

	widget->updateIsActive();
	const auto controller = window->sessionController();
	const auto logged = (controller != nullptr);
	const auto active = logged && !window->locked();
	const auto support = logged && controller->session().supportMode();

	const auto next = ComputedState{
		.logoutEnabled = logged || Core::App().passcodeLocked(),
		.undoEnabled = canUndo || Ui::CanUndoToast(),
		.redoEnabled = canRedo,
		.cutEnabled = canCut,
		.copyEnabled = canCopy,
		.pasteEnabled = canPaste,
		.deleteEnabled = canDelete,
		.selectAllEnabled = canSelectAll,
		.contactsEnabled = active && !support,
		.addContactEnabled = active,
		.newGroupEnabled = active && !support,
		.newChannelEnabled = active && !support,
		.showTelegramEnabled = !widget->isActive(),
		.markdown = markdownState,
	};
	if (_lastState && *_lastState == next) {
		return;
	}
	_lastState = next;

	_markdownChanges.fire_copy(markdownState);

	SetMenuActionEnabled(_logout, next.logoutEnabled);
	SetMenuActionEnabled(_undo, next.undoEnabled);
	SetMenuActionEnabled(_redo, next.redoEnabled);
	SetMenuActionEnabled(_cut, next.cutEnabled);
	SetMenuActionEnabled(_copy, next.copyEnabled);
	SetMenuActionEnabled(_paste, next.pasteEnabled);
	SetMenuActionEnabled(_delete, next.deleteEnabled);
	SetMenuActionEnabled(_selectAll, next.selectAllEnabled);
	SetMenuActionEnabled(_contacts, next.contactsEnabled);
	SetMenuActionEnabled(_addContact, next.addContactEnabled);
	SetMenuActionEnabled(_newGroup, next.newGroupEnabled);
	SetMenuActionEnabled(_newChannel, next.newChannelEnabled);
	SetMenuActionEnabled(_showTelegram, next.showTelegramEnabled);

	const auto enabled = [&](const QString &tag) {
		return markdownState.enabledForTag(tag);
	};
	using Field = Ui::InputField;
	SetMenuActionEnabled(_bold, enabled(Field::kTagBold));
	SetMenuActionEnabled(_italic, enabled(Field::kTagItalic));
	SetMenuActionEnabled(_underline, enabled(Field::kTagUnderline));
	SetMenuActionEnabled(_strikeOut, enabled(Field::kTagStrikeOut));
	SetMenuActionEnabled(_blockquote, enabled(Field::kTagBlockquote));
	SetMenuActionEnabled(
		_monospace,
		enabled(Field::kTagPre) && enabled(Field::kTagCode));
	SetMenuActionEnabled(_clearFormat, !markdownState.disabled());
}

void Manager::checkForUpdates(not_null<Window::Controller*> window) {
	using Checker = Core::UpdateChecker;
	using Phase = Checker::Phase;
	auto checker = Checker();
	if (!checker.checkNow(Checker::Origin::Manual)) {
		window->showToast(tr::lng_settings_update_fail(tr::now));
		return;
	}
	const auto show = window->uiShow();
	if (checker.status().phase == Phase::Checking) {
		SetMenuActionEnabled(_checkForUpdates, false);
		show->showToast(tr::lng_settings_update_checking(tr::now));
	}
	_updateCheck = checker.statusValue(
	) | rpl::filter([](const Checker::Status &status) {
		return status.phase != Phase::Checking;
	}) | rpl::take(1) | rpl::on_next([=](const Checker::Status &status) {
		SetMenuActionEnabled(_checkForUpdates, true);
		const auto phase = status.phase;
		show->showToast((phase == Phase::Latest)
			? tr::lng_settings_latest_installed(tr::now)
			: (phase == Phase::Ready)
			? tr::lng_settings_update_ready(tr::now)
			: (phase == Phase::Loading || phase == Phase::Unpacking)
			? tr::lng_sr_message_downloading(tr::now)
			: tr::lng_settings_update_fail(tr::now));
	});
}

void Manager::buildAppleMenu(NSMenu *main) {
	_about = AddMenuAction(main, @"About Telegram", [this] {
		withActiveWindow([](not_null<Window::Controller*> window) {
			window->show(Box(AboutBox));
		});
	});
	if (!Core::UpdaterDisabled()) {
		const auto check = [this] {
			withActiveWindow([this](auto window) {
				checkForUpdates(window);
			});
		};
		_checkForUpdates = AddMenuAction(main, @"Check for Updates…", check);
	}
	[main addItem:[NSMenuItem separatorItem]];
	_preferences = AddMenuAction(main, @"Preferences...", [this] {
		if (OverrideShortcut(Qt::Key_Comma, Qt::ControlModifier)) {
			return;
		}
		withActiveWindow([](not_null<Window::Controller*> window) {
			window->showSettings();
		});
	}, @",");
	[main addItem:[NSMenuItem separatorItem]];
	_services = [main addItemWithTitle:@"Services"
		action:nil
		keyEquivalent:@""];
	if (const auto services = [[NSApp.servicesMenu retain] autorelease]) {
		const auto parent = services.supermenu;
		const auto index = [parent indexOfItemWithSubmenu:services];
		[parent itemAtIndex:index].submenu = nil;
		_services.submenu = services;
	} else {
		const auto menu = [[NSMenu alloc] initWithTitle:@"Services"];
		_services.submenu = [menu autorelease];
		NSApp.servicesMenu = _services.submenu;
	}
	[main addItem:[NSMenuItem separatorItem]];
	_hide = [main addItemWithTitle:@"Hide Telegram"
		action:@selector(hide:)
		keyEquivalent:@"h"];
	_hideOthers = [main addItemWithTitle:@"Hide Others"
		action:@selector(hideOtherApplications:)
		keyEquivalent:@"h"];
	_hideOthers.keyEquivalentModifierMask = NSEventModifierFlagCommand
		| NSEventModifierFlagOption;
	_showAll = [main addItemWithTitle:@"Show All"
		action:@selector(unhideAllApplications:)
		keyEquivalent:@""];
	[main addItem:[NSMenuItem separatorItem]];
	_quit = [main addItemWithTitle:@"Quit Telegram"
		action:@selector(terminate:)
		keyEquivalent:@"q"];
}

void Manager::buildFileMenu(NSMenu *file) {
	_logout = AddMenuAction(file, @"Log Out", [this] {
		withActiveWindow([](not_null<Window::Controller*> window) {
			window->showLogoutOptions();
		});
	});
}

void Manager::buildEditMenu(NSMenu *edit) {
	const auto add = [=](
			NSString *title,
			NSString *equivalent,
			Qt::Key key,
			SEL action = nullptr,
			bool shift = false) {
		const auto modifiers = Qt::ControlModifier
			| (shift ? Qt::ShiftModifier : Qt::NoModifier);
		const auto mask = NSEventModifierFlagCommand
			| (shift ? NSEventModifierFlagShift : 0);
		const auto invoke = [=] {
			if (OverrideShortcut(key, modifiers)
				|| (key == Qt::Key_Z && !shift && Ui::TryUndoToast())) {
				return;
			} else if (key == Qt::Key_Backspace) {
				SendKeySequence(Qt::Key_Delete);
			} else {
				SendKeySequence(key, modifiers);
			}
		};
		return AddMenuAction(edit, title, invoke, equivalent, mask, action);
	};
	_undo = add(@"Undo", @"z", Qt::Key_Z, @selector(undo:));
	_redo = add(@"Redo", @"z", Qt::Key_Z, @selector(redo:), true);
	[edit addItem:[NSMenuItem separatorItem]];
	_cut = add(@"Cut", @"x", Qt::Key_X, @selector(cut:));
	_copy = add(@"Copy", @"c", Qt::Key_C, @selector(copy:));
	_paste = add(@"Paste", @"v", Qt::Key_V, @selector(paste:));
	_delete = add(@"Delete", @"\b", Qt::Key_Backspace, @selector(delete:));
	[edit addItem:[NSMenuItem separatorItem]];
	_bold = add(@"Bold", @"b", Qt::Key_B);
	_italic = add(@"Italic", @"i", Qt::Key_I);
	_underline = add(@"Underline", @"u", Qt::Key_U);
	_strikeOut = add(@"Strikethrough", @"x", Qt::Key_X, nullptr, true);
	_blockquote = add(@"Quote", @".", Qt::Key_Period, nullptr, true);
	_monospace = add(@"Monospace", @"m", Qt::Key_M, nullptr, true);
	_clearFormat = add(@"Clear formatting", @"n", Qt::Key_N, nullptr, true);
	[edit addItem:[NSMenuItem separatorItem]];
	_selectAll = add(@"Select All", @"a", Qt::Key_A, @selector(selectAll:));
	if (!Platform::IsMac26_0OrGreater()) {
		[edit addItem:[NSMenuItem separatorItem]];
		_emoji = [edit addItemWithTitle:@"Emoji & Symbols"
			action:@selector(orderFrontCharacterPalette:)
			keyEquivalent:@" "];
		_emoji.keyEquivalentModifierMask = NSEventModifierFlagControl
			| NSEventModifierFlagCommand;
	}
}

void Manager::buildWindowMenu(NSMenu *window) {
	if (!Platform::IsMac26_0OrGreater()) {
		_fullScreen = [window addItemWithTitle:@"Toggle Full Screen"
			action:@selector(toggleFullScreen:)
			keyEquivalent:@"f"];
		_fullScreen.keyEquivalentModifierMask = NSEventModifierFlagControl
			| NSEventModifierFlagCommand;
		[window addItem:[NSMenuItem separatorItem]];
	}
	const auto add = [&](NSString *title, auto callback) {
		const auto invoke = [this, callback] {
			withActiveWindow([=](not_null<Window::Controller*> w) {
				const auto sc = w->sessionController();
				if (sc && !w->locked()) {
					callback(sc);
				}
			});
		};
		return AddMenuAction(window, title, invoke);
	};
	_contacts = add(@"Contacts", [](auto sc) {
		sc->show(PrepareContactsBox(sc));
	});
	_addContact = add(@"Add Contact", [](auto sc) { sc->showAddContact(); });
	[window addItem:[NSMenuItem separatorItem]];
	_newGroup = add(@"New Group", [](auto sc) { sc->showNewGroup(); });
	_newChannel = add(@"New Channel", [](auto sc) { sc->showNewChannel(); });
	[window addItem:[NSMenuItem separatorItem]];
	_showTelegram = AddMenuAction(window, @"Show Telegram", [this] {
		if (const auto w = resolveActiveWindow()) {
			w->widget()->showFromTray();
		}
	});
}

void Manager::buildMenu() {
	const auto name = BundleApplicationName();
	buildAppleMenu(AddSubmenu(_menuBar, name.toNSString()));
	_file = AddSubmenu(_menuBar, @"File");
	buildFileMenu(_file);
	_edit = AddSubmenu(_menuBar, @"Edit");
	buildEditMenu(_edit);
	_window = AddSubmenu(_menuBar, @"Window");
	buildWindowMenu(_window);
	NSApp.windowsMenu = _window;
	NSApp.mainMenu = _menuBar;
}

void Manager::create() {
	Expects(_menuBar == nullptr);

	_pasteboard = [NSPasteboard generalPasteboard];
	_menuBar = [[NSMenu alloc] initWithTitle:@""];

	buildMenu();

	_scheduledUpdate = std::make_unique<SingleQueuedInvokation>([this] {
		if (!_menuBar) {
			return;
		}
		recomputeState();
	});
}

void Manager::destroy() {
	_scheduledUpdate.reset();
	_updateCheck.destroy();
	_lifetime.destroy();
	NSApp.windowsMenu = nil;
	NSApp.servicesMenu = nil;
	if (NSApp.mainMenu == _menuBar) {
		NSApp.mainMenu = nil;
	}
	[_menuBar release];
	_menuBar = nullptr;
	_services = _hide = _hideOthers = _showAll = _quit = nullptr;
	_file = _edit = _window = nullptr;
	_languageBound = false;
	_checkForUpdates = nullptr;
	_about = _preferences = _logout = _undo = _redo = _cut = _copy
		= _paste = _delete = _selectAll = _contacts = _addContact
		= _newGroup = _newChannel = _showTelegram = _fullScreen
		= _emoji = _bold = _italic = _underline
		= _strikeOut = _blockquote = _monospace = _clearFormat
		= nullptr;
	_pasteboard = nullptr;
	_pasteboardChangeCount = -1;
	_pasteboardHasText = false;
	_lastState.reset();
}

void Manager::requestUpdate() {
	if (!_menuBar) {
		return;
	}
	ensureLanguageBound();
	_scheduledUpdate->call();
}

auto Manager::markdownStateChanges() const
-> rpl::producer<Ui::MarkdownEnabledState> {
	return _markdownChanges.events();
}

Manager GlobalMenu;

} // namespace

void CreateGlobalMenu() {
	GlobalMenu.create();
}

void DestroyGlobalMenu() {
	GlobalMenu.destroy();
}

void RequestUpdateGlobalMenu() {
	GlobalMenu.requestUpdate();
}

rpl::producer<Ui::MarkdownEnabledState> GlobalMenuMarkdownState() {
	return GlobalMenu.markdownStateChanges();
}

} // namespace Platform

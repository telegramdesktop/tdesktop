/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/linux/main_window_linux.h"

#include "platform/linux/specific_linux.h"
#include "history/admin_log/history_admin_log_inner.h"
#include "history/view/history_view_list_widget.h"
#include "history/history.h"
#include "history/history_widget.h"
#include "history/history_inner_widget.h"
#include "main/main_account.h" // Account::sessionChanges.
#include "main/main_session.h"
#include "mainwindow.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/sandbox.h"
#include "boxes/contacts_box.h"
#include "boxes/about_box.h"
#include "lang/lang_keys.h"
#include "storage/localstorage.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/linux/base_linux_xcb_utilities.h"
#include "base/event_filter.h"
#include "ui/platform/ui_platform_window_title.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/ui_utility.h"

#include <QtCore/QSize>
#include <QtCore/QMimeData>
#include <QtGui/QWindow>
#include <QtWidgets/QMenuBar>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QTextEdit>

namespace Platform {
namespace {

using WorkMode = Core::Settings::WorkMode;

void XCBSkipTaskbar(QWindow *window, bool skip) {
	using namespace base::Platform::XCB::Library;
	const base::Platform::XCB::Connection connection;
	if (!connection || xcb_connection_has_error(connection)) {
		return;
	}

	const auto root = base::Platform::XCB::GetRootWindow(connection);
	if (!root) {
		return;
	}

	const auto stateAtom = base::Platform::XCB::GetAtom(
		connection,
		"_NET_WM_STATE");

	if (!stateAtom) {
		return;
	}

	const auto skipTaskbarAtom = base::Platform::XCB::GetAtom(
		connection,
		"_NET_WM_STATE_SKIP_TASKBAR");

	if (!skipTaskbarAtom) {
		return;
	}

	xcb_client_message_event_t xev;
	xev.response_type = XCB_CLIENT_MESSAGE;
	xev.type = stateAtom;
	xev.sequence = 0;
	xev.window = window->winId();
	xev.format = 32;
	xev.data.data32[0] = skip ? 1 : 0;
	xev.data.data32[1] = skipTaskbarAtom;
	xev.data.data32[2] = 0;
	xev.data.data32[3] = 0;
	xev.data.data32[4] = 0;

	free(
		xcb_request_check(
			connection,
			xcb_send_event_checked(
				connection,
				false,
				root,
				XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT
					| XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
				reinterpret_cast<const char*>(&xev))));
}

void SkipTaskbar(QWindow *window, bool skip) {
	if (IsX11()) {
		XCBSkipTaskbar(window, skip);
		return;
	}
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

void ForceDisabled(QAction *action, bool disabled) {
	if (action->isEnabled()) {
		if (disabled) action->setDisabled(true);
	} else if (!disabled) {
		action->setDisabled(false);
	}
}

} // namespace

MainWindow::MainWindow(not_null<Window::Controller*> controller)
: Window::MainWindow(controller) {
}

void MainWindow::workmodeUpdated(Core::Settings::WorkMode mode) {
	if (!TrayIconSupported()) {
		return;
	}

	SkipTaskbar(windowHandle(), mode == WorkMode::TrayOnly);
}

void MainWindow::unreadCounterChangedHook() {
	updateUnityCounter();
}

void MainWindow::updateWindowIcon() {
	const auto session = sessionController()
		? &sessionController()->session()
		: nullptr;
	setWindowIcon(Window::CreateIcon(session));
}

void MainWindow::updateUnityCounter() {
	qApp->setBadgeNumber(Core::App().unreadBadge());
}

void MainWindow::createGlobalMenu() {
	const auto ensureWindowShown = [=] {
		if (isHidden()) {
			showFromTray();
		}
	};

	psMainMenu = new QMenuBar(this);
	psMainMenu->hide();

	auto file = psMainMenu->addMenu(tr::lng_mac_menu_file(tr::now));

	psLogout = file->addAction(
		tr::lng_mac_menu_logout(tr::now),
		this,
		[=] {
			ensureWindowShown();
			controller().showLogoutOptions();
		});

	auto quit = file->addAction(
		tr::lng_mac_menu_quit_telegram(tr::now, lt_telegram, u"Telegram"_q),
		QKeySequence::Quit,
		this,
		[=] { quitFromTray(); });

	quit->setMenuRole(QAction::QuitRole);
	quit->setShortcutContext(Qt::WidgetShortcut);

	auto edit = psMainMenu->addMenu(tr::lng_mac_menu_edit(tr::now));

	psUndo = edit->addAction(
		tr::lng_linux_menu_undo(tr::now),
		QKeySequence::Undo,
		[] { SendKeySequence(Qt::Key_Z, Qt::ControlModifier); });

	psUndo->setShortcutContext(Qt::WidgetShortcut);

	psRedo = edit->addAction(
		tr::lng_linux_menu_redo(tr::now),
		QKeySequence::Redo,
		[] {
			SendKeySequence(
				Qt::Key_Z,
				Qt::ControlModifier | Qt::ShiftModifier);
		});

	psRedo->setShortcutContext(Qt::WidgetShortcut);

	edit->addSeparator();

	psCut = edit->addAction(
		tr::lng_mac_menu_cut(tr::now),
		QKeySequence::Cut,
		[] { SendKeySequence(Qt::Key_X, Qt::ControlModifier); });

	psCut->setShortcutContext(Qt::WidgetShortcut);

	psCopy = edit->addAction(
		tr::lng_mac_menu_copy(tr::now),
		QKeySequence::Copy,
		[] { SendKeySequence(Qt::Key_C, Qt::ControlModifier); });

	psCopy->setShortcutContext(Qt::WidgetShortcut);

	psPaste = edit->addAction(
		tr::lng_mac_menu_paste(tr::now),
		QKeySequence::Paste,
		[] { SendKeySequence(Qt::Key_V, Qt::ControlModifier); });

	psPaste->setShortcutContext(Qt::WidgetShortcut);

	psDelete = edit->addAction(
		tr::lng_mac_menu_delete(tr::now),
		QKeySequence(Qt::ControlModifier | Qt::Key_Backspace),
		[] { SendKeySequence(Qt::Key_Delete); });

	psDelete->setShortcutContext(Qt::WidgetShortcut);

	edit->addSeparator();

	psBold = edit->addAction(
		tr::lng_menu_formatting_bold(tr::now),
		QKeySequence::Bold,
		[] { SendKeySequence(Qt::Key_B, Qt::ControlModifier); });

	psBold->setShortcutContext(Qt::WidgetShortcut);

	psItalic = edit->addAction(
		tr::lng_menu_formatting_italic(tr::now),
		QKeySequence::Italic,
		[] { SendKeySequence(Qt::Key_I, Qt::ControlModifier); });

	psItalic->setShortcutContext(Qt::WidgetShortcut);

	psUnderline = edit->addAction(
		tr::lng_menu_formatting_underline(tr::now),
		QKeySequence::Underline,
		[] { SendKeySequence(Qt::Key_U, Qt::ControlModifier); });

	psUnderline->setShortcutContext(Qt::WidgetShortcut);

	psStrikeOut = edit->addAction(
		tr::lng_menu_formatting_strike_out(tr::now),
		Ui::kStrikeOutSequence,
		[] {
			SendKeySequence(
				Qt::Key_X,
				Qt::ControlModifier | Qt::ShiftModifier);
		});

	psStrikeOut->setShortcutContext(Qt::WidgetShortcut);

	psBlockquote = edit->addAction(
		tr::lng_menu_formatting_blockquote(tr::now),
		Ui::kBlockquoteSequence,
		[] {
			SendKeySequence(
				Qt::Key_Period,
				Qt::ControlModifier | Qt::ShiftModifier);
		});

	psBlockquote->setShortcutContext(Qt::WidgetShortcut);

	psMonospace = edit->addAction(
		tr::lng_menu_formatting_monospace(tr::now),
		Ui::kMonospaceSequence,
		[] {
			SendKeySequence(
				Qt::Key_M,
				Qt::ControlModifier | Qt::ShiftModifier);
		});

	psMonospace->setShortcutContext(Qt::WidgetShortcut);

	psClearFormat = edit->addAction(
		tr::lng_menu_formatting_clear(tr::now),
		Ui::kClearFormatSequence,
		[] {
			SendKeySequence(
				Qt::Key_N,
				Qt::ControlModifier | Qt::ShiftModifier);
		});

	psClearFormat->setShortcutContext(Qt::WidgetShortcut);

	edit->addSeparator();

	psSelectAll = edit->addAction(
		tr::lng_mac_menu_select_all(tr::now),
		QKeySequence::SelectAll,
		[] { SendKeySequence(Qt::Key_A, Qt::ControlModifier); });

	psSelectAll->setShortcutContext(Qt::WidgetShortcut);

	edit->addSeparator();

	auto prefs = edit->addAction(
		tr::lng_mac_menu_preferences(tr::now),
		QKeySequence(Qt::ControlModifier | Qt::Key_Comma),
		this,
		[=] {
			ensureWindowShown();
			controller().showSettings();
		});

	prefs->setMenuRole(QAction::PreferencesRole);

	auto tools = psMainMenu->addMenu(tr::lng_linux_menu_tools(tr::now));

	psContacts = tools->addAction(
		tr::lng_mac_menu_contacts(tr::now),
		crl::guard(this, [=] {
			if (isHidden()) {
				showFromTray();
			}

			if (!sessionController()) {
				return;
			}

			sessionController()->show(
				PrepareContactsBox(sessionController()));
		}));

	psAddContact = tools->addAction(
		tr::lng_mac_menu_add_contact(tr::now),
		this,
		[=] {
			Expects(sessionController() != nullptr);
			ensureWindowShown();
			sessionController()->showAddContact();
		});

	tools->addSeparator();

	psNewGroup = tools->addAction(
		tr::lng_mac_menu_new_group(tr::now),
		this,
		[=] {
			Expects(sessionController() != nullptr);
			ensureWindowShown();
			sessionController()->showNewGroup();
		});

	psNewChannel = tools->addAction(
		tr::lng_mac_menu_new_channel(tr::now),
		this,
		[=] {
			Expects(sessionController() != nullptr);
			ensureWindowShown();
			sessionController()->showNewChannel();
		});

	auto help = psMainMenu->addMenu(tr::lng_linux_menu_help(tr::now));

	auto about = help->addAction(
		tr::lng_mac_menu_about_telegram(
			tr::now,
			lt_telegram,
			u"Telegram"_q),
		[=] {
			ensureWindowShown();
			controller().show(Box(AboutBox));
		});

	about->setMenuRole(QAction::AboutQtRole);

	updateGlobalMenu();
}

void MainWindow::updateGlobalMenuHook() {
	if (!positionInited()) {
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
	const auto mimeData = QGuiApplication::clipboard()->mimeData();
	const auto clipboardHasText = mimeData ? mimeData->hasText() : false;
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
	updateIsActive();
	const auto logged = (sessionController() != nullptr);
	const auto inactive = !logged || controller().locked();
	const auto support = logged
		&& sessionController()->session().supportMode();
	ForceDisabled(psLogout, !logged && !Core::App().passcodeLocked());
	ForceDisabled(psUndo, !canUndo);
	ForceDisabled(psRedo, !canRedo);
	ForceDisabled(psCut, !canCut);
	ForceDisabled(psCopy, !canCopy);
	ForceDisabled(psPaste, !canPaste);
	ForceDisabled(psDelete, !canDelete);
	ForceDisabled(psSelectAll, !canSelectAll);
	ForceDisabled(psContacts, inactive || support);
	ForceDisabled(psAddContact, inactive);
	ForceDisabled(psNewGroup, inactive || support);
	ForceDisabled(psNewChannel, inactive || support);

	const auto diabled = [=](const QString &tag) {
		return !markdownState.enabledForTag(tag);
	};
	using Field = Ui::InputField;
	ForceDisabled(psBold, diabled(Field::kTagBold));
	ForceDisabled(psItalic, diabled(Field::kTagItalic));
	ForceDisabled(psUnderline, diabled(Field::kTagUnderline));
	ForceDisabled(psStrikeOut, diabled(Field::kTagStrikeOut));
	ForceDisabled(psBlockquote, diabled(Field::kTagBlockquote));
	ForceDisabled(
		psMonospace,
		diabled(Field::kTagPre) || diabled(Field::kTagCode));
	ForceDisabled(psClearFormat, markdownState.disabled());
}

bool MainWindow::eventFilter(QObject *obj, QEvent *evt) {
	const auto t = evt->type();
	if (t == QEvent::FocusIn || t == QEvent::FocusOut) {
		if (qobject_cast<QLineEdit*>(obj)
			|| qobject_cast<QTextEdit*>(obj)
			|| dynamic_cast<HistoryInner*>(obj)
			|| dynamic_cast<HistoryView::ListWidget*>(obj)
			|| dynamic_cast<AdminLog::InnerWidget*>(obj)) {
			if (QApplication::focusWidget()) {
				updateGlobalMenu();
			}
		}
	} else if (obj == this && t == QEvent::Paint) {
		if (!_exposed) {
			_exposed = true;
			SkipTaskbar(
				windowHandle(),
				(Core::App().settings().workMode() == WorkMode::TrayOnly)
					&& TrayIconSupported());
		}
	} else if (obj == this && t == QEvent::Hide) {
		_exposed = false;
		if (IsX11() && isHidden()) {
			not_null(windowHandle())->destroy();
		}
	} else if (obj == this && t == QEvent::ThemeChange) {
		updateWindowIcon();
	}
	return Window::MainWindow::eventFilter(obj, evt);
}

MainWindow::~MainWindow() {
}

int32 ScreenNameChecksum(const QString &name) {
	return Window::DefaultScreenNameChecksum(name);
}

int32 ScreenNameChecksum(const QScreen *screen) {
	return ScreenNameChecksum(screen->name());
}

QString ScreenDisplayLabel(const QScreen *screen) {
	if (!screen) {
		return QString();
	}

	const auto model = (screen->manufacturer()
		+ ' '
		+ screen->model()).simplified();

	if (!model.isEmpty()) {
		if (!screen->name().isEmpty()) {
			return (model
				+ ' '
				+ QChar(8212)
				+ ' '
				+ screen->name()).simplified();
		}

		return model;
	}

	return screen->name();
}

} // namespace Platform

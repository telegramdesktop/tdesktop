/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"
#include "settings/settings_type.h"

namespace Window {
class Controller;
class SessionController;
} // namespace Window

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Settings {

class AbstractSection;

[[nodiscard]] Type MainId();
[[nodiscard]] object_ptr<AbstractSection> CreateSidebar(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<const rpl::variable<Type>*> selection);

void SetupLanguageButton(
	not_null<Window::Controller*> window,
	not_null<Ui::VerticalLayout*> container);
bool HasInterfaceScale();
void SetupInterfaceScale(
	not_null<Window::Controller*> window,
	not_null<Ui::VerticalLayout*> container,
	bool icon = true,
	bool sidebar = false);

void SetupValidatePhoneNumberSuggestion(
	not_null<Window::SessionController*> controller,
	not_null<Ui::VerticalLayout*> container,
	Fn<void(Type)> showOther,
	bool sidebar = false);
void SetupValidatePasswordSuggestion(
	not_null<Window::SessionController*> controller,
	not_null<Ui::VerticalLayout*> container,
	Fn<void(Type)> showOther,
	bool sidebar = false);

void OpenFaq(base::weak_ptr<Window::SessionController> weak);
void OpenFeatures(base::weak_ptr<Window::SessionController> weak);
void OpenAskQuestionConfirm(not_null<Window::SessionController*> window);

} // namespace Settings

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"

class UserData;

namespace Api {
struct AgentProvider;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class GenericBox;
class RippleButton;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Info::Profile {

struct AgentProviderRowColumns {
	int iconLeft = 0;
	int textLeft = 0;
	int textRight = 0;
};

[[nodiscard]] object_ptr<Ui::RippleButton> MakeAgentProviderRow(
	QWidget *parent,
	not_null<Main::Session*> session,
	const Api::AgentProvider &provider,
	AgentProviderRowColumns columns);

void AgentConnectBox(
	not_null<Ui::GenericBox*> box,
	not_null<Window::SessionController*> window,
	not_null<UserData*> bot);

} // namespace Info::Profile

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_authorizations.h"

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Settings {

struct SessionActions {
	rpl::producer<Api::Authorizations::List> updates;
	rpl::producer<uint64> errors;
	Fn<void(bool)> secretChats;
	Fn<void(bool)> calls;
	Fn<void(uint64)> terminate;
};

void AddSessionCover(
	not_null<Ui::GenericBox*> box,
	const Api::Authorizations::Entry &data);

void SessionInfoBox(
	not_null<Ui::GenericBox*> box,
	const Api::Authorizations::Entry &data,
	SessionActions actions);

} // namespace Settings

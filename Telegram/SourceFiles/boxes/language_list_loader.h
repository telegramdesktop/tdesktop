/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class LanguageList;

namespace Ui {
class VerticalLayout;
} // namespace Ui

void LoadLanguageList(
	not_null<Ui::VerticalLayout*> rows,
	rpl::producer<int> available,
	Fn<void(not_null<LanguageList*>)> ready);

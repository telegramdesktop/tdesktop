/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Main {
class Session;
} // namespace Main

namespace Ui {

class RpWidget;
class InputField;
struct GiftMarketFilterRow;

struct GiftMarketRecentArgs {
	not_null<Main::Session*> session;
	not_null<RpWidget*> row;
	not_null<InputField*> field;
	rpl::producer<std::vector<GiftMarketFilterRow>> collections;
	Fn<void(QString)> search;
	Fn<void(uint64)> collection;
};

void SetupGiftMarketRecent(GiftMarketRecentArgs &&args);

void RememberGiftMarketCollections(
	not_null<Main::Session*> session,
	const std::vector<uint64> &was,
	const std::vector<uint64> &now);

} // namespace Ui

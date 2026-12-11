/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/text/text_entity.h"

namespace Main {
class Session;
} // namespace Main

namespace Ui {

class GenericBox;

struct GiftMarketFilterRow {
	uint64 id = 0;
	QString name;
	TextWithEntities icon;
	int64 stars = 0;
	bool isNew = false;

	friend inline bool operator==(
		const GiftMarketFilterRow &,
		const GiftMarketFilterRow &) = default;
};

struct GiftMarketFilterArgs {
	not_null<Main::Session*> session;
	rpl::producer<QString> title;
	rpl::producer<std::vector<GiftMarketFilterRow>> rows;
	std::vector<uint64> chosen;
	int limit = 0;
	QString limitError;
	Fn<void(std::vector<uint64>)> apply;
};

void GiftMarketFilterBox(
	not_null<GenericBox*> box,
	GiftMarketFilterArgs &&args);

} // namespace Ui

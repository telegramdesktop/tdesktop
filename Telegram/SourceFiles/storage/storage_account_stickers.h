/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/storage_account.h"

namespace Storage {

struct Account::StickerSetsRead {
	FileKey &key;
	Data::StickersSetsOrder *order = nullptr;
	Data::StickersSetFlags flags = 0;
	Fn<void()> done;
	std::unique_ptr<details::FileReadDescriptor> file;
	Data::StickersSets pending;
	qint32 version = 0;
	qint32 remaining = 0;
};

} // namespace Storage

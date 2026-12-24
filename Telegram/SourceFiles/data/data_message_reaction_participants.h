/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "data/data_message_reactions.h"

namespace Data {

struct ReactionParticipants : base::has_weak_ptr {
	struct Entry {
		std::vector<not_null<PeerData*>> peers;
		crl::time updated = 0;
		int request = 0;
	};

	base::flat_map<ReactionId, Entry> entries;
	crl::time requested = 0;
	int lastRequest = 0;
};

} // namespace Data

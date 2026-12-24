/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "mtproto/mtproto_proxy_data.h"

#include <rpl/lifetime.h>

namespace MTP {

class Instance;

struct ProxyCheckResult {
	enum class State {
		NotTested,
		Unavailable,
		Available,
	};

	State state = State::NotTested;
	int ping = 0;
};

[[nodiscard]] rpl::lifetime StartProxyCheck(
	not_null<Instance*> mtproto,
	const ProxyData &proxy,
	bool tryIPv6,
	Fn<void(ProxyCheckResult)> done,
	crl::time timeout = 0);

} // namespace MTP

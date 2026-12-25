/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Platform {

class Integration {
public:
	virtual void init() {
	}

	void requestConnectionCheck();
	[[nodiscard]] rpl::producer<> connectionCheckRequests() const;

	virtual ~Integration();

	[[nodiscard]] static std::unique_ptr<Integration> Create();
	[[nodiscard]] static Integration &Instance();

private:
	rpl::event_stream<> _connectionCheckRequests;

};

} // namespace Platform

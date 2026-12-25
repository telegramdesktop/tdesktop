/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "platform/mac/touchbar/mac_touchbar_host.h"

#include <memory>

namespace Window {
class Controller;
} // namespace Window

namespace TouchBar::App {

class PickerHostState {
public:
	explicit PickerHostState(base::weak_ptr<Window::Controller> controller);
	~PickerHostState();

	[[nodiscard]] rpl::producer<ScrubberSnapshot> stickers() const;
	[[nodiscard]] rpl::producer<ScrubberSnapshot> emoji() const;
	[[nodiscard]] HostCommands pickerCommands();

private:
	struct Impl;
	std::shared_ptr<Impl> _impl;

};

} // namespace TouchBar::App

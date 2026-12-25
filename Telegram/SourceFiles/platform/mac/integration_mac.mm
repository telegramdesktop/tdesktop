/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/integration_mac.h"

#include "core/application.h"
#include "core/sandbox.h"
#include "platform/platform_integration.h"

#include <Network/Network.h>

namespace Platform {
namespace {

class MacIntegration final : public Integration {
public:
	void init() override;

private:
	rpl::lifetime _lifetime;

};

void MacIntegration::init() {
	if (@available(macOS 10.14, *)) {
		const auto monitor = nw_path_monitor_create();
		if (!monitor) {
			return;
		}
		__block auto initial = true;
		nw_path_monitor_set_update_handler(monitor, ^(nw_path_t) {
			if (base::take(initial) || !Core::IsAppLaunched()) {
				return;
			}
			Core::Sandbox::Instance().customEnterFromEventLoop([] {
				Core::App().platformIntegration().requestConnectionCheck();
			});
		});
		nw_path_monitor_set_queue(monitor, dispatch_get_main_queue());
		nw_path_monitor_start(monitor);
		_lifetime.add([=] {
			nw_path_monitor_cancel(monitor);
			nw_release(monitor);
		});
	}
}

} // namespace

std::unique_ptr<Integration> CreateIntegration() {
	return std::make_unique<MacIntegration>();
}

} // namespace Platform

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/launcher_mac.h"

#include "core/crash_reports.h"
#include "core/update_checker.h"
#include "base/base_file_utilities.h"
#include "base/platform/base_platform_file_utilities.h"
#include "base/platform/mac/base_utilities_mac.h"

#include <Cocoa/Cocoa.h>
#include <CoreFoundation/CFURL.h>
#include <sys/sysctl.h>

namespace Platform {

Launcher::Launcher(int argc, char *argv[])
: Core::Launcher(argc, argv) {
}

void Launcher::initHook() {
	base::RegisterBundledResources(u"Telegram.rcc"_q);
}

bool Launcher::launchUpdater(UpdaterLaunch action) {
	if (cExeName().isEmpty()) {
		return false;
	}
	// WHY: every install path ends here after the app has quit, so the kept
	// package is verified and unpacked only now, and a package that fails
	// brings the current version back instead of leaving the user without it.
	if (action == UpdaterLaunch::PerformUpdate
		&& Core::prepareReadyUpdate() != Core::ReadyUpdateInstall::Unpacked) {
		action = UpdaterLaunch::JustRelaunch;
	}
	@autoreleasepool {
	const auto args = [NSMutableArray array];
	const auto relaunch = (action == UpdaterLaunch::JustRelaunch);
#ifdef OS_MAC_STORE
	const auto target = Core::Cli::RestartTarget::Application;
#else
	const auto target = Core::Cli::RestartTarget::MacUpdater;
#endif
	for (const auto &argument : restartArguments(target, relaunch)) {
		[args addObject:Q2NSString(argument)];
	}

#ifdef OS_MAC_STORE
	// In AppStore version we don't have Updater.
	// We just relaunch our app.
	if (relaunch) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		NSDictionary *conf = @{
			NSWorkspaceLaunchConfigurationArguments: args,
		};
		[[NSWorkspace sharedWorkspace] launchApplicationAtURL:[NSURL fileURLWithPath:Q2NSString(cExeDir() + cExeName())] options:NSWorkspaceLaunchAsync | NSWorkspaceLaunchNewInstance configuration:conf error:0];
#pragma clang diagnostic pop
		return true;
	}
#endif // OS_MAC_STORE

	NSString *path = @"";
	@try {
		path = [[NSBundle mainBundle] bundlePath];
		if (!path) {
			LOG(("Could not get bundle path!!"));
			return false;
		}
		path = [path stringByAppendingString:@"/Contents/Frameworks/Updater"];
		base::Platform::RemoveQuarantine(QFile::decodeName([path fileSystemRepresentation]));

		[args addObject:@"-workpath"];
		[args addObject:Q2NSString(cWorkingDir())];
		[args addObject:@"-procid"];
		[args addObject:[NSString stringWithFormat:@"%d",
			[[NSProcessInfo processInfo] processIdentifier]]];

		DEBUG_LOG(("Application Info: executing %1").arg(NS2QString(path)));
		Logs::closeMain();
		CrashReports::Finish();
		if (![NSTask launchedTaskWithLaunchPath:path arguments:args]) {
			DEBUG_LOG(("Task not launched: %1").arg(NS2QString(path)));
			return false;
		}
	}
	@catch (NSException *exception) {
		LOG(("Exception caught while executing %1").arg(NS2QString(path)));
		return false;
	}
	@finally {
	}

	}
	return true;
}

} // namespace Platform

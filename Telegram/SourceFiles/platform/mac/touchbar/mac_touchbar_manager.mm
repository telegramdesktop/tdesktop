/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/mac_touchbar_manager.h"

#include "platform/mac/touchbar/mac_touchbar_audio.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "platform/mac/touchbar/mac_touchbar_main.h"

#import <AppKit/NSGroupTouchBarItem.h>

using namespace TouchBar::Main;

namespace {

const auto kMainItemIdentifier = @"touchbarMain";
const auto kAudioItemIdentifier = @"touchbarAudio";

} // namespace

@interface GroupTouchBarItem : NSGroupTouchBarItem
- (rpl::lifetime &)lifetime;
@end // @interface GroupTouchBarItem

@implementation GroupTouchBarItem {
	rpl::lifetime _lifetime;
}

- (rpl::lifetime &)lifetime {
	return _lifetime;
}

@end // GroupTouchBarItem

#pragma mark - RootTouchBar

@interface RootTouchBar()
@end // @interface RootTouchBar

@implementation RootTouchBar {
	GroupTouchBarItem *_mainItem;
	bool _mainAvailable;
	bool _markdownDisabled;
	bool _pickerAvailable;
	TouchBar::RootSnapshot::Mode _mode;
	uint64_t _generation;
	TouchBar::RootHost _host;

	rpl::event_stream<> _touchBarSwitches;
	rpl::lifetime _lifetime;
}

- (id)initWithHost:(TouchBar::RootHost)host {
	self = [super init];
	if (!self) {
		return self;
	}
	self.delegate = self;
	TouchBar::CustomEnterToCocoaEventLoop([=] {
		self.defaultItemIdentifiers = @[];
	});
	_host = std::move(host);
	_mode = TouchBar::RootSnapshot::Mode::Hidden;
	_generation = 0;

	rpl::duplicate(_host.root) | rpl::on_next([=](
			TouchBar::RootSnapshot snapshot) {
		TouchBar::CustomEnterToCocoaEventLoop([=] {
			const auto modeChanged = snapshot.mode != _mode;
			const auto generationChanged = snapshot.generation != _generation;
			_mode = snapshot.mode;
			_generation = snapshot.generation;
			_markdownDisabled = snapshot.markdownDisabled;
			_pickerAvailable = snapshot.pickerAvailable;
			_mainAvailable = snapshot.mode
				== TouchBar::RootSnapshot::Mode::Main;
			if (modeChanged || generationChanged) {
				_touchBarSwitches.fire({});
				if (_mainItem) {
					[_mainItem lifetime].destroy();
					if (_mainAvailable) {
						[self setupMainItem];
					}
				}
			}
			self.defaultItemIdentifiers = snapshot.mode
				== TouchBar::RootSnapshot::Mode::Hidden
				? @[]
				: snapshot.mode == TouchBar::RootSnapshot::Mode::Main
				? @[kMainItemIdentifier]
				: @[kAudioItemIdentifier];
			if (_mainItem && _mainAvailable) {
				[self updateMainItemIdentifiers];
			}
		});
	}, _lifetime);

	return self;
}

- (void)setupMainItem {
	auto *item = _mainItem;
	item.groupTouchBar
		= [[[TouchBarMain alloc]
			init:_host
			touchBarSwitches:_touchBarSwitches.events()] autorelease];
	[self updateMainItemIdentifiers];
}

- (void)updateMainItemIdentifiers {
	if (!_mainItem || !_mainItem.groupTouchBar) {
		return;
	}
	_mainItem.groupTouchBar.defaultItemIdentifiers = !_markdownDisabled
		? @[kPinnedPanelItemIdentifier, kPopoverInputItemIdentifier]
		: _pickerAvailable
		? @[kPinnedPanelItemIdentifier, kPopoverPickerItemIdentifier]
		: @[kPinnedPanelItemIdentifier];
}

- (void)dealloc {
	[_mainItem release];
	[super dealloc];
}

- (void)invalidate {
	_touchBarSwitches.fire({});
	if (_mainItem) {
		[_mainItem lifetime].destroy();
	}
	self.defaultItemIdentifiers = @[];
	_lifetime.destroy();
	_host = TouchBar::RootHost();
}

- (NSTouchBarItem*)touchBar:(NSTouchBar*)touchBar
		makeItemForIdentifier:(NSTouchBarItemIdentifier)itemId {
	if (!touchBar) {
		return nil;
	}
	const auto isEqual = [&](NSString *string) {
		return [itemId isEqualToString:string];
	};

	if (isEqual(kMainItemIdentifier) && _mainAvailable) {
		if (!_mainItem) {
			_mainItem = [[GroupTouchBarItem alloc] initWithIdentifier:itemId];
			[self setupMainItem];
		}
		return _mainItem;
	} else if (isEqual(kAudioItemIdentifier)) {
		auto *item = [[GroupTouchBarItem alloc] initWithIdentifier:itemId];
		auto *audioPlayer = [[[TouchBarAudioPlayer alloc]
			init:rpl::duplicate(_host.audioTrack)
			commands:_host.commands] autorelease];
		item.groupTouchBar = audioPlayer;
		const auto commands = _host.commands;
		[audioPlayer closeRequests] | rpl::on_next([=] {
			commands.playerStopAndClose();
		}, [item lifetime]);
		return [item autorelease];
	}

	return nil;
}

@end // @implementation RootTouchBar

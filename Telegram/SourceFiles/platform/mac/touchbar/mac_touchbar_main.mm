/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/mac_touchbar_main.h"

#include "platform/mac/touchbar/items/mac_formatter_item.h"
#include "platform/mac/touchbar/items/mac_pinned_chats_item.h"
#include "platform/mac/touchbar/items/mac_scrubber_item.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#import <AppKit/NSCustomTouchBarItem.h>

using namespace TouchBar::Main;

#pragma mark - TouchBarMain

@interface TouchBarMain() <NSTouchBarDelegate>
@end // @interface TouchBarMain

@implementation TouchBarMain {
	Window::Controller *_controller;
	rpl::producer<> _switches;
	rpl::lifetime _lifetime;
}

- (id)init:(not_null<Window::Controller*>)controller
		touchBarSwitches:(rpl::producer<>)touchBarSwitches {
	self = [super init];
	if (!self) {
		return self;
	}

	_controller = controller;
	_switches = std::move(touchBarSwitches);
	self.delegate = self;
	rpl::duplicate(_switches) | rpl::on_next([=] {
		self.delegate = nil;
		_controller = nullptr;
		self.defaultItemIdentifiers = @[];
	}, _lifetime);
	return self;
}

- (NSTouchBarItem*)touchBar:(NSTouchBar*)bar
		makeItemForIdentifier:(NSTouchBarItemIdentifier)identifier {
	if (!_controller || !_controller->sessionController()) {
		return nil;
	} else if ([identifier isEqual:kPinnedPanelItemIdentifier]) {
		auto *item = [[[NSCustomTouchBarItem alloc]
			initWithIdentifier:identifier] autorelease];
		item.view = [[[PinnedDialogsPanel alloc]
			init:(&_controller->sessionController()->session())
			destroyEvent:rpl::duplicate(_switches)] autorelease];
		return item;
	} else if ([identifier isEqual:kPopoverPickerItemIdentifier]) {
		return [[[StickerEmojiPopover alloc]
			init:_controller
			identifier:identifier
			destroyEvent:rpl::duplicate(_switches)] autorelease];
	} else if ([identifier isEqual:kPopoverInputItemIdentifier]) {
		return [[[TextFormatPopover alloc] init:identifier] autorelease];
	}
	return nil;
}

@end // @implementation TouchBarMain

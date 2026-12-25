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

#import <AppKit/NSCustomTouchBarItem.h>

using namespace TouchBar::Main;

#pragma mark - TouchBarMain

@interface TouchBarMain() <NSTouchBarDelegate>
@end // @interface TouchBarMain

@implementation TouchBarMain {
	TouchBar::RootHost _host;
	rpl::producer<> _switches;

	rpl::lifetime _lifetime;
}

- (id)init:(TouchBar::RootHost)host
		touchBarSwitches:(rpl::producer<>)touchBarSwitches {
	self = [super init];
	if (!self) {
		return self;
	}

	_host = std::move(host);
	_switches = std::move(touchBarSwitches);
	self.delegate = self;
	rpl::duplicate(_switches) | rpl::on_next([=] {
		self.delegate = nil;
		self.defaultItemIdentifiers = @[];
	}, _lifetime);
	return self;
}

- (NSTouchBarItem*)touchBar:(NSTouchBar*)bar
		makeItemForIdentifier:(NSTouchBarItemIdentifier)identifier {
	if ([identifier isEqual:kPinnedPanelItemIdentifier]) {
		auto *item = [[[NSCustomTouchBarItem alloc]
			initWithIdentifier:identifier] autorelease];
		item.view = [[[PinnedDialogsPanel alloc]
			init:rpl::duplicate(_host.pinned)
			commands:_host.commands
			destroyEvent:rpl::duplicate(_switches)] autorelease];
		return item;
	} else if ([identifier isEqual:kPopoverPickerItemIdentifier]) {
		return [[[StickerEmojiPopover alloc]
			init:_host
			identifier:identifier
			destroyEvent:rpl::duplicate(_switches)] autorelease];
	} else if ([identifier isEqual:kPopoverInputItemIdentifier]) {
		return [[[TextFormatPopover alloc]
			init:identifier
			applyFormat:_host.commands.applyFormat] autorelease];
	}
	return nil;
}

@end // @implementation TouchBarMain

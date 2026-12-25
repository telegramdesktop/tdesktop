/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_formatter_item.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "lang/lang_keys.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/style/style_core.h"

#include <array>

#import <AppKit/NSCustomTouchBarItem.h>
#import <AppKit/NSScrollView.h>
#import <AppKit/NSSegmentedControl.h>

namespace {

const auto kPopoverFormatter = @"popoverInputFormatter";

constexpr auto kFormatKinds = std::array{
	TouchBar::FormatKind::Bold,
	TouchBar::FormatKind::Italic,
	TouchBar::FormatKind::Underline,
	TouchBar::FormatKind::StrikeOut,
	TouchBar::FormatKind::Blockquote,
	TouchBar::FormatKind::Monospace,
	TouchBar::FormatKind::Clear,
	TouchBar::FormatKind::Link,
};

} // namespace

#pragma mark - TextFormatPopover

@implementation TextFormatPopover {
	Fn<void(TouchBar::FormatKind)> _applyFormat;
}

- (id)init:(NSTouchBarItemIdentifier)identifier
		applyFormat:(Fn<void(TouchBar::FormatKind)>)applyFormat {
	self = [super initWithIdentifier:identifier];
	if (!self) {
		return nil;
	}
	_applyFormat = applyFormat;

	self.collapsedRepresentationImage = [NSImage
		imageNamed:NSImageNameTouchBarTextItalicTemplate]; // autorelease];
	auto *secondaryTouchBar = [[[NSTouchBar alloc] init] autorelease];

	auto *popover = [[[NSCustomTouchBarItem alloc]
		initWithIdentifier:kPopoverFormatter] autorelease];
	{
		auto *scroll = [[[NSScrollView alloc] init] autorelease];
		auto *segment = [[[NSSegmentedControl alloc] init] autorelease];
		segment.segmentStyle = NSSegmentStyleRounded;
		segment.target = self;
		segment.action = @selector(segmentClicked:);

		static const auto strings = {
			tr::lng_menu_formatting_bold,
			tr::lng_menu_formatting_italic,
			tr::lng_menu_formatting_underline,
			tr::lng_menu_formatting_strike_out,
			tr::lng_menu_formatting_blockquote,
			tr::lng_menu_formatting_monospace,
			tr::lng_menu_formatting_clear,
			tr::lng_info_link_label,
		};
		segment.segmentCount = strings.size();
		auto width = 0;
		auto count = 0;
		for (const auto &s : strings) {
			const auto string = Platform::Q2NSString(s(tr::now));
			width += TouchBar::WidthFromString(string) * 1.4;
			[segment setLabel:string forSegment:count++];
		}
		segment.frame = NSMakeRect(0, 0, width, TouchBar::kCircleDiameter);
		[scroll setDocumentView:segment];
		popover.view = scroll;
	}

	secondaryTouchBar.templateItems = [NSSet setWithArray:@[popover]];
	secondaryTouchBar.defaultItemIdentifiers = @[kPopoverFormatter];

	self.popoverTouchBar = secondaryTouchBar;
	return self;
}

- (void)segmentClicked:(NSSegmentedControl*)sender {
	const auto index = int(sender.selectedSegment);
	sender.selectedSegment = -1;
	if (_applyFormat
		&& index >= 0
		&& index < int(kFormatKinds.size())) {
		_applyFormat(kFormatKinds[index]);
	}

	[self dismissPopover:nil];
}

@end // @implementation TextFormatPopover

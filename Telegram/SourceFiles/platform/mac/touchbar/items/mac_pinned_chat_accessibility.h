/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#import <AppKit/NSAccessibilityElement.h>

@protocol PinnedChatActions
- (BOOL)pressAccessiblePin:(NSAccessibilityElement*)element;
@end

@interface PinnedChatButton : NSAccessibilityElement
- (void)setUnreadCount:(int)count;
@end

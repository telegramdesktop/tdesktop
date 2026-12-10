/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#import <Foundation/NSObject.h>

@class NSImageView;

@interface TouchBarEmojiImages : NSObject
- (void)showByIndex:(int)index inView:(NSImageView*)view;
@end

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/emoji_config.h"

#import <Foundation/NSObject.h>

@class NSImageView;

@interface TouchBarEmojiImages : NSObject
- (void)show:(EmojiPtr)emoji inView:(NSImageView*)view;
@end

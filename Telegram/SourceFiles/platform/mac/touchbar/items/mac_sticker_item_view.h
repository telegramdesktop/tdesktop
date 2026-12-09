/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_types.h"

#import <AppKit/NSScrubberItemView.h>

class DocumentData;

@interface PickerImageItemView : NSScrubberImageItemView
@end

@interface PickerScrubberItemView : PickerImageItemView {
	@public
	DocumentId documentId;
}
- (void)setPlaying:(BOOL)playing;
- (void)showDocument:(DocumentData*)document cache:(NSCache*)cache;
@end // @interface PickerScrubberItemView

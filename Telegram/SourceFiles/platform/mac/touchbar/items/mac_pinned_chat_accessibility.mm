/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_pinned_chat_accessibility.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "lang/lang_keys.h"

@implementation PinnedChatButton

- (BOOL)accessibilityPerformPress {
	id<PinnedChatActions> parent = self.accessibilityParent;
	return [parent pressAccessiblePin:self];
}

- (void)setUnreadCount:(int)count {
	self.accessibilityValue = (count < 0)
		? nil
		: Platform::Q2NSString(count
			? tr::lng_sr_chat_unread(tr::now, lt_count, count)
			: tr::lng_sr_chat_column_unread(tr::now));
}

@end // @implementation PinnedChatButton

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#import <AppKit/AppKit.h>

namespace Platform {

NSMenuItem *AddMenuAction(
	NSMenu *menu,
	NSString *title,
	Fn<void()> callback,
	NSString *key = @"",
	NSEventModifierFlags modifiers = NSEventModifierFlagCommand,
	SEL responderAction = nullptr);

void SetMenuActionEnabled(NSMenuItem *item, bool enabled);

} // namespace Platform

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#import <Foundation/Foundation.h>
#include "platform/mac/touchbar/mac_touchbar_host.h"

@class NSButton;
@class NSCustomTouchBarItem;
@class NSImage;

namespace TouchBar {

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSButton *CreateTouchBarButton(
	NSImage *image,
	rpl::lifetime &lifetime,
	Fn<void()> callback,
	EnterAppLoop enterAppLoop);

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSButton *CreateTouchBarButton(
	const style::icon &icon,
	rpl::lifetime &lifetime,
	Fn<void()> callback,
	EnterAppLoop enterAppLoop);

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSButton *CreateTouchBarButtonWithTwoStates(
	NSImage *icon1,
	NSImage *icon2,
	rpl::lifetime &lifetime,
	Fn<void(bool)> callback,
	bool firstState,
	rpl::producer<bool> stateChanged,
	EnterAppLoop enterAppLoop);

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSButton *CreateTouchBarButtonWithTwoStates(
	const style::icon &icon1,
	const style::icon &icon2,
	rpl::lifetime &lifetime,
	Fn<void(bool)> callback,
	bool firstState,
	rpl::producer<bool> stateChanged,
	EnterAppLoop enterAppLoop);

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSCustomTouchBarItem *CreateTouchBarSlider(
	NSString *itemId,
	rpl::lifetime &lifetime,
	Fn<void(bool, double, double)> callback,
	rpl::producer<TrackSnapshot> stateChanged,
	EnterAppLoop enterAppLoop);

[[nodiscard]] API_AVAILABLE(macos(10.12.2))
NSCustomTouchBarItem *CreateTouchBarTrackPosition(
	NSString *itemId,
	rpl::producer<TrackSnapshot> stateChanged);

} // namespace TouchBar

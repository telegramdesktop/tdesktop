/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/menu_action_mac.h"

#include "core/sandbox.h"

@interface TelegramMenuAction : NSObject<NSMenuItemValidation> {
@public
	Fn<void()> callback;
	bool enabled;
}

- (void)invoke:(NSMenuItem *)sender;

@end

@implementation TelegramMenuAction

- (id)nativeTarget:(NSMenuItem *)item {
	const auto responder = NSApp.keyWindow.firstResponder;
	return (item.action != @selector(invoke:)
		&& [responder respondsToSelector:item.action])
		? responder
		: nil;
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	if (const id target = [self nativeTarget:item]) {
		return ![target respondsToSelector:@selector(validateMenuItem:)]
			|| [target validateMenuItem:item];
	}
	return enabled && (!item.menu.supermenu
		|| (!NSApp.modalWindow && !NSApp.keyWindow.sheetParent));
}

- (void)invoke:(NSMenuItem *)sender {
	if (const id target = [self nativeTarget:sender]) {
		[NSApp sendAction:sender.action to:target from:sender];
		return;
	}
	const auto action = callback;
	Core::Sandbox::Instance().customEnterFromEventLoop(action);
}

- (void)cut:(NSMenuItem *)item { [self invoke:item]; }
- (void)copy:(NSMenuItem *)item { [self invoke:item]; }
- (void)paste:(NSMenuItem *)item { [self invoke:item]; }
- (void)selectAll:(NSMenuItem *)item { [self invoke:item]; }
- (void)delete:(NSMenuItem *)item { [self invoke:item]; }
- (void)undo:(NSMenuItem *)item { [self invoke:item]; }
- (void)redo:(NSMenuItem *)item { [self invoke:item]; }

@end

namespace Platform {

NSMenuItem *AddMenuAction(
		NSMenu *menu,
		NSString *title,
		Fn<void()> callback,
		NSString *key,
		NSEventModifierFlags modifiers,
		SEL responderAction) {
	const auto target = [[TelegramMenuAction alloc] init];
	target->callback = std::move(callback);
	target->enabled = true;
	const auto item = [menu addItemWithTitle:title
		action:(responderAction ?: @selector(invoke:))
		keyEquivalent:key];
	item.representedObject = [target autorelease];
	item.target = target;
	item.keyEquivalentModifierMask = modifiers;
	return item;
}

void SetMenuActionEnabled(NSMenuItem *item, bool enabled) {
	const auto target = static_cast<TelegramMenuAction*>(
		item.representedObject);
	if (target->enabled != enabled) {
		target->enabled = enabled;
		item.enabled = enabled;
	}
}

} // namespace Platform

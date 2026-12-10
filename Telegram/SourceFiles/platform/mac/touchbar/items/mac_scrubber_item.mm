/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_scrubber_item.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "platform/mac/touchbar/items/mac_sticker_item_view.h"
#include "platform/mac/touchbar/items/mac_touchbar_emoji_images.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/emoji_config.h"
#include "ui/power_saving.h"

#include "styles/style_settings.h"
#include "styles/style_settings_premium.h"

#import <AppKit/NSCustomTouchBarItem.h>
#import <AppKit/NSGestureRecognizer.h>
#import <AppKit/NSImage.h>
#import <AppKit/NSImageView.h>
#import <AppKit/NSPressGestureRecognizer.h>
#import <AppKit/NSScrubber.h>
#import <AppKit/NSScrubberItemView.h>
#import <AppKit/NSScrubberLayout.h>
#import <AppKit/NSSegmentedControl.h>
#import <AppKit/NSTextField.h>

#include <QtWidgets/QApplication>

using TouchBar::kCircleDiameter;
using TouchBar::CreateNSImageFromStyleIcon;

namespace {

//https://developer.apple.com/design/human-interface-guidelines/macos/touch-bar/touch-bar-icons-and-images/
constexpr auto kSegmentIconSize = 25;
constexpr auto kSegmentSize = 92;

const auto kStickersScrubber = @"scrubberStickers";
const auto kEmojiScrubber = @"scrubberEmoji";

const auto kStickerItemIdentifier = @"stickerItem";
const auto kEmojiItemIdentifier = @"emojiItem";
const auto kPickerTitleItemIdentifier = @"pickerTitleItem";

enum ScrubberItemType {
	Emoji,
	Sticker,
	None,
};

inline bool IsSticker(ScrubberItemType type) {
	return type == ScrubberItemType::Sticker;
}

using Platform::Q2NSString;

} // namespace

#pragma mark - PickerCustomTouchBarItem

@interface PickerCustomTouchBarItem : NSCustomTouchBarItem
	<NSScrubberDelegate,
	NSScrubberDataSource,
	NSScrubberFlowLayoutDelegate>
- (void)invalidate;
- (rpl::producer<>)closeRequests;
- (rpl::lifetime &)lifetime;
@end // @interface PickerCustomTouchBarItem

@implementation PickerCustomTouchBarItem {
	ScrubberItemType _type;
	TouchBar::RootHost _host;
	TouchBar::ScrubberSnapshot _snapshot;
	bool _hasSnapshot;
	TouchBarEmojiImages *_emojiImages;
	NSCache *_thumbnails;
	NSMapTable<PickerScrubberItemView*, NSNumber*> *_stickerCells;
	NSRange _visibleStickers;
	bool _observingVisibility;
	uint64_t _lastPreviewedSticker;

	rpl::event_stream<> _closeRequests;
	rpl::lifetime _lifetime;
}

- (id)init:(ScrubberItemType)type
		host:(TouchBar::RootHost)host {
	self = [super initWithIdentifier:IsSticker(type)
		? kStickersScrubber
		: kEmojiScrubber];
	if (!self) {
		return self;
	}
	_type = type;
	_host = host;

	auto *scrubber = [[[NSScrubber alloc] initWithFrame:NSZeroRect]
		autorelease];
	auto *layout = [[[NSScrubberFlowLayout alloc] init] autorelease];
	layout.itemSpacing = 10;
	scrubber.scrubberLayout = layout;
	scrubber.mode = NSScrubberModeFree;
	scrubber.delegate = self;
	scrubber.dataSource = self;
	scrubber.floatsSelectionViews = true;
	scrubber.showsAdditionalContentIndicators = true;
	scrubber.itemAlignment = NSScrubberAlignmentCenter;

	[scrubber registerClass:[PickerScrubberItemView class]
		forItemIdentifier:kStickerItemIdentifier];
	[scrubber registerClass:[NSScrubberTextItemView class]
		forItemIdentifier:kPickerTitleItemIdentifier];
	[scrubber registerClass:[PickerImageItemView class]
		forItemIdentifier:kEmojiItemIdentifier];

	if (IsSticker(type)) {
		_thumbnails = [[NSCache alloc] init];
		_thumbnails.countLimit = 64;
		_stickerCells = [[NSMapTable weakToStrongObjectsMapTable] retain];
		[self addObserver:self
			forKeyPath:@"visible"
			options:0
			context:&_observingVisibility];
		_observingVisibility = true;
		PowerSaving::Changes() | rpl::on_next([=] {
			[self updatePlayback];
		}, _lifetime);
		auto *gesture = [[[NSPressGestureRecognizer alloc]
			initWithTarget:self
			action:@selector(gesturePreviewHandler:)] autorelease];
		gesture.allowedTouchTypes = NSTouchTypeMaskDirect;
		gesture.minimumPressDuration = QApplication::startDragTime() / 1000.;
		gesture.allowableMovement = 0;
		[scrubber addGestureRecognizer:gesture];
	} else {
		_emojiImages = [[TouchBarEmojiImages alloc] init];
		Ui::Emoji::Updated() | rpl::on_next([=] {
			[_emojiImages release];
			_emojiImages = [[TouchBarEmojiImages alloc] init];
			[scrubber reloadData];
		}, _lifetime);
	}
	_lastPreviewedSticker = 0;

	self.view = scrubber;

	auto snapshots = IsSticker(type)
		? _host.stickers
		: _host.emoji;
	std::move(snapshots) | rpl::on_next([=](
		TouchBar::ScrubberSnapshot snapshot) {
		if (_hasSnapshot && snapshot.revision == _snapshot.revision) {
			return;
		}
		_hasSnapshot = true;
		_snapshot = std::move(snapshot);
		[scrubber reloadData];
		[self updatePlayback];
	}, _lifetime);
	if (IsSticker(type) && _host.commands.refreshStickers) {
		_host.commands.refreshStickers();
	} else if (!IsSticker(type) && _host.commands.refreshEmoji) {
		_host.commands.refreshEmoji();
	}
	return self;
}

- (BOOL)hasError {
	return !_snapshot.error.isEmpty();
}

- (NSInteger)itemCount {
	return [self hasError] ? 1 : NSInteger(_snapshot.items.size());
}

- (TouchBar::ScrubberItem)itemAt:(NSInteger)index {
	if ([self hasError]) {
		auto item = TouchBar::ScrubberItem();
		item.kind = TouchBar::ScrubberKind::Title;
		item.title = _snapshot.error;
		return item;
	}
	if (index < 0 || index >= NSInteger(_snapshot.items.size())) {
		return TouchBar::ScrubberItem();
	}
	return _snapshot.items[index];
}

- (BOOL)playsAtIndex:(NSInteger)index {
	return self.visible
		&& NSLocationInRange(index, _visibleStickers)
		&& !On(PowerSaving::kStickersPanel);
}

- (BOOL)shouldPlayAtIndex:(NSInteger)index {
	if (![self playsAtIndex:index]) {
		return NO;
	}
	const auto item = [self itemAt:index];
	return item.kind == TouchBar::ScrubberKind::Sticker && item.animated;
}

- (void)updatePlayback {
	for (PickerScrubberItemView *cell in _stickerCells.keyEnumerator) {
		const auto index = [_stickerCells objectForKey:cell].integerValue;
		[cell setPlaying:[self shouldPlayAtIndex:index]];
	}
}

- (void)observeValueForKeyPath:(NSString*)path
		ofObject:(id)object
		change:(NSDictionary*)change
		context:(void*)context {
	if (context == &_observingVisibility) {
		[self updatePlayback];
	} else {
		[super observeValueForKeyPath:path
			ofObject:object
			change:change
			context:context];
	}
}

- (void)scrubber:(NSScrubber*)scrubber didChangeVisibleRange:(NSRange)range {
	_visibleStickers = range;
	[self updatePlayback];
}

- (void)stopPlayback {
	if (_observingVisibility) {
		[self removeObserver:self
			forKeyPath:@"visible"
			context:&_observingVisibility];
		_observingVisibility = false;
	}
	for (PickerScrubberItemView *cell in _stickerCells.keyEnumerator) {
		[cell setPlaying:NO];
	}
	[_stickerCells removeAllObjects];
}

- (void)invalidate {
	[self stopPlayback];
	NSScrubber *scrubber = (NSScrubber*)self.view;
	scrubber.delegate = nil;
	scrubber.dataSource = nil;
	for (NSGestureRecognizer *gesture in scrubber.gestureRecognizers) {
		gesture.target = nil;
	}
	_lifetime.destroy();
}

- (void)dealloc {
	[self stopPlayback];
	[_stickerCells release];
	[_emojiImages release];
	[_thumbnails release];
	[super dealloc];
}

- (void)sendPreview:(uint64_t)documentId {
	const auto commands = _host.commands;
	if (commands.enterAppLoop && commands.previewSticker) {
		commands.enterAppLoop([=] { commands.previewSticker(documentId); });
	}
}

- (void)gesturePreviewHandler:(NSPressGestureRecognizer*)gesture {
	if (gesture.state == NSGestureRecognizerStateChanged
		|| gesture.state == NSGestureRecognizerStateBegan) {
		auto *scrubber = self.view;
		const auto point = [gesture locationInView:scrubber.superview];
		auto *hit = [scrubber hitTest:point];
		while (hit && hit != scrubber
				&& ![hit isKindOfClass:[PickerScrubberItemView class]]) {
			hit = hit.superview;
		}
		const auto id = (hit && hit != scrubber)
			? ((PickerScrubberItemView*)hit)->documentId
			: uint64_t();
		if (id == _lastPreviewedSticker) {
			return;
		}
		_lastPreviewedSticker = id;
		[self sendPreview:id];
	} else if (gesture.state == NSGestureRecognizerStateEnded
		|| gesture.state == NSGestureRecognizerStateCancelled
		|| gesture.state == NSGestureRecognizerStateFailed) {
		_lastPreviewedSticker = 0;
		[self sendPreview:0];
	}
}

- (void)encodeWithCoder:(nonnull NSCoder*)aCoder {
	// Has not been implemented.
}

#pragma mark - NSScrubberDelegate

- (NSInteger)numberOfItemsForScrubber:(NSScrubber*)scrubber {
	return [self itemCount];
}

- (NSScrubberItemView*)scrubber:(NSScrubber*)scrubber
		viewForItemAtIndex:(NSInteger)index {
	const auto item = [self itemAt:index];
	if (item.kind == TouchBar::ScrubberKind::Sticker) {
		PickerScrubberItemView *itemView = [scrubber
			makeItemWithIdentifier:kStickerItemIdentifier
			owner:self];
		[itemView showDocumentId:item.documentId
			commands:_host.commands
			cache:_thumbnails];
		[_stickerCells setObject:@(index) forKey:itemView];
		[itemView setPlaying:[self shouldPlayAtIndex:index]];
		return itemView;
	} else if (item.kind == TouchBar::ScrubberKind::Emoji) {
		NSScrubberImageItemView *itemView = [scrubber
			makeItemWithIdentifier:kEmojiItemIdentifier
			owner:self];
		[_emojiImages showByIndex:item.emojiIndex inView:itemView.imageView];
		return itemView;
	} else {
		NSScrubberTextItemView *itemView = [scrubber
			makeItemWithIdentifier:kPickerTitleItemIdentifier
			owner:self];
		itemView.textField.stringValue = Q2NSString(item.title);
		return itemView;
	}
}

- (NSSize)scrubber:(NSScrubber*)scrubber
		layout:(NSScrubberFlowLayout*)layout
		sizeForItemAtIndex:(NSInteger)index {
	const auto t = [self itemAt:index].title;
	const auto w = t.isEmpty() ? 0 : TouchBar::WidthFromString(Q2NSString(t));
	return NSMakeSize(kCircleDiameter + w, kCircleDiameter);
}

- (void)scrubber:(NSScrubber*)scrubber
		didSelectItemAtIndex:(NSInteger)index {
	scrubber.selectedIndex = -1;
	if ([self hasError]
		|| index < 0
		|| index >= NSInteger(_snapshot.items.size())) {
		return;
	}
	const auto item = [self itemAt:index];
	if (item.kind == TouchBar::ScrubberKind::Title) {
		return;
	}
	const auto commands = _host.commands;
	if (!commands.enterAppLoop) {
		return;
	}
	commands.enterAppLoop([=] {
		auto ok = false;
		if (item.kind == TouchBar::ScrubberKind::Sticker) {
			ok = commands.sendSticker
				&& commands.sendSticker(item.documentId);
		} else if (item.kind == TouchBar::ScrubberKind::Emoji) {
			ok = commands.insertEmoji
				&& commands.insertEmoji(item.emojiIndex);
		}
		if (ok) {
			_closeRequests.fire({});
		}
	});
}

- (rpl::producer<>)closeRequests {
	return _closeRequests.events();
}

- (rpl::lifetime &)lifetime {
	return _lifetime;
}

@end // @implementation PickerCustomTouchBarItem

#pragma mark - StickerEmojiPopover

@implementation StickerEmojiPopover {
	TouchBar::RootHost _host;

	rpl::event_stream<> _invalidations;
	rpl::lifetime _lifetime;
}

- (id)init:(TouchBar::RootHost)host
		identifier:(NSTouchBarItemIdentifier)identifier
		destroyEvent:(rpl::producer<>)destroyEvent {
	self = [super initWithIdentifier:identifier];
	if (!self) {
		return nil;
	}
	_host = host;

	auto *segment = [[[NSSegmentedControl alloc] init] autorelease];
	const auto size = kSegmentIconSize;
	segment.segmentStyle = NSSegmentStyleSeparated;
	segment.segmentCount = 2;
	[segment
		setImage:CreateNSImageFromStyleIcon(st::settingsIconStickers, size)
		forSegment:0];
	[segment
		setImage:CreateNSImageFromStyleIcon(st::settingsIconEmoji, size)
		forSegment:1];
	[segment setWidth:kSegmentSize forSegment:0];
	[segment setWidth:kSegmentSize forSegment:1];
	segment.target = self;
	segment.action = @selector(segmentClicked:);
	segment.trackingMode = NSSegmentSwitchTrackingMomentary;
	self.visibilityPriority = NSTouchBarItemPriorityHigh;
	self.collapsedRepresentation = segment;

	self.popoverTouchBar = [[[NSTouchBar alloc] init] autorelease];
	self.popoverTouchBar.delegate = self;
	std::move(destroyEvent) | rpl::on_next([=] {
		[self invalidate];
	}, _lifetime);
	rpl::duplicate(_host.root) | rpl::skip(1) | rpl::on_next([=](
			TouchBar::RootSnapshot snapshot) {
		if (!snapshot.pickerAvailable) {
			[self invalidate];
		}
	}, _lifetime);
	return self;
}

- (void)invalidate {
	[(NSSegmentedControl*)self.collapsedRepresentation setTarget:nil];
	self.popoverTouchBar.delegate = nil;
	_invalidations.fire({});
	_lifetime.destroy();
	[self dismissPopover:nil];
}

- (NSTouchBarItem*)touchBar:(NSTouchBar*)touchBar
		makeItemForIdentifier:(NSTouchBarItemIdentifier)identifier {
	if (!touchBar) {
		return nil;
	}
	const auto isEqual = [&](NSString *string) {
		return [identifier isEqualToString:string];
	};

	if (isEqual(kStickersScrubber)) {
		auto *item = [[[PickerCustomTouchBarItem alloc]
			init:(ScrubberItemType::Sticker)
			host:_host] autorelease];
		auto &lifetime = [item lifetime];
		_invalidations.events() | rpl::on_next([=] {
			[item invalidate];
		}, lifetime);
		[item closeRequests] | rpl::on_next([=] {
			[self dismissPopover:nil];
		}, lifetime);
		return item;
	} else if (isEqual(kEmojiScrubber)) {
		auto *item = [[[PickerCustomTouchBarItem alloc]
			init:(ScrubberItemType::Emoji)
			host:_host] autorelease];
		auto &lifetime = [item lifetime];
		_invalidations.events() | rpl::on_next([=] {
			[item invalidate];
		}, lifetime);
		[item closeRequests] | rpl::on_next([=] {
			[self dismissPopover:nil];
		}, lifetime);
		return item;
	}
	return nil;
}

- (void)segmentClicked:(NSSegmentedControl*)sender {
	if (sender.selectedSegment) {
		if (_host.commands.refreshEmoji) {
			_host.commands.refreshEmoji();
		}
	} else if (_host.commands.refreshStickers) {
		_host.commands.refreshStickers();
	}
	self.popoverTouchBar.defaultItemIdentifiers = @[];
	const auto identifier = sender.selectedSegment
		? kEmojiScrubber
		: kStickersScrubber;

	self.popoverTouchBar.defaultItemIdentifiers = @[identifier];
	auto *item = (NSCustomTouchBarItem*)[self.popoverTouchBar
		itemForIdentifier:identifier];
	[(NSScrubber*)item.view reloadData];
	[self showPopover:nil];
}

@end // @implementation StickerEmojiPopover

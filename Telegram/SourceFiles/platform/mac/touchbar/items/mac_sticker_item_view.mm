/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_sticker_item_view.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/style/style_core.h"

#import <QuartzCore/CALayer.h>

using Platform::Q2NSImage;

@implementation PickerImageItemView

- (void)layout {
	[super layout];
	self.imageView.frame = self.bounds;
}

@end // @implementation PickerImageItemView

@implementation PickerScrubberItemView {
	TouchBar::HostCommands _commands;
	CALayer *_frames;
	bool _playbackRequested;
	bool _playing;
	rpl::lifetime _waiting;
	rpl::lifetime _loading;
}

- (void)showDocumentId:(uint64_t)stickerId
		commands:(TouchBar::HostCommands)commands
		cache:(NSCache*)cache {
	if (documentId != stickerId) {
		[self setPlaying:NO];
	}
	_commands = commands;
	_loading.destroy();
	documentId = stickerId;
	auto *key = @(documentId);
	self.imageView.image = [cache objectForKey:key];
	if (self.imageView.image) {
		return;
	}
	if (!_commands.stickerThumbnail) {
		return;
	}
	[cache retain];
	_loading.add([=] { [cache release]; });
	_commands.stickerThumbnail(documentId) | rpl::filter(
		[](const QImage &image) {
			return !image.isNull();
		}) | rpl::take(1) | rpl::on_next([=](const QImage &image) {
		auto *thumbnail = Q2NSImage(image);
		self.imageView.image = thumbnail;
		if (thumbnail) {
			[cache setObject:thumbnail forKey:@(stickerId)];
		}
	}, _loading);
}

- (void)setPlaying:(BOOL)playing {
	_playbackRequested = playing;
	[self updatePlayer];
}

- (void)viewDidMoveToSuperview {
	[super viewDidMoveToSuperview];
	[self updatePlayer];
}

- (void)updatePlayer {
	if (!_playbackRequested || !self.superview) {
		[self stopPlayer];
		return;
	}
	if (_playing || !documentId || !_commands.stickerFrames) {
		return;
	}
	_playing = true;
	_commands.stickerFrames(documentId) | rpl::on_next(
		[=](const QImage &image) {
			[self presentFrame:image];
		}, _waiting);
}

- (void)stopPlayer {
	if (!_playing) {
		return;
	}
	_playing = false;
	_waiting.destroy();
	if (_commands.stopStickerFrames) {
		_commands.stopStickerFrames(documentId);
	}
	[_frames removeFromSuperlayer];
	[_frames release];
	_frames = nil;
	self.imageView.hidden = NO;
}

- (void)presentFrame:(const QImage&)image {
	if (image.isNull()) {
		return;
	}
	if (const auto cgImage = image.toCGImage()) {
		if (!_frames) {
			self.wantsLayer = YES;
			_frames = [[CALayer alloc] init];
			_frames.actions = @{
				@"contents": [NSNull null],
				@"bounds": [NSNull null],
				@"position": [NSNull null],
			};
			_frames.contentsScale = style::DevicePixelRatio();
			_frames.contentsGravity = kCAGravityResizeAspect;
			_frames.frame = self.bounds;
			_frames.autoresizingMask = kCALayerWidthSizable
				| kCALayerHeightSizable;
			[self.layer addSublayer:_frames];
			self.imageView.hidden = YES;
		}
		_frames.contents = (id)cgImage;
		CGImageRelease(cgImage);
	}
}

- (void)dealloc {
	[self stopPlayer];
	[_frames release];
	[super dealloc];
}

@end // @implementation PickerScrubberItemView

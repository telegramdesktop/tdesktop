/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_sticker_item_view.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "chat_helpers/stickers_lottie.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "history/view/media/history_view_sticker_player.h"
#include "main/main_session.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/image/image.h"

#import <QuartzCore/CALayer.h>

using Platform::Q2NSImage;
using TouchBar::kCircleDiameter;

@implementation PickerImageItemView

- (void)layout {
	[super layout];
	self.imageView.frame = self.bounds;
}

@end // @implementation PickerImageItemView

@implementation PickerScrubberItemView {
	DocumentData *_document;
	std::shared_ptr<Data::DocumentMedia> _media;
	std::unique_ptr<HistoryView::StickerPlayer> _player;
	CALayer *_frames;
	bool _playbackRequested;
	QSize _size;
	rpl::lifetime _waiting;
	rpl::lifetime _loading;
}

- (void)showDocument:(DocumentData*)document cache:(NSCache*)cache {
	if (_document != document) {
		[self setPlaying:NO];
		_document = document;
	}
	_loading.destroy();
	documentId = document->id;
	auto *key = @(documentId);
	self.imageView.image = [cache objectForKey:key];
	if (self.imageView.image) {
		return;
	}
	const auto media = document->createMediaView();
	const auto apply = [=](Image *image) {
		if (!image) {
			return false;
		}
		const auto size = image->size().scaled(
			kCircleDiameter,
			kCircleDiameter,
			Qt::KeepAspectRatio);
		const auto pixmap = image->pixSingle(
			size,
			{ .outer = { kCircleDiameter, kCircleDiameter } });
		auto *thumbnail = Q2NSImage(pixmap.toImage());
		self.imageView.image = thumbnail;
		if (thumbnail) {
			[cache setObject:thumbnail forKey:@(document->id)];
		}
		return true;
	};
	if (!apply(media->getStickerSmallNow())) {
		[cache retain];
		_loading.add([=] { [cache release]; });
		document->session().downloaderTaskFinished() | rpl::on_next([=] {
			if (apply(media->getStickerSmall())) {
				_loading.destroy();
			}
		}, _loading);
	}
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
		if (!_media) {
			return;
		}
		_waiting.destroy();
		_player.reset();
		_media.reset();
		[_frames removeFromSuperlayer];
		[_frames release];
		_frames = nil;
		self.imageView.hidden = NO;
		return;
	}
	const auto sticker = _document->sticker();
	if (_media || !sticker || !sticker->isAnimated()) {
		return;
	}
	_media = _document->createMediaView();
	_media->automaticLoad(_document->stickerSetOrigin(), nullptr);
	rpl::single(rpl::empty) | rpl::then(
		_document->session().downloaderTaskFinished()
	) | rpl::filter([=] {
		return _media->loaded();
	}) | rpl::take(1) | rpl::on_next([=] {
		[self startPlayer];
	}, _waiting);
}

- (void)startPlayer {
	const auto box = QSize(kCircleDiameter, kCircleDiameter);
	_size = ChatHelpers::ComputeStickerSize(_document, box);
	if (_size.isEmpty()) {
		return;
	}
	if (_document->sticker()->isWebm()) {
		_player = std::make_unique<HistoryView::WebmPlayer>(
			_document->location(),
			_media->bytes(),
			_size);
	} else {
		_player = std::make_unique<HistoryView::LottiePlayer>(
			std::make_unique<Lottie::SinglePlayer>(
				Lottie::ReadContent(_media->bytes(), _document->filepath()),
				Lottie::FrameRequest{ _size * style::DevicePixelRatio() }));
	}
	_player->setRepaintCallback([=] { [self presentFrame]; });
	[self presentFrame];
}

- (void)presentFrame {
	if (!_player->ready()) {
		return;
	}
	const auto frame = _player->frame(
		_size,
		Qt::transparent,
		false,
		crl::now(),
		false);
	if (const auto image = frame.image.toCGImage()) {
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
		_frames.contents = (id)image;
		CGImageRelease(image);
	}
	_player->markFrameShown();
}

- (void)dealloc {
	[_frames release];
	[super dealloc];
}

@end // @implementation PickerScrubberItemView

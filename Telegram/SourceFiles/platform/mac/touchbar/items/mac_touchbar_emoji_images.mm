/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_touchbar_emoji_images.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "base/weak_ptr.h"
#include "ui/style/style_core.h"
#include "ui/emoji_config.h"

#include <crl/crl_async.h>

#import <AppKit/NSImageView.h>

namespace {

constexpr auto kIconSize = 36;

struct Sprite {
	int index = -1;
	QImage image;
};

struct Batch {
	Fn<QImage()> load;
	std::map<int, QRect> glyphs;
};

} // namespace

@implementation TouchBarEmojiImages {
	NSCache *_images;
	NSMapTable<NSImageView*, NSNumber*> *_pending;
	std::shared_ptr<Sprite> _sprite;
	base::has_weak_ptr _guard;
	bool _scheduled;
}

- (id)init {
	self = [super init];
	if (self) {
		_images = [[NSCache alloc] init];
		_images.countLimit = 96;
		_pending = [[NSMapTable weakToStrongObjectsMapTable] retain];
		_sprite = std::make_shared<Sprite>();
	}
	return self;
}

- (void)dealloc {
	[_images release];
	[_pending release];
	[super dealloc];
}

- (void)showByIndex:(int)index inView:(NSImageView*)view {
	if (index < 0 || index >= Ui::Emoji::internal::FullCount()) {
		return;
	}
	auto *key = @(index);
	view.image = [_images objectForKey:key];
	if (view.image) {
		[_pending removeObjectForKey:view];
	} else {
		[_pending setObject:key forKey:view];
		[self schedule];
	}
}

- (void)schedule {
	if (_scheduled || !_pending.count) {
		return;
	}
	_scheduled = true;
	crl::on_main(&_guard, [=] { [self render]; });
}

- (void)render {
	auto batches = std::map<int, Batch>();
	for (NSNumber *key in _pending.objectEnumerator) {
		const auto emoji = Ui::Emoji::internal::ByIndex(key.intValue);
		if (!emoji) {
			continue;
		}
		auto &batch = batches[emoji->sprite()];
		if (!batch.load) {
			batch.load = Ui::Emoji::SourceSpriteLoader(emoji->sprite());
		}
		batch.glyphs.emplace(
			emoji->index(),
			Ui::Emoji::SourceSpriteRect(emoji));
	}
	if (batches.empty()) {
		_scheduled = false;
		return;
	}
	auto done = crl::guard(&_guard, [=](std::map<int, QImage> tiles) {
		auto *ready = [NSMutableDictionary dictionary];
		for (const auto &[index, image] : tiles) {
			if (auto *native = Platform::Q2NSImage(image)) {
				ready[@(index)] = native;
				[_images setObject:native forKey:@(index)];
			}
		}
		for (NSImageView *view in _pending.keyEnumerator.allObjects) {
			auto *key = [_pending objectForKey:view];
			if (tiles.contains(key.intValue)) {
				view.image = ready[key];
				[_pending removeObjectForKey:view];
			}
		}
		_scheduled = false;
		[self schedule];
	});
	const auto ratio = style::DevicePixelRatio();
	crl::async([=, sprite = _sprite, batches = std::move(batches)]() mutable {
		auto tiles = std::map<int, QImage>();
		for (const auto &[index, batch] : batches) {
			if (sprite->index != index) {
				sprite->index = index;
				sprite->image = batch.load();
			}
			for (const auto &[key, rect] : batch.glyphs) {
				auto &tile = tiles[key];
				tile = QImage(
					QSize(kIconSize, kIconSize) * ratio,
					QImage::Format_ARGB32_Premultiplied);
				tile.fill(Qt::black);
				{
					auto painter = QPainter(&tile);
					if (rect.size() == tile.size()) {
						painter.drawImage(tile.rect(), sprite->image, rect);
					} else {
						const auto scaled = sprite->image.copy(rect).scaled(
							tile.size(),
							Qt::IgnoreAspectRatio,
							Qt::SmoothTransformation);
						painter.drawImage(0, 0, scaled);
					}
				}
				tile.setDevicePixelRatio(ratio);
			}
		}
		crl::on_main([
			done = std::move(done),
			tiles = std::move(tiles)
		]() mutable {
			done(std::move(tiles));
		});
	});
}

@end // @implementation TouchBarEmojiImages

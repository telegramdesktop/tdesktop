/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/stickers_emoji_image_loader.h"

#include "styles/style_chat.h"

#include <QtCore/QtMath>

namespace Stickers {
namespace {

constexpr auto kClearTimeout = 10 * crl::time(1000);

[[nodiscard]] auto PrepareSourceImages(bool large)
-> std::shared_ptr<Ui::Emoji::UniversalImages> {
	const auto &images = Ui::Emoji::SourceImages();
	if (large) {
		return images;
	}
	Ui::Emoji::ClearSourceImages(images);
	return std::make_shared<Ui::Emoji::UniversalImages>(images->id());
}

} // namespace

EmojiImageLoader::EmojiImageLoader(crl::weak_on_queue<EmojiImageLoader> weak)
: _weak(std::move(weak)) {
}

void EmojiImageLoader::init(
		std::shared_ptr<UniversalImages> images,
		bool largeEnabled) {
	Expects(images != nullptr);

	_images = std::move(images);
	if (largeEnabled) {
		_images->ensureLoaded();
	}
}

QImage EmojiImageLoader::prepare(EmojiPtr emoji) const {
	if (!_images) {
		return {};
	}
	const auto loaded = _images->ensureLoaded();
	const auto factor = style::DevicePixelRatio();
	const auto side = st::largeEmojiSize + 2 * st::largeEmojiOutline;
	auto tinted = QImage(
		QSize(st::largeEmojiSize, st::largeEmojiSize) * factor,
		QImage::Format_ARGB32_Premultiplied);
	tinted.fill(Qt::white);
	if (loaded) {
		QPainter p(&tinted);
		p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
		_images->draw(
			p,
			emoji,
			st::largeEmojiSize * factor,
			0,
			0);
	}
	auto result = QImage(
		QSize(side, side) * factor,
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	if (loaded) {
		QPainter p(&result);
		const auto delta = st::largeEmojiOutline * factor;
		const auto planar = std::array<QPoint, 4>{ {
			{ 0, -1 },
			{ -1, 0 },
			{ 1, 0 },
			{ 0, 1 },
		} };
		for (const auto &shift : planar) {
			for (auto i = 0; i != delta; ++i) {
				p.drawImage(QPoint(delta, delta) + shift * (i + 1), tinted);
			}
		}
		const auto diagonal = std::array<QPoint, 4>{ {
			{ -1, -1 },
			{ 1, -1 },
			{ -1, 1 },
			{ 1, 1 },
		} };
		const auto corrected = int(base::SafeRound(delta / M_SQRT2));
		for (const auto &shift : diagonal) {
			for (auto i = 0; i != corrected; ++i) {
				p.drawImage(QPoint(delta, delta) + shift * (i + 1), tinted);
			}
		}
		_images->draw(
			p,
			emoji,
			st::largeEmojiSize * factor,
			delta,
			delta);
	}
	return result;
}

QImage EmojiImageLoader::prepareWithoutOutline(EmojiPtr emoji) const {
	if (!_images || !_images->ensureLoaded()) {
		return QImage();
	}
	const auto factor = style::DevicePixelRatio();
	auto result = QImage(
		QSize(st::largeEmojiSize, st::largeEmojiSize) * factor,
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	{
		QPainter p(&result);
		_images->draw(p, emoji, st::largeEmojiSize * factor, 0, 0);
	}
	return result;
}

void EmojiImageLoader::switchTo(std::shared_ptr<UniversalImages> images) {
	_images = std::move(images);
}

void EmojiImageLoader::finish() {
	_images = nullptr;
}

auto EmojiImageLoader::releaseImages() -> std::shared_ptr<UniversalImages> {
	return std::exchange(
		_images,
		std::make_shared<UniversalImages>(_images->id()));
}

void EmojiImages::start(bool large, rpl::producer<bool> changes) {
	if (_state != State::Active) {
		return;
	}
	_large = large;
	_loader.with([
		source = PrepareSourceImages(large),
		large
	](EmojiImageLoader &loader) mutable {
		loader.init(std::move(source), large);
	});

	_clearTimer.setCallback([=] {
		_loader.with([](EmojiImageLoader &loader) {
			crl::on_main([images = loader.releaseImages()] {
				Ui::Emoji::ClearSourceImages(images);
			});
		});
	});
	std::move(changes) | rpl::on_next([=](bool enabled) {
		_large = enabled;
		if (enabled) {
			_clearTimer.cancel();
		} else {
			_clearTimer.callOnce(kClearTimeout);
		}
	}, _lifetime);

	Ui::Emoji::Updated(
	) | rpl::on_next([=] {
		_loader.with([
			source = PrepareSourceImages(_large)
		](EmojiImageLoader &loader) mutable {
			loader.switchTo(std::move(source));
		});
	}, _lifetime);
}

auto EmojiImages::loader() const
-> crl::weak_on_queue<const EmojiImageLoader> {
	return (_state == State::Active)
		? _loader.weak()
		: crl::weak_on_queue<const EmojiImageLoader>();
}

bool EmojiImages::preventExit(Fn<void()> retry) {
	if (_state == State::Active) {
		_state = State::Closing;
		_lifetime.destroy();
		_clearTimer.cancel();
		const auto done = crl::guard(this, [=] {
			_state = State::Closed;
			retry();
		});
		_loader.with([=](EmojiImageLoader &loader) {
			loader.finish();
			crl::on_main(done);
		});
	}
	return _state != State::Closed;
}

} // namespace Stickers

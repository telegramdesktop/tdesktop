/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/gifs_list_video.h"

#include "ui/gl/gl_surface.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include "ui/rhi/rhi_renderer.h"
#include "ui/rhi/rhi_shader.h"

#include <QRhiWidget>
#include <QtCore/QEvent>
#include <rhi/qrhi.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
}
#endif

namespace ChatHelpers {

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
namespace {

using Binding = QRhiShaderResourceBinding;

using Vertex = std::array<float, 19>;

struct Tile {
	QRect rect;
	std::weak_ptr<const AVFrame> last;
	int position = -1;
};

class Renderer final : public Ui::GL::Renderer, public Ui::Rhi::Renderer {
public:
	Renderer(Fn<GifVideoScene()> scene, Fn<void()> failed);

	void initialize(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) override;
	void render(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) override;
	void releaseResources() override;

private:
	[[nodiscard]] bool ensureAtlas(
		QRhi *rhi,
		const std::vector<GifVideoFrame> &frames);
	[[nodiscard]] bool prepare(
		Tile &tile,
		const std::shared_ptr<const AVFrame> &frame);

	Fn<GifVideoScene()> _scene;
	Fn<void()> _failed;
	std::unique_ptr<QRhiSampler> _sampler;
	std::unique_ptr<QRhiShaderResourceBindings> _layout;
	std::unique_ptr<QRhiGraphicsPipeline> _pipeline;
	std::unique_ptr<QRhiBuffer> _buffer;
	std::unique_ptr<QRhiTexture> _texture;
	std::unique_ptr<QRhiShaderResourceBindings> _bindings;
	QImage _atlas;
	std::vector<Tile> _tiles;
	std::vector<Vertex> _vertices;

};

Renderer::Renderer(Fn<GifVideoScene()> scene, Fn<void()> failed)
: _scene(std::move(scene))
, _failed(std::move(failed)) {
}

void Renderer::initialize(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) {
	if (_pipeline && _pipeline->rhi() == rhi) {
		return;
	}
	releaseResources();
	if (rhi->driverInfo().deviceType == QRhiDriverInfo::CpuDevice
		|| !rhi->isTextureFormatSupported(QRhiTexture::R8)) {
		_failed();
		return;
	}
	_sampler.reset(
		rhi->newSampler(
			QRhiSampler::Linear,
			QRhiSampler::Linear,
			QRhiSampler::None,
			QRhiSampler::ClampToEdge,
			QRhiSampler::ClampToEdge));
	_layout.reset(rhi->newShaderResourceBindings());
	const auto stage = Binding::FragmentStage;
	_layout->setBindings({
		Binding::sampledTexture(0, stage, nullptr, nullptr),
	});
	if (!_sampler->create() || !_layout->create()) {
		_failed();
		return;
	}
	auto input = QRhiVertexInputLayout();
	input.setBindings({ { sizeof(Vertex) } });
	input.setAttributes({
		{ 0, 0, QRhiVertexInputAttribute::Float4, 0 },
		{ 0, 1, QRhiVertexInputAttribute::Float4, 4 * sizeof(float) },
		{ 0, 2, QRhiVertexInputAttribute::Float4, 8 * sizeof(float) },
		{ 0, 3, QRhiVertexInputAttribute::Float4, 12 * sizeof(float) },
		{ 0, 4, QRhiVertexInputAttribute::Float3, 16 * sizeof(float) },
	});
	_pipeline.reset(rhi->newGraphicsPipeline());
	_pipeline->setTopology(QRhiGraphicsPipeline::Triangles);
	_pipeline->setVertexInputLayout(input);
	_pipeline->setShaderResourceBindings(_layout.get());
	_pipeline->setRenderPassDescriptor(target->renderPassDescriptor());
	_pipeline->setShaderStages({
		{ QRhiShaderStage::Vertex, Ui::Rhi::ShaderFromFile(
			u":/shaders/gifs_list.vert.qsb"_q) },
		{ QRhiShaderStage::Fragment, Ui::Rhi::ShaderFromFile(
			u":/shaders/gifs_list.frag.qsb"_q) },
	});
	if (!_pipeline->create()) {
		_pipeline.reset();
		_failed();
	}
}

[[nodiscard]] QSize TileSize(const GifVideoFrame &item) {
	const auto w = item.data->width;
	const auto h = item.data->height;
	if (item.data->format == AV_PIX_FMT_BGRA) {
		return QSize(w, 4 * h);
	}
	const auto rows = (item.data->format == AV_PIX_FMT_YUV422P)
		? h
		: (h + 1) / 2;
	return QSize(w + (w % 2), h + rows);
}

[[nodiscard]] QSize ArrangeTiles(
		const std::vector<GifVideoFrame> &frames,
		std::vector<Tile> &tiles,
		int limit) {
	tiles.resize(frames.size());
	const auto layout = [&](int width, bool apply) {
		auto height = 0;
		auto x = 0;
		auto y = 0;
		for (auto i = 0; i != frames.size(); ++i) {
			const auto part = TileSize(frames[i]);
			if (x + part.width() > width) {
				x = 0;
				y = height;
			}
			if (apply) {
				auto &tile = tiles[i];
				const auto rect = QRect(QPoint(x, y), part);
				if (tile.rect != rect) {
					tile.rect = rect;
					tile.last.reset();
				}
			}
			x += part.width();
			height = std::max(height, y + part.height());
		}
		return height;
	};
	const auto score = [](QSize extent) {
		return std::pair(
			int64(extent.width()) * extent.height(),
			std::abs(extent.width() - extent.height()));
	};
	auto widest = 0;
	auto total = int64(0);
	for (const auto &item : frames) {
		const auto width = TileSize(item).width();
		widest = std::max(widest, width);
		total += width;
	}
	constexpr auto kAlignment = 256;
	const auto first = ((widest + kAlignment - 1) / kAlignment) * kAlignment;
	auto wanted = QSize();
	for (auto width = first; width <= limit; width += kAlignment) {
		const auto test = QSize(width, layout(width, false));
		if (test.height() <= limit
			&& (!wanted.isValid() || score(test) < score(wanted))) {
			wanted = test;
		}
		if (width >= total) {
			break;
		}
	}
	if (wanted.isValid()) {
		layout(wanted.width(), true);
	}
	return wanted;
}

bool Renderer::ensureAtlas(
		QRhi *rhi,
		const std::vector<GifVideoFrame> &frames) {
	if (_tiles.size() < frames.size()) {
		_tiles.resize(frames.size());
	}
	for (auto i = 0; i != frames.size(); ++i) {
		const auto position = frames[i].position;
		if (position >= 0 && _tiles[i].position != position) {
			const auto it = ranges::find(_tiles, position, &Tile::position);
			if (it != _tiles.end()) {
				std::swap(*it, _tiles[i]);
			}
		}
	}
	auto fits = true;
	for (auto i = 0; i != frames.size(); ++i) {
		if (_tiles[i].rect.size() != TileSize(frames[i])) {
			fits = false;
			break;
		}
	}
	if (fits) {
		return true;
	}
	const auto wanted = ArrangeTiles(
		frames,
		_tiles,
		rhi->resourceLimit(QRhi::TextureSizeMax));
	if (!wanted.isValid()) {
		return false;
	}
	if (_atlas.size() == wanted) {
		return true;
	}
	for (auto &tile : _tiles) {
		tile.last.reset();
	}
	_atlas = QImage(wanted, QImage::Format_Grayscale8);
	if (_atlas.isNull()) {
		return false;
	}
	_atlas.fill(0);
	_bindings.reset();
	_texture.reset(rhi->newTexture(QRhiTexture::R8, wanted));
	if (!_texture->create()) {
		return false;
	}
	_bindings.reset(rhi->newShaderResourceBindings());
	_bindings->setBindings({
		Binding::sampledTexture(
			0,
			Binding::FragmentStage,
			_texture.get(),
			_sampler.get()),
	});
	return _bindings->create();
}

bool Renderer::prepare(
		Tile &tile,
		const std::shared_ptr<const AVFrame> &frame) {
	const auto w = frame->width;
	const auto h = frame->height;
	const auto cw = (w + 1) / 2;
	const auto ch = tile.rect.height() - h;
	const auto stride = int(_atlas.bytesPerLine());
	const auto start = _atlas.scanLine(tile.rect.y()) + tile.rect.x();
	const auto copy = [&](int i, int x, int y, int width, int height) {
		av_image_copy_plane(
			start + y * stride + x,
			stride,
			frame->data[i],
			frame->linesize[i],
			width,
			height);
	};
	if (frame->format == AV_PIX_FMT_BGRA) {
		for (auto y = 0; y != h; ++y) {
			const auto src = frame->data[0] + y * frame->linesize[0];
			const auto red = start + y * stride;
			const auto green = red + h * stride;
			const auto blue = red + 2 * h * stride;
			const auto alpha = blue + h * stride;
			for (auto x = 0; x != w; ++x) {
				red[x] = src[4 * x + 2];
				green[x] = src[4 * x + 1];
				blue[x] = src[4 * x];
				alpha[x] = src[4 * x + 3];
			}
		}
	} else if (frame->format == AV_PIX_FMT_NV12) {
		copy(0, 0, 0, w, h);
		for (auto y = 0; y != ch; ++y) {
			const auto src = frame->data[1] + y * frame->linesize[1];
			const auto dest = start + (h + y) * stride;
			for (auto x = 0; x != cw; ++x) {
				dest[x] = src[2 * x];
				dest[cw + x] = src[2 * x + 1];
			}
		}
	} else if (frame->format == AV_PIX_FMT_YUV420P
		|| frame->format == AV_PIX_FMT_YUV422P) {
		copy(0, 0, 0, w, h);
		copy(1, 0, h, cw, ch);
		copy(2, cw, h, cw, ch);
	} else {
		return false;
	}
	tile.last = frame;
	return true;
}

void Renderer::render(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) {
	if (!_pipeline) {
		cb->beginPass(target, Qt::transparent, { 1.f, 0 });
		cb->endPass();
		return;
	}
	const auto scene = _scene();
	_vertices.clear();
	if (scene.frames.empty()) {
		cb->beginPass(target, scene.background, { 1.f, 0 });
		cb->endPass();
		return;
	}
	if (!ensureAtlas(rhi, scene.frames)) {
		_pipeline.reset();
		_failed();
		return;
	}
	const auto needed = int(6 * sizeof(Vertex) * scene.frames.size());
	if (!_buffer || _buffer->size() < needed) {
		_buffer.reset(
			rhi->newBuffer(
				QRhiBuffer::Dynamic,
				QRhiBuffer::VertexBuffer,
				needed));
		if (!_buffer->create()) {
			_pipeline.reset();
			_failed();
			return;
		}
	}
	const auto batch = rhi->nextResourceUpdateBatch();
	const auto output = target->pixelSize();
	const auto flip = rhi->isYUpInNDC() ? -1.f : 1.f;
	auto changed = false;
	const auto &bg = scene.imageBackground;
	const auto &alpha = scene.alphaBackground;
	const auto ratio = scene.devicePixelRatio;
	const auto resample = (scene.framePixelRatio != ratio);
	const auto offset = scene.origin * ratio;
	for (auto i = 0; i != scene.frames.size(); ++i) {
		const auto &item = scene.frames[i];
		const auto &frame = item.data;
		auto &tile = _tiles[i];
		tile.position = item.position;
		if (tile.last.lock() != frame) {
			if (!prepare(tile, frame)) {
				batch->release();
				_pipeline.reset();
				_failed();
				return;
			}
			changed = true;
		}
		const auto size = item.scaled;
		const auto scaled = size * scene.framePixelRatio;
		const auto unscaled = (frame->format != AV_PIX_FMT_YUV422P)
			&& (scaled == QSize(frame->width, frame->height));
		const auto w = item.outer.width();
		const auto h = item.outer.height();
		const auto dx = (w - size.width()) / 2;
		const auto dy = (h - size.height()) / 2;
		for (auto corner : { 0, 1, 2, 2, 1, 3 }) {
			const auto x = (corner & 1) ? w : 0;
			const auto y = (corner & 2) ? h : 0;
			const auto position = item.outer.topLeft() + QPoint(x, y);
			const auto pixel = (position + scene.origin) * ratio - offset;
			_vertices.push_back({
				2.f * pixel.x() / output.width() - 1.f,
				flip * (2.f * pixel.y() / output.height() - 1.f),
				float(x - dx) / size.width(),
				float(y - dy) / size.height(),
				float(bg.redF()),
				float(bg.greenF()),
				float(bg.blueF()),
				unscaled ? 0.f : float(scaled.width()),
				float(frame->width),
				float(frame->height),
				float(tile.rect.x()),
				float(tile.rect.y()),
				1.f / _atlas.width(),
				1.f / _atlas.height(),
				(frame->format == AV_PIX_FMT_BGRA)
					? 0.f
					: float(tile.rect.height() - frame->height),
				resample ? float(scaled.height()) : 0.f,
				float(alpha.redF()),
				float(alpha.greenF()),
				float(alpha.blueF()),
			});
		}
	}
	if (changed) {
		batch->uploadTexture(_texture.get(), _atlas);
	}
	batch->updateDynamicBuffer(_buffer.get(), 0, needed, _vertices.data());
	cb->beginPass(target, scene.background, { 1.f, 0 }, batch);
	cb->setGraphicsPipeline(_pipeline.get());
	cb->setViewport({ 0, 0, float(output.width()), float(output.height()) });
	const auto input = QRhiCommandBuffer::VertexInput(_buffer.get(), 0);
	cb->setVertexInput(0, 1, &input);
	cb->setShaderResources(_bindings.get());
	cb->draw(_vertices.size());
	cb->endPass();
}

void Renderer::releaseResources() {
	_pipeline.reset();
	_tiles.clear();
	_bindings.reset();
	_texture.reset();
	_atlas = QImage();
	_buffer.reset();
	_layout.reset();
	_sampler.reset();
}

class PixelSizeTracker final : public QObject {
public:
	explicit PixelSizeTracker(not_null<QRhiWidget*> widget);

private:
	bool eventFilter(QObject *watched, QEvent *event) override;
	void watchParents(not_null<QWidget*> from, bool install);

	const not_null<QRhiWidget*> _widget;

};

PixelSizeTracker::PixelSizeTracker(not_null<QRhiWidget*> widget)
: QObject(widget)
, _widget(widget) {
	_widget->installEventFilter(this);
	watchParents(_widget, true);
}

void PixelSizeTracker::watchParents(not_null<QWidget*> from, bool install) {
	for (auto p = from->parentWidget();
			p && !p->isWindow();
			p = p->parentWidget()) {
		if (install) {
			p->installEventFilter(this);
		} else {
			p->removeEventFilter(this);
		}
	}
}

bool PixelSizeTracker::eventFilter(QObject *watched, QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::ParentAboutToChange) {
		watchParents(static_cast<QWidget*>(watched), false);
		return false;
	} else if (type == QEvent::ParentChange) {
		watchParents(static_cast<QWidget*>(watched), true);
	} else if (type != QEvent::Move
		&& type != QEvent::Resize
		&& type != QEvent::Show
		&& type != QEvent::DevicePixelRatioChange) {
		return false;
	}
	const auto ratio = _widget->devicePixelRatioF();
	auto size = QSize();
	const auto fractional = (ratio != std::floor(ratio));
	if (fractional && !_widget->size().isEmpty()) {
		const auto origin = _widget->mapTo(_widget->window(), QPoint());
		const auto end = origin + QPoint(_widget->width(), _widget->height());
		const auto pixels = end * ratio - origin * ratio;
		size = QSize(pixels.x(), pixels.y());
	}
	if (_widget->fixedColorBufferSize() != size) {
		_widget->setFixedColorBufferSize(size);
	} else if (fractional && type == QEvent::Move) {
		_widget->update();
	}
	return false;
}

} // namespace
#endif

std::unique_ptr<Ui::RpWidgetWrap> CreateGifVideoSurface(
		QWidget *parent,
		Fn<GifVideoScene()> scene,
		Fn<void()> failed) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (!Ui::GL::WidgetsRhiSupported() || !Ui::GL::WindowUsesRhi(parent)) {
		return nullptr;
	}
	auto result = Ui::GL::CreateSurfaceRhi(
		parent,
		std::make_unique<Renderer>(std::move(scene), failed));
	const auto widget = static_cast<QRhiWidget*>(result->rpWidget());
	widget->setAttribute(Qt::WA_TransparentForMouseEvents);
	widget->setFocusPolicy(Qt::NoFocus);
	Ui::CreateChild<PixelSizeTracker>(widget);
	QObject::connect(
		widget,
		&QRhiWidget::renderFailed,
		parent,
		std::move(failed));
	return result;
#else
	return nullptr;
#endif
}

} // namespace ChatHelpers

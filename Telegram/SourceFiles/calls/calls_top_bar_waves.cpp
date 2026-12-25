/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/calls_top_bar_waves.h"

#include "ui/controls/rhi_overlay.h"
#include "ui/gl/gl_surface.h"
#include "ui/rp_widget.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include "ui/paint/blobs_linear.h"
#include "ui/rhi/rhi_renderer.h"
#include "ui/rhi/rhi_shader.h"

#include <QRhiWidget>
#include <rhi/qrhi.h>
#endif

namespace Calls {

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
namespace {

using Vec4 = std::array<float, 4>;

struct Uniforms {
	std::array<Vec4, kWaveSegments.back() + 1> nodes;
	Vec4 geometry;
	Vec4 segments;
	Vec4 leftColor;
	Vec4 middleColor;
	Vec4 rightColor;
};

} // namespace

class TopBarWaves::Renderer final
	: public Ui::GL::Renderer
	, public Ui::Rhi::Renderer {
public:
	explicit Renderer(Fn<void()> failed);

	Uniforms data = {};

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
	Fn<void()> _failed;
	std::unique_ptr<QRhiBuffer> _buffer;
	std::unique_ptr<QRhiShaderResourceBindings> _bindings;
	std::unique_ptr<QRhiGraphicsPipeline> _pipeline;

};

TopBarWaves::Renderer::Renderer(Fn<void()> failed)
: _failed(std::move(failed)) {
}

void TopBarWaves::Renderer::initialize(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) {
	releaseResources();
	if (rhi->driverInfo().deviceType == QRhiDriverInfo::CpuDevice) {
		_failed();
		return;
	}
	_buffer.reset(
		rhi->newBuffer(
			QRhiBuffer::Dynamic,
			QRhiBuffer::UniformBuffer,
			sizeof(Uniforms)));
	_bindings.reset(rhi->newShaderResourceBindings());
	_bindings->setBindings({ QRhiShaderResourceBinding::uniformBuffer(
		0,
		QRhiShaderResourceBinding::FragmentStage,
		_buffer.get()) });
	if (!_buffer->create() || !_bindings->create()) {
		_failed();
		return;
	}
	_pipeline.reset(rhi->newGraphicsPipeline());
	_pipeline->setShaderStages({
		{ QRhiShaderStage::Vertex, Ui::Rhi::ShaderFromFile(
			u":/shaders/call_waves.vert.qsb"_q) },
		{ QRhiShaderStage::Fragment, Ui::Rhi::ShaderFromFile(
			u":/shaders/call_waves.frag.qsb"_q) },
	});
	_pipeline->setShaderResourceBindings(_bindings.get());
	_pipeline->setRenderPassDescriptor(target->renderPassDescriptor());
	_pipeline->setSampleCount(target->sampleCount());
	if (!_pipeline->create()) {
		_pipeline.reset();
		_failed();
	}
}

void TopBarWaves::Renderer::render(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) {
	if (!_pipeline) {
		cb->beginPass(target, Qt::transparent, { 1.f, 0 });
		cb->endPass();
		return;
	}
	data.geometry[1] = rhi->isYUpInNDC() ? 1.f : 0.f;
	data.segments[3] = float(target->pixelSize().height());
	const auto batch = rhi->nextResourceUpdateBatch();
	batch->updateDynamicBuffer(_buffer.get(), 0, sizeof(data), &data);
	cb->beginPass(target, Qt::transparent, { 1.f, 0 }, batch);
	cb->setGraphicsPipeline(_pipeline.get());
	const auto size = target->pixelSize();
	cb->setViewport({ 0, 0, float(size.width()), float(size.height()) });
	cb->setShaderResources();
	cb->draw(3);
	cb->endPass();
}

void TopBarWaves::Renderer::releaseResources() {
	_pipeline.reset();
	_bindings.reset();
	_buffer.reset();
}

namespace {

Vec4 Color(const QColor &color, float extra) {
	return {
		float(color.redF()),
		float(color.greenF()),
		float(color.blueF()),
		extra,
	};
}

} // namespace
#endif

bool TopBarWaves::shown() const {
	return _overlay && !_overlay->rpWidget()->isHidden();
}

void TopBarWaves::refresh(
		QWidget *parent,
		const Ui::Paint::LinearBlobs &blobs,
		const QBrush &brush,
		bool visible) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	const auto area = (visible && !_failed && parent->isVisible())
		? Ui::RhiOverlayRect(parent)
		: QRect();
	const auto stops = (!area.isEmpty() && brush.gradient())
		? brush.gradient()->stops()
		: QGradientStops();
	if (area.height() == parent->height()
		&& (stops.size() == 2 || stops.size() == 3)
		&& stops.front().first == 0.
		&& stops.back().first == 1.
		&& brush.isOpaque()) {
		if (!_overlay) {
			const auto failed = [=] {
				crl::on_main(parent, [=] {
					_failed = true;
					_overlay->rpWidget()->hide();
					parent->update();
				});
			};
			auto renderer = std::make_unique<Renderer>(failed);
			_renderer = renderer.get();
			_overlay = Ui::GL::CreateSurfaceRhi(parent, std::move(renderer));
			const auto widget = static_cast<QRhiWidget*>(
				_overlay->rpWidget());
			widget->setAttribute(Qt::WA_TransparentForMouseEvents);
			widget->setAttribute(Qt::WA_AlwaysStackOnTop);
			widget->setFocusPolicy(Qt::NoFocus);
			QObject::connect(
				widget,
				&QRhiWidget::renderFailed,
				parent,
				failed);
		}
		auto &data = _renderer->data;
		for (auto layer = 0; layer != int(kWaveSegments.size()); ++layer) {
			const auto count = kWaveSegments[layer];
			data.segments[layer] = count;
			for (auto i = 0; i <= count; ++i) {
				data.nodes[i][layer] = blobs.at(layer).radiusAt(i);
			}
		}
		const auto width = float(parent->width());
		data.geometry = {
			area.width() / width,
			0.f,
			float(parent->height()),
			area.x() / width,
		};
		data.leftColor = Color(stops.front().second, kMinorBlobAlpha);
		data.middleColor = Color(stops[1].second, stops[1].first);
		data.rightColor = Color(stops.back().second, 0.f);
		const auto widget = _overlay->rpWidget();
		widget->setGeometry(area);
		if (!shown()) {
			widget->show();
			parent->update();
		}
		widget->update();
		return;
	}
	if (shown()) {
		_overlay->rpWidget()->hide();
	}
#endif
	parent->update();
}

} // namespace Calls

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/voice_record/bubble.h"
#include "ui/gl/gl_surface.h"
#include "ui/rp_widget.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include "ui/paint/blobs.h"
#include "ui/rhi/rhi_renderer.h"
#include "ui/rhi/rhi_shader.h"

#include <QBackingStore>
#include <QRhiWidget>
#include <qpa/qplatformbackingstore.h>
#include <rhi/qrhi.h>
#endif

namespace HistoryView::Controls {

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
namespace {

constexpr auto kNodeCount = kRecordMinorSegments + kRecordMajorSegments;

struct Uniforms {
	std::array<std::array<float, 4>, kNodeCount> nodes;
	std::array<float, 4> scales;
	std::array<float, 4> geometry;
	std::array<float, 4> color;
};

class Renderer final : public Ui::GL::Renderer, public Ui::Rhi::Renderer {
public:
	Renderer(
		const Ui::Paint::Blobs &blobs,
		Fn<RecordBubbleFrame()> frame,
		Fn<void()> failed);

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
	const Ui::Paint::Blobs &_blobs;
	Fn<RecordBubbleFrame()> _frame;
	Fn<void()> _failed;
	std::unique_ptr<QRhiBuffer> _buffer;
	std::unique_ptr<QRhiShaderResourceBindings> _bindings;
	std::unique_ptr<QRhiGraphicsPipeline> _pipeline;

};

Renderer::Renderer(
	const Ui::Paint::Blobs &blobs,
	Fn<RecordBubbleFrame()> frame,
	Fn<void()> failed)
: _blobs(blobs)
, _frame(std::move(frame))
, _failed(std::move(failed)) {
}

void Renderer::initialize(
		QRhi *rhi,
		QRhiRenderTarget *target,
		QRhiCommandBuffer *cb) {
	releaseResources();
	if (target->sampleCount() < 2
		|| !rhi->isFeatureSupported(QRhi::Instancing)
		|| rhi->driverInfo().deviceType == QRhiDriverInfo::CpuDevice) {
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
		QRhiShaderResourceBinding::VertexStage,
		_buffer.get()) });
	if (!_buffer->create() || !_bindings->create()) {
		_failed();
		return;
	}
	_pipeline.reset(rhi->newGraphicsPipeline());
	auto blend = QRhiGraphicsPipeline::TargetBlend();
	blend.enable = true;
	blend.srcColor = blend.srcAlpha = QRhiGraphicsPipeline::One;
	blend.dstColor = QRhiGraphicsPipeline::Zero;
	blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
	_pipeline->setTargetBlends({ blend });
	_pipeline->setShaderStages({
		{ QRhiShaderStage::Vertex, Ui::Rhi::ShaderFromFile(
			u":/shaders/record_bubble.vert.qsb"_q) },
		{ QRhiShaderStage::Fragment, Ui::Rhi::ShaderFromFile(
			u":/shaders/record_bubble.frag.qsb"_q) },
	});
	_pipeline->setShaderResourceBindings(_bindings.get());
	_pipeline->setRenderPassDescriptor(target->renderPassDescriptor());
	_pipeline->setSampleCount(target->sampleCount());
	if (!_pipeline->create()) {
		_pipeline.reset();
		_failed();
	}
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
	const auto frame = _frame();
	auto data = Uniforms();
	auto index = 0;
	for (auto layer = 0; layer != 2; ++layer) {
		const auto &blob = _blobs.at(layer);
		const auto count = layer
			? kRecordMajorSegments
			: kRecordMinorSegments;
		for (auto i = 0; i != count; ++i) {
			const auto point = blob.point(i);
			const auto angle = point.angle * (M_PI / 180.);
			data.nodes[index++] = {
				float(std::sin(angle)),
				float(-std::cos(angle)),
				float(point.radius),
				0.f,
			};
		}
		data.scales[layer] = blob.scale() * frame.outerScale;
	}
	data.scales[2] = frame.radius;
	data.scales[3] = rhi->isYUpInNDC() ? -1.f : 1.f;
	data.geometry = {
		frame.center,
		frame.iconRadius - 1.f,
		float(kRecordMinorSegments),
		float(kRecordMajorSegments),
	};
	data.color = {
		float(frame.color.redF()),
		float(frame.color.greenF()),
		float(frame.color.blueF()),
		1.f,
	};
	const auto batch = rhi->nextResourceUpdateBatch();
	batch->updateDynamicBuffer(_buffer.get(), 0, sizeof(data), &data);
	auto clear = frame.color;
	clear.setAlpha(0);
	cb->beginPass(target, clear, { 1.f, 0 }, batch);
	cb->setGraphicsPipeline(_pipeline.get());
	const auto size = target->pixelSize();
	cb->setViewport({ 0, 0, float(size.width()), float(size.height()) });
	cb->setShaderResources();
	cb->draw(96 * 3, 3);
	cb->endPass();
}

void Renderer::releaseResources() {
	_pipeline.reset();
	_bindings.reset();
	_buffer.reset();
}

} // namespace
#endif

bool CanShowRecordBubbleOverlay(QWidget *button) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (!Ui::GL::WidgetsRhiEnabled()) {
		return false;
	}
	const auto window = button->window();
	const auto store = window->backingStore();
	const auto handle = store ? store->handle() : nullptr;
	const auto rhi = (handle && window->windowHandle())
		? handle->rhi(window->windowHandle())
		: nullptr;
	if (!rhi || rhi->isDeviceLost()) {
		return false;
	}
	// A topmost texture must yield to ordinary widgets above the button.
	auto area = button->rect();
	for (auto child = button; !child->isWindow();) {
		const auto parent = child->parentWidget();
		area.translate(child->pos());
		area &= parent->rect();
		if (area.isEmpty()
			|| (!parent->mask().isEmpty()
				&& !QRegion(area).subtracted(parent->mask()).isEmpty())) {
			return false;
		}
		const auto &siblings = parent->children();
		for (auto i = siblings.crbegin(); i != siblings.crend(); ++i) {
			if (*i == child) {
				break;
			}
			const auto above = qobject_cast<QWidget*>(*i);
			if (above
				&& above->isVisible()
				&& !above->isWindow()
				&& above->geometry().intersects(area)) {
				return false;
			}
		}
		child = parent;
	}
	return true;
#else
	return false;
#endif
}

std::unique_ptr<Ui::RpWidgetWrap> CreateRecordBubbleOverlay(
		QWidget *button,
		const Ui::Paint::Blobs &blobs,
		Fn<RecordBubbleFrame()> frame,
		Fn<void()> failed) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	auto renderer = std::make_unique<Renderer>(
		blobs,
		std::move(frame),
		failed);
	auto result = Ui::GL::CreateSurfaceRhi(button, std::move(renderer));
	const auto widget = static_cast<QRhiWidget*>(result->rpWidget());
	widget->setAttribute(Qt::WA_TransparentForMouseEvents);
	widget->setAttribute(Qt::WA_AlwaysStackOnTop);
	widget->setFocusPolicy(Qt::NoFocus);
	widget->setSampleCount(4);
	widget->setGeometry(button->rect());
	QObject::connect(
		widget,
		&QRhiWidget::renderFailed,
		button,
		std::move(failed));
	return result;
#else
	return nullptr;
#endif
}

} // namespace HistoryView::Controls

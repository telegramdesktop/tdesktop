/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_page_record.h"

#include "tgw/tgw_backend.h"
#include "tgw/tgw_emoji.h"
#include "tgw/tgw_emoji_images.h"
#include "tgw/tgw_painter.h"

#include <QtGui/QPaintEngine>
#include <QtGui/QPainter>

#include <bit>
#include <tuple>

#ifndef DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include <private/qfontengine_p.h>
#include <private/qpaintengine_raster_p.h>
#include <private/qtextengine_p.h>
#endif // !DESKTOP_APP_DISABLE_PRIVATE_QT_API

namespace Tgw {
namespace {

constexpr auto kSnapSlack = 1. / 16.;
constexpr auto kHintedGlyphMargin = 2.;
constexpr auto kWholeMargin = 2.;
constexpr auto kCornerSlack = 4;
constexpr auto kEdgeBand = int(kWholeMargin) + 1 + kCornerSlack;
constexpr auto kMinOpaqueSpan = 3.;
constexpr auto kMostCoordinate = float64(1 << 30);
constexpr auto kMaxResources = std::size_t(1 << 20);
constexpr auto kMaxCutGlyphSide = kContourReach / 2.;
constexpr auto kMaxCutInk = kContourReach
	- 2. * (kHintedGlyphMargin + kWholeMargin);
constexpr auto kMaxColorGlyphSide = 2048.;
constexpr auto kSubpixelStep = 1.;
constexpr auto kMaxMeasuredGlyphs = int64(1 << 18);
constexpr auto kMaxMeasuredShapes = std::size_t(1 << 16);

struct Digest {
	uint64 value = 1469598103934665603ULL;

	void mix(uint64 part);
};

void Digest::mix(uint64 part) {
	value = (value ^ part) * 1099511628211ULL;
}

[[nodiscard]] QRect Snap(const QRectF &rect) {
	if (rect.isNull() || (rect.width() < 0.) || (rect.height() < 0.)) {
		return QRect();
	}
	const auto edge = [](float64 value) {
		return int(std::clamp(value, -kMostCoordinate, kMostCoordinate));
	};
	const auto left = edge(std::floor(rect.left() - kSnapSlack));
	const auto top = edge(std::floor(rect.top() - kSnapSlack));
	const auto right = edge(std::ceil(rect.right() + kSnapSlack));
	const auto bottom = edge(std::ceil(rect.bottom() + kSnapSlack));
	return QRect(QPoint(left, top), QPoint(right - 1, bottom - 1));
}

[[nodiscard]] bool FiniteBounds(const QRectF &rect) {
	return Finite(rect.topLeft()) && Finite(rect.bottomRight());
}

[[nodiscard]] QRectF Grown(const QRectF &rect, float64 by) {
	return rect.adjusted(-by, -by, by, by);
}

[[nodiscard]] int ImageDpi() {
	static const auto result = QImage(
		1,
		1,
		QImage::Format_ARGB32_Premultiplied).logicalDpiY();
	return result;
}

[[nodiscard]] std::array<uint64, 4> LinearKey(const QTransform &linear) {
	return {
		std::bit_cast<uint64>(float64(linear.m11())),
		std::bit_cast<uint64>(float64(linear.m12())),
		std::bit_cast<uint64>(float64(linear.m21())),
		std::bit_cast<uint64>(float64(linear.m22())),
	};
}

[[nodiscard]] std::pair<int, int> Bands(
		const QTransform &world,
		PageCorners corners) {
	const auto scale = std::abs(world.m22());
	const auto band = [&](float64 reach) {
		const auto rows = std::min(reach * scale, kMostCoordinate);
		return (rows > 0.) ? (int(std::ceil(rows)) + kCornerSlack) : 0;
	};
	return (world.m22() < 0.)
		? std::make_pair(band(corners.bottom), band(corners.top))
		: std::make_pair(band(corners.top), band(corners.bottom));
}

[[nodiscard]] bool NativeBlit(
		const QTransform &world,
		const QRectF &target,
		QSize size) {
	if (!KeepsAxes(world) || !(world.m11() > 0.) || !(world.m22() > 0.)) {
		return false;
	}
	const auto device = world.mapRect(target);
	const auto whole = [](float64 value) {
		return std::isfinite(value) && (value == std::round(value));
	};
	return whole(device.x())
		&& whole(device.y())
		&& (device.width() == float64(size.width()))
		&& (device.height() == float64(size.height()));
}

[[nodiscard]] bool Integral(float64 value) {
	return std::isfinite(value) && (std::floor(value) == value);
}

[[nodiscard]] PageCut FetchCut(
		PageCut cut,
		PageFetch fetch,
		const QRectF &device,
		QSize frame,
		bool masked) {
	if ((fetch == PageFetch::Exact) || (cut == PageCut::Whole)) {
		return cut;
	} else if (masked) {
		return PageCut::Whole;
	} else if (fetch == PageFetch::Sampled) {
		return cut;
	} else if (cut != PageCut::Free) {
		return (fetch == PageFetch::Opaque) ? PageCut::Banded : PageCut::Whole;
	}
	const auto edge = [](float64 value, float64 outside, bool after) {
		return (after ? (value >= outside) : (value <= outside))
			|| Integral(value);
	};
	const auto columns = edge(device.left(), 0., false)
		&& edge(device.right(), frame.width(), true);
	const auto rows = edge(device.top(), 0., false)
		&& edge(device.bottom(), frame.height(), true);
	if (columns) {
		return PageCut::Free;
	} else if ((fetch != PageFetch::Opaque)
		|| !(device.width() >= kMinOpaqueSpan)) {
		return PageCut::Whole;
	}
	return rows ? PageCut::Free : PageCut::Banded;
}

[[nodiscard]] bool SingleRect(const QPainterPath &path) {
	const auto count = path.elementCount();
	if ((count < 4) || (count > 5)) {
		return false;
	}
	for (auto i = 1; i != count; ++i) {
		if (path.elementAt(i).isMoveTo()) {
			return false;
		}
	}
	return true;
}

template <typename Values>
void MixFloats(Digest &digest, const Values &values) {
	digest.mix(std::size(values));
	for (const float value : values) {
		digest.mix(std::bit_cast<uint32>(value));
	}
}

void MixBytes(Digest &digest, std::string_view bytes) {
	digest.mix(bytes.size());
	for (auto i = std::size_t(); i < bytes.size(); i += sizeof(uint64)) {
		auto part = uint64();
		std::memcpy(
			&part,
			bytes.data() + i,
			std::min(sizeof(uint64), bytes.size() - i));
		digest.mix(part);
	}
}

void MixShown(Digest &digest, const twlite::Color &color) {
	digest.mix(uint64(!color.a));
}

void MixStops(Digest &digest, const std::vector<twlite::Stop> &stops) {
	digest.mix(stops.size());
	for (const auto &stop : stops) {
		digest.mix(std::bit_cast<uint32>(stop.offset));
		MixShown(digest, stop.color);
	}
}

void MixPath(Digest &digest, const twlite::Path &path) {
	MixBytes(digest, std::string_view(
		reinterpret_cast<const char*>(path.ops.data()),
		path.ops.size()));
	MixFloats(digest, path.points);
	MixFloats(digest, path.dashes);
	MixFloats(digest, path.sg);
	MixFloats(digest, std::array{
		path.x1,
		path.y1,
		path.x2,
		path.y2,
		path.r,
		path.fx,
		path.fy,
		path.stroke_width,
		path.miter_limit,
		path.dash_offset,
	});
	const auto kinds = std::array{
		path.gradient,
		path.line_cap,
		path.line_join,
		path.stroke_gradient,
	};
	for (const auto kind : kinds) {
		digest.mix(uint64(uint32(kind)));
	}
	digest.mix(uint64(path.fill)
		| (uint64(path.evenodd) << 1)
		| (uint64(path.stroke) << 2));
	MixShown(digest, path.fill_color);
	MixShown(digest, path.stroke_color);
	MixStops(digest, path.stops);
	MixStops(digest, path.stroke_stops);
}

void MixFilters(Digest &digest, const twlite::Filters &filters) {
	digest.mix(filters.size());
	for (const auto &filter : filters) {
		digest.mix(uint64(filter.kind));
		MixFloats(digest, std::array{ filter.amount, filter.x, filter.y });
		MixShown(digest, filter.color);
	}
}

} // namespace

struct PageGlyphs {
	using Key = std::tuple<const void*, uint32, bool, std::array<uint64, 4>>;

	QImage raster = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
	std::map<Key, QRectF> boxes;
};

struct TextMeter {
	crl::time deadline = 0;
	QTransform linear;
	PageGlyphs *shapes = nullptr;
	QRectF ink;
	QRectF cached;
	int64 glyphs = 0;
	bool exhausted = false;
	bool late = false;
	bool outlined = false;
};

class RecordEngine final : public QPaintEngine {
public:
	RecordEngine(std::vector<qint64> *images, bool *failed, TextMeter *meter);

	bool begin(QPaintDevice *device) override;
	bool end() override;
	void updateState(const QPaintEngineState &state) override;
	void drawPath(const QPainterPath &path) override;
	void drawPolygon(
		const QPointF *points,
		int count,
		PolygonDrawMode mode) override;
	void drawPixmap(
		const QRectF &r,
		const QPixmap &pixmap,
		const QRectF &source) override;
	void drawImage(
		const QRectF &r,
		const QImage &image,
		const QRectF &source,
		Qt::ImageConversionFlags flags) override;
	void drawTextItem(const QPointF &p, const QTextItem &item) override;
	[[nodiscard]] Type type() const override;

	[[nodiscard]] QRectF bounds() const;

private:
	void add(const QRectF &rect, bool stroked);

	std::vector<qint64> *const _images = nullptr;
	bool *const _failed = nullptr;
	TextMeter *const _meter = nullptr;
	QTransform _transform;
	QPen _pen;
	QRectF _bounds;

};

class RecordDevice final : public QPaintDevice {
public:
	RecordDevice(
		QSize size,
		std::vector<qint64> *images,
		bool *failed,
		TextMeter *meter);
	~RecordDevice();

	[[nodiscard]] QPaintEngine *paintEngine() const override;
	[[nodiscard]] QRectF bounds() const;

protected:
	[[nodiscard]] int metric(PaintDeviceMetric metric) const override;

private:
	const QSize _size;
	mutable RecordEngine _engine;

};

namespace {

#ifndef DESKTOP_APP_DISABLE_PRIVATE_QT_API
[[nodiscard]] QRectF MetricsRect(const glyph_metrics_t &metrics) {
	return QRectF(
		metrics.x.toReal(),
		metrics.y.toReal(),
		metrics.width.toReal(),
		metrics.height.toReal());
}

[[nodiscard]] QRectF CachedBox(
		QFontEngine &engine,
		glyph_t glyph,
		const QTransform &linear,
		QFontEngine::GlyphFormat format) {
	const auto margin = qreal(engine.glyphMargin(format));
	return MetricsRect(engine.alphaMapBoundingBox(
		glyph,
		QFixedPoint(),
		linear,
		format)).translated(-margin, -margin);
}

[[nodiscard]] std::optional<QRectF> CachedInk(
		QFontEngine &engine,
		glyph_t glyph,
		const QTransform &linear) {
	const auto format = engine.glyphFormat;
	const auto side = engine.fontDef.pixelSize
		* std::sqrt(std::abs(linear.determinant()));
	if ((format == QFontEngine::Format_ARGB)
		&& !(side <= kMaxColorGlyphSide)) {
		return std::nullopt;
	}
	const auto result = (format != QFontEngine::Format_None)
		? CachedBox(engine, glyph, linear, format)
		: (CachedBox(engine, glyph, linear, QFontEngine::Format_A8)
			| CachedBox(engine, glyph, linear, QFontEngine::Format_A32));
	return result.isNull()
		? result
		: result.adjusted(0., 0., kSubpixelStep, kSubpixelStep);
}

[[nodiscard]] bool MeasureItem(
		TextMeter &meter,
		const QTransform &transform,
		QPointF p,
		const QTextItem &item) {
	const auto &ti = static_cast<const QTextItemInt&>(item);
	const auto engine = ti.fontEngine;
	const auto count = ti.glyphs.numGlyphs;
	if (count <= 0) {
		return true;
	}
	const auto raster = meter.shapes->raster.paintEngine();
	if (!engine
		|| !raster
		|| (raster->type() != QPaintEngine::Raster)
		|| ((meter.glyphs += count) > kMaxMeasuredGlyphs)) {
		return false;
	}
	const auto cached = static_cast<const QRasterPaintEngine*>(
		raster)->shouldDrawCachedGlyphs(engine, meter.linear);
	meter.outlined |= !cached;
	auto placement = cached ? (transform * meter.linear) : QTransform();
	placement.translate(p.x(), p.y());
	auto glyphs = QVarLengthArray<glyph_t>();
	auto positions = QVarLengthArray<QFixedPoint>();
	engine->getGlyphPositions(
		ti.glyphs,
		placement,
		ti.flags,
		glyphs,
		positions);
	auto &boxes = meter.shapes->boxes;
	const auto linear = cached
		? LinearKey(meter.linear)
		: std::array<uint64, 4>();
	auto ink = QRectF();
	for (auto i = qsizetype(); i != glyphs.size(); ++i) {
		const auto key = PageGlyphs::Key(
			engine,
			uint32(glyphs[i]),
			cached,
			linear);
		auto j = boxes.find(key);
		if (j == end(boxes)) {
			const auto box = (boxes.size() >= kMaxMeasuredShapes)
				? std::nullopt
				: cached
				? CachedInk(*engine, glyphs[i], meter.linear)
				: std::make_optional(
					MetricsRect(engine->boundingBox(glyphs[i])));
			if (!box) {
				return false;
			}
			j = boxes.emplace(key, *box).first;
		}
		ink |= j->second.translated(
			positions[i].x.toReal(),
			positions[i].y.toReal());
	}
	if (cached) {
		meter.cached |= ink;
	} else {
		meter.ink |= transform.mapRect(ink);
	}
	return true;
}
#else // !DESKTOP_APP_DISABLE_PRIVATE_QT_API
[[nodiscard]] bool MeasureItem(
		TextMeter &meter,
		const QTransform &transform,
		QPointF p,
		const QTextItem &item) {
	return false;
}
#endif // !DESKTOP_APP_DISABLE_PRIVATE_QT_API

} // namespace

RecordEngine::RecordEngine(
	std::vector<qint64> *images,
	bool *failed,
	TextMeter *meter)
: QPaintEngine(QPaintEngine::AllFeatures)
, _images(images)
, _failed(failed)
, _meter(meter) {
}

bool RecordEngine::begin(QPaintDevice *device) {
	return true;
}

bool RecordEngine::end() {
	return true;
}

void RecordEngine::updateState(const QPaintEngineState &state) {
	const auto flags = state.state();
	if (flags & QPaintEngine::DirtyTransform) {
		_transform = state.transform();
	}
	if (flags & QPaintEngine::DirtyPen) {
		_pen = state.pen();
	}
}

void RecordEngine::drawPath(const QPainterPath &path) {
	add(path.controlPointRect(), _pen.style() != Qt::NoPen);
}

void RecordEngine::drawPolygon(
		const QPointF *points,
		int count,
		PolygonDrawMode mode) {
	if (count <= 0) {
		return;
	}
	auto from = points[0];
	auto till = points[0];
	for (auto i = 1; i != count; ++i) {
		from = QPointF(
			std::min(from.x(), points[i].x()),
			std::min(from.y(), points[i].y()));
		till = QPointF(
			std::max(till.x(), points[i].x()),
			std::max(till.y(), points[i].y()));
	}
	add(QRectF(from, till), _pen.style() != Qt::NoPen);
}

void RecordEngine::drawPixmap(
		const QRectF &r,
		const QPixmap &pixmap,
		const QRectF &source) {
	add(r, false);
}

void RecordEngine::drawImage(
		const QRectF &r,
		const QImage &image,
		const QRectF &source,
		Qt::ImageConversionFlags flags) {
	add(r, false);
	if (!_images) {
		return;
	}
	try {
		_images->push_back(image.cacheKey());
	} catch (const std::bad_alloc &) {
		*_failed = true;
	}
}

void RecordEngine::drawTextItem(const QPointF &p, const QTextItem &item) {
	add(QRectF(
		p.x(),
		p.y() - item.ascent(),
		item.width(),
		item.ascent() + item.descent()), false);
	if (!_meter || _meter->exhausted) {
		return;
	} else if (crl::now() > _meter->deadline) {
		_meter->exhausted = _meter->late = true;
		return;
	}
	try {
		if (!MeasureItem(*_meter, _transform, p, item)) {
			_meter->exhausted = true;
		}
	} catch (const std::bad_alloc &) {
		_meter->exhausted = true;
		*_failed = true;
	}
}

QPaintEngine::Type RecordEngine::type() const {
	return QPaintEngine::User;
}

QRectF RecordEngine::bounds() const {
	return _bounds;
}

void RecordEngine::add(const QRectF &rect, bool stroked) {
	const auto width = _pen.isCosmetic() ? 0. : _pen.widthF();
	const auto reach = stroked
		? StrokeReach(width, _pen.miterLimit())
		: 0.;
	const auto cosmetic = (stroked && _pen.isCosmetic()) ? 1. : 0.;
	_bounds |= Grown(_transform.mapRect(Grown(rect, reach)), cosmetic);
}

RecordDevice::RecordDevice(
	QSize size,
	std::vector<qint64> *images,
	bool *failed,
	TextMeter *meter)
: _size(size)
, _engine(images, failed, meter) {
}

RecordDevice::~RecordDevice() = default;

QPaintEngine *RecordDevice::paintEngine() const {
	return &_engine;
}

QRectF RecordDevice::bounds() const {
	return _engine.bounds();
}

int RecordDevice::metric(PaintDeviceMetric metric) const {
	const auto dpi = ImageDpi();
	switch (metric) {
	case PdmWidth: return _size.width();
	case PdmHeight: return _size.height();
	case PdmWidthMM: return int(std::lround(_size.width() * 25.4 / dpi));
	case PdmHeightMM: return int(std::lround(_size.height() * 25.4 / dpi));
	case PdmNumColors: return 0;
	case PdmDepth: return 32;
	case PdmDpiX:
	case PdmDpiY:
	case PdmPhysicalDpiX:
	case PdmPhysicalDpiY: return dpi;
	default: break;
	}
	return QPaintDevice::metric(metric);
}

PageRecording::PageRecording(
	QSize device,
	float64 scale,
	PageTexts &texts,
	crl::time deadline)
: _texts(texts)
, _deadline(deadline)
, _record(std::make_unique<PageRecord>()) {
	_record->device = device;
	_record->scale = scale;
	_root = std::make_unique<RecordDevice>(
		device,
		&_record->resources,
		&_failed,
		nullptr);
	_stack.push_back({ .support = QRect(QPoint(), device) });
}

PageRecording::~PageRecording() = default;

QPaintDevice &PageRecording::root() {
	return *_root;
}

std::unique_ptr<QPaintDevice> PageRecording::layerDevice(QSize size) {
	return std::make_unique<RecordDevice>(
		size,
		&_record->resources,
		&_failed,
		nullptr);
}

void PageRecording::begin(const QTransform &world, bool hidden) {
	close();
	const auto &top = _stack.back();
	_record->ops.push_back({
		.world = {
			world.m11(),
			world.m12(),
			world.m21(),
			world.m22(),
			world.dx(),
			world.dy(),
		},
		.support = top.support,
		.parent = top.op,
		.layer = top.layer,
		.mask = top.mask,
		.resources = int(_record->resources.size()),
		.flags = uint16(PageOp::Pending | (hidden ? PageOp::Hidden : 0)),
	});
}

void PageRecording::push() {
	none();
	const auto top = _stack.back();
	_stack.push_back({
		.op = int(_record->ops.size()) - 1,
		.layer = top.layer,
		.mask = top.mask,
		.support = top.support,
		.covered = top.covered,
	});
}

void PageRecording::pop() {
	if (_stack.size() > 1) {
		_stack.pop_back();
	}
}

void PageRecording::none() {
	current().flags &= ~PageOp::Pending;
}

void PageRecording::clip(const QTransform &world, const PageClip &clip) {
	auto &op = current();
	auto &top = _stack.back();
	op.flags &= ~PageOp::Pending;
	if (top.layer >= 0) {
		return;
	}
	const auto device = world.mapRect(clip.rect);
	const auto finite = FiniteBounds(device);
	top.support &= finite ? Snap(device) : top.support;
	top.covered |= clip.covers;
	const auto cut = KeepsAxes(world) ? clip.cut : PageCut::Whole;
	if ((cut == PageCut::Free) || top.support.isEmpty()) {
		return;
	}
	const auto [above, below] = Bands(world, clip.corners);
	op.flags |= uint16(PageOp::Mask | (clip.fixed ? PageOp::Fixed : 0));
	op.cut = cut;
	op.whole = Snap(finite
		? Grown(device, kWholeMargin)
		: QRectF(
			-kMostCoordinate,
			-kMostCoordinate,
			2 * kMostCoordinate,
			2 * kMostCoordinate));
	op.top = above;
	op.bottom = below;
	top.mask = int(_record->ops.size()) - 1;
}

void PageRecording::allocate(const QRect &area) {
	auto &op = current();
	auto &top = _stack.back();
	op.area = area;
	op.flags = (op.flags | PageOp::Layer) & ~PageOp::Pending;
	if (top.layer < 0) {
		op.write = area & top.support;
		top.layer = int(_record->ops.size()) - 1;
	}
}

void PageRecording::shape(const QTransform &world, const PageShape &shape) {
	auto &op = current();
	op.flags = (op.flags | PageOp::Drawn) & ~PageOp::Pending;
	if (op.layer >= 0) {
		return;
	}
	const auto device = Grown(world.mapRect(shape.rect), shape.support);
	const auto bounded = !shape.within.isNull();
	const auto within = bounded ? world.mapRect(shape.within) : QRectF();
	const auto cut = KeepsAxes(world)
		? FetchCut(
			shape.cut,
			shape.fetch,
			device,
			_record->device,
			(op.mask >= 0) || _stack.back().covered)
		: PageCut::Whole;
	auto whole = device;
	if (!shape.outline.isNull()) {
		whole |= Grown(world.mapRect(shape.outline), shape.support);
	}
	if ((cut == PageCut::Whole) && !shape.extent.isNull()) {
		whole |= world.mapRect(shape.extent);
	}
	if (!FiniteBounds(device)
		|| !FiniteBounds(whole)
		|| (bounded && !FiniteBounds(within))) {
		unknown(op);
		return;
	}
	auto stored = Snap(device);
	if (bounded) {
		stored &= Snap(within);
	}
	const auto edges = (cut == PageCut::Banded)
		? std::make_pair(kEdgeBand, kEdgeBand)
		: std::make_pair(0, 0);
	const auto [above, below] = (cut == PageCut::Whole)
		? std::make_pair(0, 0)
		: (shape.cut == PageCut::Free)
		? edges
		: Bands(world, shape.corners);
	store(op, stored, cut, whole, above, below);
	if (shape.fixed) {
		op.flags |= PageOp::Fixed;
	}
}

void PageRecording::write(
		const QRectF &device,
		PageCut cut,
		const QRectF &whole) {
	auto &op = current();
	op.flags = (op.flags | PageOp::Drawn) & ~PageOp::Pending;
	if ((op.layer >= 0) || device.isNull()) {
		return;
	} else if (!FiniteBounds(device) || !FiniteBounds(whole)) {
		unknown(op);
		return;
	}
	store(op, Snap(device), cut, whole, 0, 0);
}

void PageRecording::backdrop(
		const QRect &read,
		const QTransform &world,
		const QRectF &rect,
		std::optional<PageCorners> corners) {
	auto &op = current();
	op.flags = (op.flags | PageOp::Drawn | PageOp::Reads)
		& ~PageOp::Pending;
	if (op.layer >= 0) {
		return;
	}
	op.read = read;
	const auto device = world.mapRect(rect);
	if (!FiniteBounds(device)) {
		store(op, read, PageCut::Whole, QRectF(read), 0, 0);
		return;
	}
	const auto cut = !KeepsAxes(world)
		? PageCut::Whole
		: corners
		? PageCut::Rounded
		: PageCut::Free;
	const auto [above, below] = corners
		? Bands(world, *corners)
		: std::make_pair(0, 0);
	store(op, Snap(device) & read, cut, device, above, below);
}

void PageRecording::resource(qint64 key) {
	_record->resources.push_back(key);
}

void PageRecording::refuse() {
	auto &op = current();
	op.flags = (op.flags | PageOp::Refused) & ~PageOp::Pending;
}

void PageRecording::unusable() {
	_unrecordable = true;
}

void PageRecording::text(
		QPainter &p,
		const QtFont &font,
		const twlite::Command &command,
		const QString &text,
		const std::vector<EmojiCell> &cells,
		float64 stretch,
		const EmojiAccount &account) {
	auto &op = current();
	op.flags = (op.flags | PageOp::Drawn) & ~PageOp::Pending;
	if ((op.layer >= 0) && cells.empty()) {
		return;
	}
	const auto world = p.combinedTransform();
	const auto linear = QTransform(
		world.m11(),
		world.m12(),
		world.m21(),
		world.m22(),
		0.,
		0.);
	const auto &ink = measure(font, command, text, cells, linear);
	const auto size = float64(font.font.pixelSize());
	const auto drawn = world.mapRect(ink.rect)
		| ink.cached.translated(world.dx(), world.dy());
	if ((op.layer < 0) && !ink.known) {
		unknown(op);
	} else if ((op.layer < 0) && !drawn.isNull()) {
		const auto device = Grown(drawn, kHintedGlyphMargin);
		const auto axis = std::max(
			std::abs(world.m11()),
			std::abs(world.m22()));
		const auto outline = (size * axis <= kMaxCutGlyphSide)
			&& (device.height() <= kMaxCutInk);
		const auto cuttable = KeepsAxes(world)
			&& ink.emoji.empty()
			&& (!ink.outlined || outline);
		write(device, cuttable ? PageCut::Free : PageCut::Whole, device);
	}
	const auto side = EmojiAdvance(size) * stretch;
	for (const auto &[x, emoji] : ink.emoji) {
		PaintEmoji(p, emoji, EmojiBox(x, size), side, account);
	}
}

bool PageRecording::failed() const {
	return _failed;
}

bool PageRecording::unrecordable() const {
	return _unrecordable && !_exhausted;
}

std::unique_ptr<PageRecord> PageRecording::finish() {
	close();
	if (_exhausted || _unrecordable || _failed) {
		return nullptr;
	}
	auto &record = *_record;
	for (auto i = 0, count = int(record.ops.size()); i != count; ++i) {
		auto &op = record.ops[i];
		if (op.flags & PageOp::Pending) {
			op.flags = (op.flags & ~PageOp::Pending) | PageOp::Unknown;
		}
		if ((op.layer >= 0) || (op.flags & PageOp::Hidden)) {
			continue;
		} else if (op.flags & PageOp::Unknown) {
			op.write = op.support;
		}
		if (op.flags & PageOp::Reads) {
			record.effects.push_back(i);
		}
		const auto reacts = (op.cut != PageCut::Free)
			|| (op.mask >= 0)
			|| (op.flags & (PageOp::Reads | PageOp::Unknown | PageOp::Mask));
		if (reacts) {
			record.reactive.push_back(i);
		}
	}
	return std::move(_record);
}

PageOp &PageRecording::current() {
	return _record->ops.back();
}

const PageTexts::Ink &PageRecording::measure(
		const QtFont &font,
		const twlite::Command &command,
		const QString &text,
		const std::vector<EmojiCell> &cells,
		const QTransform &linear) {
	auto key = PageTexts::Key{
		.font = command.font,
		.linear = LinearKey(linear),
		.text = command.text,
	};
	const auto i = _texts.inks.find(key);
	if (i != end(_texts.inks)) {
		i->second.used = true;
		return i->second;
	}
	if (!_glyphs) {
		_glyphs = std::make_unique<PageGlyphs>();
	}
	auto meter = TextMeter{
		.deadline = _deadline,
		.linear = linear,
		.shapes = _glyphs.get(),
	};
	auto ink = PageTexts::Ink{ .used = true };
	{
		auto device = RecordDevice(QSize(1, 1), nullptr, &_failed, &meter);
		auto painter = QPainter(&device);
		PrepareHints(painter);
		painter.setFont(font.font);
		painter.setPen(Qt::black);
		if (cells.empty()) {
			painter.drawText(QPointF(), text);
		} else {
			const auto size = float64(font.font.pixelSize());
			const auto add = [&](
					float64 x,
					const QString &piece,
					EmojiPtr emoji) {
				if (!emoji) {
					if (!meter.exhausted) {
						painter.drawText(QPointF(x, 0.), piece);
					}
				} else {
					ink.rect |= EmojiBox(x, size);
					ink.emoji.emplace_back(x, emoji);
				}
			};
			WalkTextWithEmoji(font.metrics, text, cells, size, add);
		}
		painter.end();
		ink.rect |= device.bounds() | meter.ink;
	}
	ink.cached = meter.cached;
	ink.known = !meter.exhausted;
	ink.outlined = meter.outlined;
	if (meter.late || _failed) {
		_scratch = std::move(ink);
		return _scratch;
	}
	return _texts.inks.emplace(std::move(key), std::move(ink)).first->second;
}

void PageRecording::store(
		PageOp &op,
		const QRect &stored,
		PageCut cut,
		const QRectF &whole,
		int top,
		int bottom) {
	op.write |= stored & op.support;
	if (cut == PageCut::Free) {
		return;
	}
	op.cut = std::max(op.cut, cut);
	op.whole |= Snap(Grown(whole, kWholeMargin));
	op.top = std::max(op.top, top);
	op.bottom = std::max(op.bottom, bottom);
}

void PageRecording::unknown(PageOp &op) {
	op.flags |= PageOp::Unknown;
}

void PageRecording::close() {
	if (!_record->ops.empty()) {
		auto &op = _record->ops.back();
		op.resourceCount = int(_record->resources.size()) - op.resources;
	}
	if (_record->resources.size() > kMaxResources) {
		_exhausted = true;
	}
}

PagePrepared PreparePage(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		crl::time started,
		PageTexts &texts) {
	using Outcome = PagePrepared::Outcome;
	try {
		auto recording = PageRecording(
			device,
			scale,
			texts,
			started + kMaxRecordTime);
		auto recorded = RecordPage(list, backend, scale, started, recording);
		if (recorded.recorded) {
			auto record = recording.finish();
			if (record) {
				return {
					.record = std::move(record),
					.outcome = Outcome::Recorded,
				};
			}
			return {
				.outcome = (recording.failed()
					? Outcome::Failed
					: recording.unrecordable()
					? Outcome::Unrecordable
					: Outcome::Exhausted),
			};
		} else if (recorded.expired) {
			return { .outcome = Outcome::Exhausted };
		} else if (recording.failed()
			|| recorded.limit.isEmpty()
			|| (recorded.limit == OutOfMemoryLimit())) {
			return { .outcome = Outcome::Failed };
		}
		return {
			.limit = std::move(recorded.limit),
			.outcome = Outcome::Refused,
		};
	} catch (const std::bad_alloc &) {
		return { .outcome = Outcome::Failed };
	}
}

void TrimPageTexts(PageTexts &texts) {
	for (auto i = begin(texts.inks); i != end(texts.inks);) {
		if (std::exchange(i->second.used, false)) {
			++i;
		} else {
			i = texts.inks.erase(i);
		}
	}
}

uint64 PageInputDigest(const twlite::DisplayList &list) {
	auto result = Digest();
	result.mix(list.size());
	for (const auto &command : list) {
		result.mix(uint64(command.kind)
			| (uint64(command.has_clip) << 8)
			| (uint64(command.hidden) << 9)
			| (uint64(command.inset) << 10)
			| (uint64(!command.path) << 11)
			| (uint64(!command.filter) << 12));
		const auto ids = std::array{
			command.font,
			command.image,
			command.canvas,
		};
		for (const auto id : ids) {
			result.mix(uint64(uint32(id)));
		}
		result.mix(command.key);
		MixShown(result, command.color);
		MixFloats(result, std::bit_cast<std::array<float, 4>>(command.rect));
		MixFloats(result, std::bit_cast<std::array<float, 8>>(command.radii));
		MixFloats(result, std::bit_cast<std::array<float, 4>>(command.clip));
		MixFloats(result, command.matrix);
		MixFloats(result, std::array{
			command.width,
			command.x,
			command.y,
			command.ax,
			command.ay,
			command.bx,
			command.by,
			command.opacity,
		});
		MixBytes(result, command.text);
		MixStops(result, command.stops);
		if (const auto path = command.path.get()) {
			MixPath(result, *path);
		}
		if (const auto filters = command.filter.get()) {
			MixFilters(result, *filters);
		}
	}
	return result.value;
}

PageCut PathCut(const QPainterPath &path) {
	const auto straight = [](QPointF a, QPointF b) {
		return (a.x() == b.x()) || (a.y() == b.y());
	};
	auto start = QPointF();
	auto last = QPointF();
	for (auto i = 0, count = path.elementCount(); i != count; ++i) {
		const auto &element = path.elementAt(i);
		const auto point = QPointF(element.x, element.y);
		if (element.isMoveTo()) {
			if (i && !straight(last, start)) {
				return PageCut::Whole;
			}
			start = point;
		} else if (!element.isLineTo() || !straight(last, point)) {
			return PageCut::Whole;
		}
		last = point;
	}
	return straight(last, start) ? PageCut::Free : PageCut::Whole;
}

PageShape RoundedShape(
		const QRectF &rect,
		std::optional<PageCorners> corners) {
	return {
		.rect = rect,
		.cut = corners ? PageCut::Rounded : PageCut::Free,
		.corners = corners.value_or(PageCorners()),
	};
}

PageShape FillShape(
		const QRectF &rect,
		const QRectF &clip,
		std::optional<PageCorners> corners,
		PageFetch fetch) {
	if (!corners) {
		return { .rect = rect.intersected(clip), .fetch = fetch };
	}
	const auto within = clip.contains(rect) ? QRectF() : clip;
	return {
		.rect = rect,
		.cut = PageCut::Rounded,
		.within = within,
		.extent = within,
		.corners = *corners,
		.fetch = fetch,
	};
}

PageShape PathShape(const QPainterPath &path, PageFetch fetch) {
	const auto cut = PathCut(path);
	const auto fetched = (fetch != PageFetch::Exact) && !SingleRect(path);
	return {
		.rect = path.controlPointRect(),
		.cut = ((cut == PageCut::Free) && fetched) ? PageCut::Whole : cut,
		.fetch = fetch,
	};
}

PageFetch BrushFetch(const QBrush &brush, const QTransform &world) {
	const auto gradient = brush.gradient();
	if (!gradient) {
		return PageFetch::Exact;
	} else if ((gradient->type() == QGradient::LinearGradient)
		&& (gradient->coordinateMode() == QGradient::LogicalMode)
		&& brush.transform().isIdentity()
		&& KeepsAxes(world)) {
		const auto linear = static_cast<const QLinearGradient*>(gradient);
		if (linear->start().x() == linear->finalStop().x()) {
			return PageFetch::Exact;
		}
	}
	return brush.isOpaque() ? PageFetch::Opaque : PageFetch::Translucent;
}

PageShape ImageShape(
		const QTransform &world,
		const QRectF &target,
		const QRectF &base,
		QSize size,
		std::optional<PageCorners> corners) {
	const auto native = NativeBlit(world, target, size);
	if (corners) {
		return {
			.rect = base,
			.cut = native ? PageCut::Rounded : PageCut::Whole,
			.within = target,
			.extent = target,
			.corners = *corners,
		};
	}
	const auto clipped = base.contains(target) ? QRectF() : base;
	return {
		.rect = target,
		.cut = native ? PageCut::Free : PageCut::Whole,
		.within = clipped,
		.extent = clipped,
	};
}

} // namespace Tgw

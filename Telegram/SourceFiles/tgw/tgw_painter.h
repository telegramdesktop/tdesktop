/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/src/display_list.h"

#include <QtCore/QString>
#include <QtGui/QImage>

namespace Tgw {

class PageRecording;
class QtBackend;
struct PagePatch;

inline constexpr auto kMaxRasterTime = crl::time(1000);
inline constexpr auto kMaxRecordTime = kMaxRasterTime / 2;
inline constexpr auto kDeadlineStride = std::size_t(1024);
inline constexpr auto kMaxPagePixels = int64(128 * 1024 * 1024) / 4;
inline constexpr auto kContourReach = 1024.;
inline constexpr auto kTrimReach = kContourReach / 2.;

class PaintAllowance final {
public:
	explicit PaintAllowance(int64 budget = 1);

	[[nodiscard]] bool chargeElements(int64 count);
	[[nodiscard]] bool chargeStops(int64 count);
	[[nodiscard]] bool chargeFill(
		const QPainter &painter,
		const QPainterPath &path,
		const QBrush &brush);
	[[nodiscard]] bool chargeStroke(
		const QPainter &painter,
		const QPainterPath &path,
		const QPen &pen);
	[[nodiscard]] bool strokeDashes(
		QPainter &painter,
		const QPainterPath &path,
		const QPen &pen,
		std::vector<float64> dashes,
		float64 offset,
		QRectF *footprint = nullptr);
	[[nodiscard]] const QString &exceeded() const;

private:
	[[nodiscard]] bool chargeShape(
		const QPainterPath &path,
		const QTransform &device,
		QSize size,
		const QPen *pen,
		Qt::BrushStyle style);
	[[nodiscard]] bool charge(float64 edges, float64 work);
	[[nodiscard]] bool exceed(QString reason);

	int64 _elements = 0;
	int64 _maxEdges = 0;
	int64 _edges = 0;
	int64 _maxWork = 0;
	int64 _work = 0;
	int64 _maxDashSteps = 0;
	int64 _dashSteps = 0;
	int64 _flattenBytes = 0;
	QString _exceeded;

};

void PrepareHints(QPainter &painter);
[[nodiscard]] bool Finite(QPointF point);
[[nodiscard]] bool Finite(const QTransform &transform);
[[nodiscard]] QBrush GradientBrush(
	QGradient &gradient,
	const std::vector<twlite::Stop> &stops,
	bool reversed);
[[nodiscard]] QBrush LinearBrush(
	QPointF from,
	QPointF to,
	const std::vector<twlite::Stop> &stops);
[[nodiscard]] QBrush ConicBrush(
	QPointF centre,
	float64 from,
	const std::vector<twlite::Stop> &stops);
[[nodiscard]] QPainterPath VectorPath(
	const std::vector<twlite::Path::Op> &ops,
	const std::vector<float> &points,
	bool evenodd);
[[nodiscard]] Qt::PenCapStyle PathCap(int cap);
[[nodiscard]] Qt::PenJoinStyle PathJoin(int join);
[[nodiscard]] std::vector<float64> DashPattern(
	const std::vector<float> &dashes);
[[nodiscard]] float64 StrokeReach(float64 width, float64 miterLimit);
[[nodiscard]] int StackRadius(float64 sigma);
[[nodiscard]] QImage ShadowFromCoverage(QImage mask, int radius, QRgb color);
[[nodiscard]] QString PaintLimit(const QString &what, int64 max);
[[nodiscard]] QString OutOfMemoryLimit();
[[nodiscard]] bool KeepsAxes(const QTransform &transform);
[[nodiscard]] bool FiniteRect(const twlite::Rect &rect);
[[nodiscard]] bool Structural(twlite::Cmd kind);
[[nodiscard]] std::pair<int, int> TrimWindow(int top, int bottom);

struct PaintedFrame {
	QImage image;
	QString limit;
};

struct PagePaint {
	PageRecording *record = nullptr;
	const PagePatch *patch = nullptr;
};

[[nodiscard]] PaintedFrame PaintFrame(
	const twlite::DisplayList &list,
	QtBackend &backend,
	QSize deviceSize,
	float64 cssToDevice,
	crl::time started = crl::now(),
	Fn<QImage(const Fn<QImage()> &make)> acquire = nullptr,
	const PagePaint *page = nullptr);

struct RecordedPage {
	QString limit;
	bool recorded = false;
	bool expired = false;
};

[[nodiscard]] RecordedPage RecordPage(
	const twlite::DisplayList &list,
	QtBackend &backend,
	float64 cssToDevice,
	crl::time started,
	PageRecording &recording);

} // namespace Tgw

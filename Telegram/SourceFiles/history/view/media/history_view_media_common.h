/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/runtime_composer.h"
#include "ui/controls/ttl_media.h"

class DocumentData;
class PhotoData;
class Image;
class QPainter;

namespace HistoryView {
class Element;
} // namespace HistoryView

namespace Data {
class Media;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Media::Streaming {
struct ExpandDecision;
} // namespace Media::Streaming

namespace Ui {
class Show;
struct ChatPaintContext;
} // namespace Ui

namespace HistoryView {

class Media;

void PaintInterpolatedIcon(
	QPainter &p,
	const style::icon &a,
	const style::icon &b,
	float64 b_ratio,
	QRect rect);

[[nodiscard]] TimeId TtlMediaDestroyAt(not_null<HistoryItem*> item);

[[nodiscard]] std::unique_ptr<Ui::TtlCountdown> MakeTtlCountdown(
	not_null<HistoryItem*> item,
	Fn<void()> repaint);

struct TtlPaintState : RuntimeComponent<TtlPaintState, Element> {
	std::unique_ptr<Ui::TtlCountdown> countdown;
	QImage fireCache;
};

void PaintTtlLabel(
	QPainter &p,
	QPoint position,
	int outerWidth,
	not_null<HistoryItem*> item,
	const Ui::ChatPaintContext &context);

void PaintTtlSingleViewBadge(
	QPainter &p,
	QRect inner,
	not_null<HistoryItem*> item,
	const Ui::ChatPaintContext &context);
[[nodiscard]] std::unique_ptr<Media> CreateAttach(
	not_null<Element*> parent,
	DocumentData *document,
	PhotoData *photo);
[[nodiscard]] std::unique_ptr<Media> CreateAttach(
	not_null<Element*> parent,
	DocumentData *document,
	PhotoData *photo,
	const std::vector<std::unique_ptr<Data::Media>> &collage,
	const QString &webpageUrl);
[[nodiscard]] int UnitedLineHeight();

[[nodiscard]] inline QSize NonEmptySize(QSize size) {
	return QSize(std::max(size.width(), 1), std::max(size.height(), 1));
}

[[nodiscard]] inline QSize DownscaledSize(QSize size, QSize box) {
	return NonEmptySize(
		((size.width() > box.width() || size.height() > box.height())
			? size.scaled(box, Qt::KeepAspectRatio)
			: size));
}

[[nodiscard]] QImage PrepareWithBlurredBackground(
	QSize outer,
	::Media::Streaming::ExpandDecision resize,
	Image *large,
	Image *blurred);
[[nodiscard]] QImage PrepareWithBlurredBackground(
	QSize outer,
	::Media::Streaming::ExpandDecision resize,
	QImage large,
	QImage blurred);

[[nodiscard]] QSize CountDesiredMediaSize(QSize original);
[[nodiscard]] QSize CountMediaSize(QSize desired, int newWidth);
[[nodiscard]] QSize CountPhotoMediaSize(
	QSize desired,
	int newWidth,
	int maxWidth);

void ShowAgeVerificationRequired(
	std::shared_ptr<Ui::Show> show,
	not_null<Main::Session*> session,
	Fn<void()> reveal);

[[nodiscard]] ClickHandlerPtr MakePaidMediaLink(
	not_null<HistoryItem*> item);
[[nodiscard]] ClickHandlerPtr MakeSensitiveMediaLink(
	ClickHandlerPtr reveal,
	not_null<HistoryItem*> item);

} // namespace HistoryView

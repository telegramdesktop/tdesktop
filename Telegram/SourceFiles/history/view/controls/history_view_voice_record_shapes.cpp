/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_record_shapes.h"

#include "data/data_document.h"
#include "history/view/media/history_view_video_message_shape.h"
#include "lang/lang_keys.h"
#include "media/streaming/media_streaming_common.h"
#include "media/media_video_frames.h"
#include "settings/sections/settings_premium.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kSecondsPerMs = 0.001;

[[nodiscard]] QImage PaintShapedFrame(
		const RoundData &round,
		const QImage &frame,
		crl::time ms) {
	if (frame.isNull()) {
		return frame;
	}
	const auto ratio = frame.devicePixelRatio();
	auto result = QImage(frame.size(), QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	{
		auto p = QPainter(&result);
		PaintVideoMessageFrame(
			p,
			QRect(QPoint(), frame.size() / ratio),
			round,
			frame,
			{
				.size = frame.size(),
				.pts = std::max(ms, crl::time(0)),
				.secondsPerTick = kSecondsPerMs,
			});
	}
	return result;
}

} // namespace

void ShowRoundShapesPremiumToast(std::shared_ptr<ChatHelpers::Show> show) {
	::Settings::ShowPremiumPromoToast(
		std::move(show),
		tr::lng_record_shape_premium(
			tr::now,
			lt_link,
			tr::link(tr::bold(tr::lng_record_shape_premium_link(tr::now))),
			tr::marked),
		u"round_video_shapes"_q);
}

::Media::Streaming::RoundFrameShaper MakeRoundFrameShaper(
		const std::vector<Data::VideoMessageShapeChange> &changes,
		crl::time from,
		crl::time till) {
	const auto selected = till
		? Data::CutVideoMessageShapes(changes, from, till)
		: changes;
	if (selected.empty()) {
		return nullptr;
	}
	const auto round = std::make_shared<RoundData>();
	round->events = Data::VideoMessageShapeEvents(selected, 1);
	round->noncircle = true;
	const auto origin = till ? from : crl::time(0);
	return [=](const QImage &frame, crl::time ms) {
		return PaintShapedFrame(*round, frame, ms - origin);
	};
}

QImage ShapeRoundFrame(
		const ::Media::Streaming::RoundFrameShaper &shaper,
		const ::Media::Streaming::FrameWithInfo &frame) {
	if (!shaper) {
		return frame.image;
	}
	const auto seconds = (frame.pts == ::Media::kTimeUnknown)
		? 0.
		: (frame.pts * frame.secondsPerTick);
	return shaper(frame.image, crl::time(base::SafeRound(seconds * 1000.)));
}

void ExtractTrimPreviewFrame(
		std::shared_ptr<RoundTrimPreview> preview,
		base::weak_ptr<base::has_weak_ptr> weak,
		not_null<rpl::event_stream<>*> repaints,
		QByteArray content) {
	const auto position = preview->position;
	const auto keptTill = preview->keptTill;
	const auto generation = preview->generation;
	preview->extracting = true;
	crl::async([=, shaper = preview->shaper] {
		auto frame = RoundTrimFrame{ .shaper = shaper };
		frame.image = ::Media::Video::ExtractFrame(
			{},
			content,
			position,
			{},
			keptTill,
			&frame.time);
		crl::on_main(weak, [=, frame = std::move(frame)]() mutable {
			preview->extracting = false;
			const auto current = (preview->generation == generation);
			if (current && !frame.image.isNull()) {
				preview->frame = std::move(frame);
				repaints->fire({});
			}
			if (!current
				|| (preview->position != position)
				|| (preview->keptTill != keptTill)) {
				ExtractTrimPreviewFrame(preview, weak, repaints, content);
			}
		});
	});
}

} // namespace HistoryView::Controls

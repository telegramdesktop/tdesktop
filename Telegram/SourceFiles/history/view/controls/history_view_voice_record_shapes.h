/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_document_shapes.h"
#include "media/streaming/media_streaming_round_preview.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Media::Streaming {
struct FrameWithInfo;
} // namespace Media::Streaming

namespace HistoryView::Controls {

struct RoundTrimFrame {
	QImage image;
	crl::time time = 0;
	::Media::Streaming::RoundFrameShaper shaper;
};

struct RoundTrimPreview {
	bool frozen = false;
	crl::time keptTill = 0;
	RoundTrimFrame frame;
	::Media::Streaming::RoundFrameShaper shaper;
	bool extracting = false;
	crl::time position = 0;
	int generation = 0;
};

void ShowRoundShapesPremiumToast(std::shared_ptr<ChatHelpers::Show> show);

[[nodiscard]] ::Media::Streaming::RoundFrameShaper MakeRoundFrameShaper(
	const std::vector<Data::VideoMessageShapeChange> &changes,
	crl::time from = 0,
	crl::time till = 0);
[[nodiscard]] QImage ShapeRoundFrame(
	const ::Media::Streaming::RoundFrameShaper &shaper,
	const ::Media::Streaming::FrameWithInfo &frame);
void ExtractTrimPreviewFrame(
	std::shared_ptr<RoundTrimPreview> preview,
	base::weak_ptr<base::has_weak_ptr> weak,
	not_null<rpl::event_stream<>*> repaints,
	QByteArray content);

} // namespace HistoryView::Controls

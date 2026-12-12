/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_record_cut.h"

#include "media/media_video_encode.h"
#include "ui/controls/round_video_recorder.h"

namespace HistoryView::Controls {

void VoiceRecordCut::resume(
		Ui::RoundVideoRecorder *recorder,
		const Ui::RoundVideoResult &data,
		Fn<bool()> resumable,
		Fn<void(std::optional<Ui::RoundVideoResult>)> done) {
	const auto source = _source = data.videoSource;
	if (!source) {
		done(std::nullopt);
		return;
	}
	_pending = true;
	recorder->cut({
		.video = data,
		.from = source->from,
		.till = source->till,
	}, [=, weak = base::make_weak(this)](Ui::RoundVideoResult prefix) {
		crl::on_main(weak, [=, prefix = std::move(prefix)]() mutable {
			if (!_pending || (_source != source)) {
				return;
			}
			_pending = false;
			if (!prefix.content.isEmpty() && resumable()) {
				done(std::move(prefix));
			}
		});
	});
}

void VoiceRecordCut::cancel() {
	_pending = false;
}

bool VoiceRecordCut::pending() const {
	return _pending;
}

bool VoiceRecordCut::resumed(
		const std::shared_ptr<Media::Encode::VideoSource> &source) const {
	return _source && (_source == source);
}

} // namespace HistoryView::Controls

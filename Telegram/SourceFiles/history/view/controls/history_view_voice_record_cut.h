/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"

namespace Media::Encode {
struct VideoSource;
} // namespace Media::Encode

namespace Ui {
struct RoundVideoResult;
class RoundVideoRecorder;
} // namespace Ui

namespace HistoryView::Controls {

class VoiceRecordCut final : public base::has_weak_ptr {
public:
	void resume(
		Ui::RoundVideoRecorder *recorder,
		const Ui::RoundVideoResult &data,
		Fn<bool()> resumable,
		Fn<void(std::optional<Ui::RoundVideoResult>)> done);
	void cancel();
	[[nodiscard]] bool pending() const;
	[[nodiscard]] bool resumed(
		const std::shared_ptr<Media::Encode::VideoSource> &source) const;

private:
	std::shared_ptr<Media::Encode::VideoSource> _source;
	bool _pending = false;

};

} // namespace HistoryView::Controls

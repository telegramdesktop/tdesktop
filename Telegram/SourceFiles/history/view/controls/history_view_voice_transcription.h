/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

struct HistoryTranscription;

namespace Speech {
class Recognizer;
} // namespace Speech

namespace HistoryView::Controls {

class VoiceLiveText;

[[nodiscard]] Fn<rpl::producer<HistoryTranscription>()> VoiceTranscription(
	std::shared_ptr<Speech::Recognizer> recognizer,
	const VoiceLiveText *liveText);

} // namespace HistoryView::Controls

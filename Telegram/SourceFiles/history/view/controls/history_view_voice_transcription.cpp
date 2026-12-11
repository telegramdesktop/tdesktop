/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_transcription.h"

#include "base/timer.h"
#include "history/history_item_transcription.h"
#include "history/view/controls/history_view_voice_live_text.h"
#include "speech/speech_recognizer.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kTimeout = crl::time(2500);

[[nodiscard]] bool Current(
		not_null<const Speech::Recognizer*> recognizer,
		crl::time stopped) {
	return (recognizer->stoppedAt() == stopped);
}

[[nodiscard]] bool Pending(
		not_null<const Speech::Recognizer*> recognizer,
		crl::time stopped) {
	return Current(recognizer, stopped)
		&& !recognizer->finished()
		&& !recognizer->overflowed()
		&& (recognizer->state() == Speech::Recognizer::State::Listening);
}

[[nodiscard]] HistoryTranscription Result(
		not_null<const Speech::Recognizer*> recognizer,
		const VoiceLiveText::Dictation &dictation,
		crl::time stopped) {
	const auto ready = Current(recognizer, stopped)
		&& recognizer->finished()
		&& (recognizer->finishedAt() <= stopped + kTimeout);
	return ready
		? ComposeTranscription(dictation, recognizer)
		: HistoryTranscription();
}

[[nodiscard]] rpl::producer<HistoryTranscription> Resolve(
		std::shared_ptr<Speech::Recognizer> recognizer,
		VoiceLiveText::Dictation dictation) {
	recognizer->stop();
	const auto raw = recognizer.get();
	const auto stopped = raw->stoppedAt();
	const auto left = stopped + kTimeout - crl::now();
	if (left <= 0 || !Pending(raw, stopped)) {
		return rpl::single(Result(raw, dictation, stopped));
	}
	struct State {
		HistoryTranscription result;
		rpl::variable<bool> settled;
		rpl::lifetime lifetime;
	};
	const auto state = std::make_shared<State>();
	const auto that = state.get();
	const auto timer = that->lifetime.make_state<base::Timer>([=] {
		that->result = Result(recognizer.get(), dictation, stopped);
		that->lifetime.destroy();
		that->settled.force_assign(true);
	});
	raw->updates() | rpl::filter([=] {
		return !Pending(raw, stopped);
	}) | rpl::on_next([=] {
		timer->callOnce(0);
	}, that->lifetime);
	timer->callOnce(left, Qt::PreciseTimer);
	return rpl::deferred([=] {
		return state->settled.value();
	}) | rpl::filter(
		rpl::mappers::_1
	) | rpl::map([=](bool) {
		return state->result;
	});
}

} // namespace

Fn<rpl::producer<HistoryTranscription>()> VoiceTranscription(
		std::shared_ptr<Speech::Recognizer> recognizer,
		const VoiceLiveText *liveText) {
	auto snapshot = (recognizer && liveText)
		? liveText->dictation()
		: std::nullopt;
	if (!snapshot) {
		return [] { return rpl::producer<HistoryTranscription>(); };
	}
	return [=, dictation = std::move(*snapshot)] {
		return Resolve(recognizer, dictation);
	};
}

} // namespace HistoryView::Controls

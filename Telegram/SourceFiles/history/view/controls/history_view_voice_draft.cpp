/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_draft.h"

#include "chat_helpers/compose/compose_show.h"
#include "data/data_peer.h"
#include "history/view/controls/history_view_voice_live_text.h"
#include "history/view/controls/history_view_voice_record_bar.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "media/audio/media_audio_capture.h"
#include "speech/speech_recognizer.h"
#include "window/section_widget.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kSaveEditsDelay = crl::time(500);

} // namespace

VoiceDraft::VoiceDraft(
	not_null<Main::Session*> session,
	Storage::VoiceDraftId id,
	Fn<void()> changed)
: _session(session)
, _id(id) {
	auto &drafts = _session->local().voiceDrafts();
	drafts.cleared() | rpl::on_next([=](Storage::VoiceDraftId id) {
		if (id.peer == _id.peer && (!id.key || id.key == _id.key)) {
			_cleared = true;
		}
	}, _lifetime);
	drafts.changes(
	) | rpl::on_next([=](Storage::VoiceDraftId id) {
		if (_file && id == _id && !_saving && !_audioChanged) {
			crl::on_main(this, changed);
		}
	}, _lifetime);
}

void VoiceDraft::read(Fn<void(Storage::VoiceDraft)> done) {
	auto &drafts = _session->local().voiceDrafts();
	drafts.read(
		_id,
		crl::guard(this, [=](Storage::VoiceDraft draft) {
			_file = draft.file;
			_hadLiveText = draft.options.liveText;
			_editedText = draft.options.editedText;
			done(std::move(draft));
		}));
}

bool VoiceDraft::matches(PeerId peer, Data::DraftKey key) const {
	return (_id.peer == peer) && (_id.key == key);
}

bool VoiceDraft::cleared() const {
	return _cleared;
}

bool VoiceDraft::saving() const {
	return _saving;
}

void VoiceDraft::watchEdits(
		not_null<VoiceLiveText*> liveText,
		Fn<void()> save) {
	_saveEdits.setCallback(std::move(save));
	liveText->edits() | rpl::on_next([=] {
		_saveEdits.callOnce(kSaveEditsDelay);
	}, _lifetime);
}

bool VoiceDraft::editsPending() const {
	return _saveEdits.isActive();
}

void VoiceDraft::saveText(
		Storage::VoiceDraftOptions &options,
		const VoiceLiveText *liveText) {
	_saveEdits.cancel();
	if (liveText) {
		_hadLiveText = true;
		_editedText = liveText->editedText();
	}
	options.liveText = _hadLiveText;
	options.editedText = _editedText;
}

bool VoiceDraft::canDetach() const {
	return !_cleared
		&& !_saving
		&& (_session->local().voiceDrafts().file(_id) == _file);
}

void VoiceDraft::detach(
		bool once,
		const VoiceLiveText *liveText,
		Fn<void(Storage::VoiceDraft&)> capture,
		Fn<void(bool)> done) {
	auto draft = Storage::VoiceDraft{ .file = _file };
	draft.options.once = once;
	saveText(draft.options, liveText);
	const auto file = _session->local().voiceDrafts().write(
		_id,
		draft,
		std::move(done),
		std::move(capture));
	Assert(file != 0);
}

bool VoiceDraft::save(
		const Ui::RoundVideoResult &data,
		Storage::VoiceDraftOptions options,
		const VoiceLiveText *liveText,
		bool audioChanged,
		Fn<void(bool)> done) {
	auto &drafts = _session->local().voiceDrafts();
	saveText(options, liveText);
	if (!audioChanged && !_audioChanged) {
		const auto saving = std::exchange(_saving, true);
		const auto result = drafts.update(_id, _file, options);
		_saving = saving;
		return result;
	}
	const auto draft = Storage::VoiceDraft{
		.bytes = data.content,
		.waveform = data.waveform,
		.duration = data.duration,
		.options = options,
		.file = _file,
	};
	const auto previous = _file;
	const auto finished = crl::guard(this, [=](bool ok) {
		_saving = false;
		if (!ok) {
			_file = previous;
			_audioChanged = true;
		}
		done(ok);
	});
	const auto file = drafts.write(_id, draft, finished);
	_audioChanged = !file;
	if (file) {
		_file = file;
		_saving = true;
	}
	return file != 0;
}

Fn<void()> VoiceDraft::clearCallback() const {
	if (!_file) {
		return nullptr;
	}
	const auto session = _session;
	const auto id = _id;
	const auto file = _file;
	return crl::guard(session.get(), [=] {
		auto &drafts = session->local().voiceDrafts();
		if (drafts.file(id) == file) {
			drafts.clear(id);
		}
	});
}

std::unique_ptr<VoiceDraft> VoiceRecordBar::createVoiceDraft(bool restore) {
	const auto peer = currentPeer();
	if (!peer
		|| peer->isSecretChat()
		|| !_draftKey
		|| groupEphemeralReply()) {
		return nullptr;
	}
	const auto key = _draftKey();
	if (!key.isLocal()) {
		return nullptr;
	}
	const auto id = Storage::VoiceDraftId{ peer->id, key };
	const auto session = &peer->session();
	if (restore && !session->local().voiceDrafts().file(id)) {
		return nullptr;
	}
	return std::make_unique<VoiceDraft>(
		session,
		id,
		[=] {
			if (_paused.current() && !_showAnimation.animating()) {
				*_deleted = true;
				dismiss();
				restoreVoiceDraft();
			}
		});
}

void VoiceRecordBar::restoreVoiceDraft() {
	if (_draft || !isHidden() || _startTimer.isActive() || isActive()) {
		return;
	}
	_draft = createVoiceDraft(true);
	if (!_draft) {
		return;
	}
	_draft->read([=](Storage::VoiceDraft saved) {
		const auto peer = currentPeer();
		if (!saved.file
			|| !peer
			|| !_draftKey
			|| !_draft->matches(peer->id, _draftKey())
			|| groupEphemeralReply()
			|| (saved.options.once && (!_hasTTLFilter || !_hasTTLFilter()))) {
			_draft = nullptr;
			return;
		}
		applyVoiceDraft(std::move(saved));
	});
}

void VoiceRecordBar::applyVoiceDraft(Storage::VoiceDraft saved) {
	_restored = true;
	_recordingVideo = false;
	_recordingPeer = currentPeer();
	_deleted = std::make_shared<bool>(false);
	_textOnlyRefusal = QString();
	_resume.tailLost = false;
	clearResumeState();
	_data = {
		.content = std::move(saved.bytes),
		.waveform = std::move(saved.waveform),
		.duration = saved.duration,
	};
	_recordingSamples = samplesFromDuration(_data.duration);
	showVoicePreview(saved.options);
	restoreVoiceText(saved.options);
}

void VoiceRecordBar::restoreVoiceText(
		const Storage::VoiceDraftOptions &options) {
	const auto session = &_show->session();
	if (!options.liveText || !Speech::Recognizer::Ready(session)) {
		return;
	}
	_recognizer = std::make_shared<Speech::Recognizer>(session);
	lockRecognizer();
	if (!_liveText) {
		return;
	}
	_liveText->pause();
	if (options.editedText) {
		_liveText->restoreEditedText(*options.editedText);
		_recognizer->stop();
	} else {
		const auto duration = _data.duration / 1000.;
		if (options.left > 0. || options.right < 1.) {
			_liveText->setTrim(
				{ options.left * duration, options.right * duration },
				false);
		}
		_pausedRawDuration = _data.duration;
		_recognizer->restoreDraft(_data.content, _liveText->lifetime());
	}
}

void VoiceRecordBar::resumeVoiceDraft() {
	if (_liveText
		&& (!_recognizer->stoppedAt() || _recognizer->overflowed())) {
		discardRecognition();
	}
	if (_liveText) {
		_liveText->resume((_data.duration - _pausedRawDuration) / 1000.);
	}
	_pausedRawDuration = 0;
	setupResumePrefixFromCurrentData();
	_resume.waveforms = { { _data.waveform, _data.duration } };
	_recordingSamples = _resumePrefixSamples;
	_resumeFromTrimmedListen = false;
	::Media::Capture::instance()->start(
		nullptr,
		_recognizer ? _recognizer->tap() : nullptr);
}

bool VoiceRecordBar::saveVoiceDraft(bool audioChanged) {
	if (!_draft
		|| _draft->cleared()
		|| !_paused.current()
		|| !isListenState()
		|| *_deleted) {
		return false;
	}
	const auto done = [=](bool success) {
		auto callback = base::take(_afterPause);
		if (!success) {
			_show->showToast(tr::lng_iv_editor_save_draft_failed(tr::now));
		} else if (callback) {
			crl::on_main(this, std::move(callback));
		}
	};
	if (_draft->save(
			_data,
			draftOptions(),
			_liveText.get(),
			audioChanged,
			done)) {
		return true;
	}
	done(false);
	return false;
}

bool VoiceRecordBar::canDetachVoiceDraft() const {
	return _draft
		&& !*_deleted
		&& isRecordingLocked()
		&& !_showAnimation.animating()
		&& !_voicePauseRequested
		&& _draft->canDetach();
}

bool VoiceRecordBar::detachVoiceDraft() {
	if (!canDetachVoiceDraft()) {
		return false;
	}
	const auto take = ::Media::Capture::instance()->takeForDraft();
	auto capture = [take, resume = std::move(_resume)](
			Storage::VoiceDraft &draft) mutable {
		auto data = resume.merge(take());
		draft.bytes = std::move(data.content);
		draft.waveform = std::move(data.waveform);
		draft.duration = data.duration;
	};
	const auto done = [show = _show](bool success) {
		if (!success) {
			show->showToast(tr::lng_iv_editor_save_draft_failed(tr::now));
		}
	};
	_draft->detach(peekTTLState(), _liveText.get(), std::move(capture), done);
	return true;
}

void VoiceRecordBar::discardVoiceDraft() {
	if (const auto draft = base::take(_draft)) {
		if (const auto clear = draft->clearCallback()) {
			clear();
		}
	}
}

void VoiceRecordBar::bindToSection(
		not_null<Window::AbstractSectionWidget*> section) {
	const auto check = [=](
			Fn<void()> callback,
			Window::SectionCloseReason reason) {
		return preventsClose(std::move(callback), reason);
	};
	section->setCloseGuard(crl::guard(this, check));
}

bool VoiceRecordBar::preventsClose(
		Fn<void()> &&callback,
		Window::SectionCloseReason reason) {
	if (reason == Window::SectionCloseReason::Window
		&& _showAnimation.animating()) {
		return false;
	}
	if (!isActive() || *_deleted || (_draft && _draft->cleared())) {
		return false;
	}
	if (reason == Window::SectionCloseReason::Navigate
		&& canDetachVoiceDraft()) {
		return false;
	}
	if (_draft) {
		if (_paused.current()) {
			if (!saveVoiceDraft()) {
				return true;
			} else if (!_draft->saving()) {
				return false;
			}
			_afterPause = std::move(callback);
			return true;
		} else if (isRecordingLocked() && !_showAnimation.animating()) {
			_afterPause = std::move(callback);
			if (!_voicePauseRequested) {
				stopRecording(StopType::Listen);
			}
			return true;
		}
	}
	if (reason == Window::SectionCloseReason::Window) {
		return false;
	}
	showDiscardBox(std::move(callback));
	return true;
}

} // namespace HistoryView::Controls

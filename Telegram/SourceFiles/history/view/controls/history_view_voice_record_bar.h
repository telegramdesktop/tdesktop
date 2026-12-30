/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "history/view/controls/compose_controls_common.h"
#include "media/audio/media_audio_capture_common.h"
#include "ui/controls/round_video_recorder.h"
#include "ui/effects/animations.h"
#include "ui/layers/box_content.h"
#include "ui/round_rect.h"
#include "ui/rp_widget.h"

struct VoiceData;
class PeerData;

namespace Data {
class DraftKey;
} // namespace Data

namespace Storage {
struct VoiceDraft;
struct VoiceDraftOptions;
} // namespace Storage

namespace style {
struct RecordBar;
} // namespace style

namespace Media::Capture {
enum class Error : uchar;
} // namespace Media::Capture

namespace Speech {
class Recognizer;
} // namespace Speech

namespace Ui {
class AbstractButton;
class SendButton;
class RoundVideoRecorder;
} // namespace Ui

namespace Window {
class AbstractSectionWidget;
enum class SectionCloseReason;
class SessionController;
} // namespace Window

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace HistoryView::Controls {

class VoiceRecordButton;
class ListenWrap;
class RecordLock;
class CancelButton;
class VoiceLiveText;
class VoiceDraft;

struct VoiceRecordBarDescriptor {
	not_null<Ui::RpWidget*> outerContainer;
	std::shared_ptr<ChatHelpers::Show> show;
	std::shared_ptr<Ui::SendButton> send;
	QString customCancelText;
	const style::RecordBar *stOverride = nullptr;
	int recorderHeight = 0;
	bool lockFromBottom = false;
};

class VoiceRecordBar final : public Ui::RpWidget {
public:
	using SendActionUpdate = Controls::SendActionUpdate;
	using VoiceToSend = Controls::VoiceToSend;
	using FilterCallback = Fn<bool()>;
	using Error = ::Media::Capture::Error;

	VoiceRecordBar(
		not_null<Ui::RpWidget*> parent,
		VoiceRecordBarDescriptor &&descriptor);
	VoiceRecordBar(
		not_null<Ui::RpWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		std::shared_ptr<Ui::SendButton> send,
		int recorderHeight);
	~VoiceRecordBar();

	void bindToSection(not_null<Window::AbstractSectionWidget*> section);
	void restoreVoiceDraft();
	void discardVoiceDraft();
	void showDiscardBox(
		Fn<void()> &&callback,
		anim::type animated = anim::type::instant);

	void startRecordingAndLock(bool round);

	void finishAnimating();
	void hideAnimated();
	void hideFast();
	void dismiss();
	void discardPendingResults();
	void clearListenState(const base::weak_ptr<ListenWrap> &preview);
	void discardRecognition();

	void orderControls();

	[[nodiscard]] rpl::producer<SendActionUpdate> sendActionUpdates() const;
	[[nodiscard]] rpl::producer<VoiceToSend> sendVoiceRequests() const;
	[[nodiscard]] rpl::producer<QString> sendTextRequests() const;
	[[nodiscard]] rpl::producer<> cancelRequests() const;
	[[nodiscard]] rpl::producer<bool> recordingStateChanges() const;
	[[nodiscard]] rpl::producer<bool> lockShowStarts() const;
	[[nodiscard]] rpl::producer<not_null<QEvent*>> lockViewportEvents() const;
	[[nodiscard]] rpl::producer<> updateSendButtonTypeRequests() const;
	[[nodiscard]] rpl::producer<bool> recordingTipRequests() const;
	[[nodiscard]] rpl::producer<Error> errors() const;

	void requestToSendWithOptions(Api::SendOptions options);

	void setRecordingCallbacks(
		Fn<PeerData*()> peer,
		Fn<FullMsgId()> replyTo,
		Fn<Data::DraftKey()> draftKey,
		FilterCallback &&startFilter);
	void setTTLFilter(FilterCallback &&callback);
	void setPauseInsteadSend(bool pauseInsteadSend);

	[[nodiscard]] bool recordForbidden(bool round) const;
	[[nodiscard]] bool recordTextOnly() const;
	[[nodiscard]] bool isRecording() const;
	[[nodiscard]] bool isRecordingLocked() const;
	[[nodiscard]] bool isLockPresent() const;
	[[nodiscard]] bool isListenState() const;
	[[nodiscard]] bool isActive() const;
	[[nodiscard]] bool isRecordingByAnotherBar() const;
	[[nodiscard]] bool isTTLButtonShown() const;
	[[nodiscard]] Speech::Recognizer *recognizer() const;

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	enum class StopType {
		Cancel,
		Send,
		Listen,
	};

	enum class TTLAnimationType {
		RightLeft,
		TopBottom,
		RightTopStatic,
	};

	void init();
	void initLockGeometry();
	void initLevelGeometry();

	void updateMessageGeometry();
	void updateLockGeometry();
	void updateTTLGeometry(TTLAnimationType type, float64 progress);

	void recordUpdated(quint16 level, int samples);
	void checkTipRequired();

	[[nodiscard]] PeerData *currentPeer() const;
	[[nodiscard]] FullMsgId groupEphemeralReply() const;
	[[nodiscard]] bool startRefused();
	[[nodiscard]] bool voiceSendRefused();

	void stop(bool send);
	void pauseFullRecord();
	void stopRecording(StopType type, bool ttlBeforeHide = false);
	void visibilityAnimate(bool show, Fn<void()> &&callback);

	void drawDuration(QPainter &p);
	void drawRedCircle(QPainter &p);
	void drawMessage(QPainter &p, float64 recordActive);

	void startRedCircleAnimation();
	void installListenStateFilter();

	void startRecording(std::optional<Ui::RoundVideoResult> prefix = {});
	void lockRecognizer();
	void prepareOnSendPress();
	[[nodiscard]] std::unique_ptr<VoiceDraft> createVoiceDraft(bool restore);
	void showVoicePreview(Storage::VoiceDraftOptions options);
	[[nodiscard]] Storage::VoiceDraftOptions draftOptions() const;
	bool saveVoiceDraft(bool audioChanged = false);
	void applyVoiceDraft(Storage::VoiceDraft saved);
	void restoreVoiceText(const Storage::VoiceDraftOptions &options);
	void resumeVoiceDraft();
	[[nodiscard]] bool preventsClose(
		Fn<void()> &&callback,
		Window::SectionCloseReason reason);
	[[nodiscard]] bool canDetachVoiceDraft() const;
	[[nodiscard]] bool detachVoiceDraft();
	[[nodiscard]] bool applyListenTrimForResume();
	void clearResumePrefix();
	void clearResumeState();
	void setupResumePrefixFromCurrentData();
	[[nodiscard]] int samplesFromDuration(crl::time duration) const;
	struct Resume {
		Ui::RoundVideoResult prefix;
		std::vector<std::pair<VoiceWaveform, crl::time>> waveforms;
		std::pair<VoiceWaveform, crl::time> tailWaveform;
		crl::time rawDuration = 0;
		bool tailLost = false;

		[[nodiscard]] Ui::RoundVideoResult merge(
			::Media::Capture::Result &&raw);
	};

	[[nodiscard]] bool isTypeRecord() const;
	[[nodiscard]] bool hasDuration() const;

	void finish();

	void activeAnimate(bool active);
	[[nodiscard]] float64 showAnimationRatio() const;
	[[nodiscard]] float64 showListenAnimationRatio() const;
	[[nodiscard]] float64 activeAnimationRatio() const;

	[[nodiscard]] float64 calcLockProgress(QPoint globalPos);

	[[nodiscard]] bool peekTTLState() const;
	[[nodiscard]] bool takeTTLState() const;

	[[nodiscard]] bool createVideoRecorder();

	const style::RecordBar &_st;
	const not_null<Ui::RpWidget*> _outerContainer;
	const std::shared_ptr<ChatHelpers::Show> _show;
	const std::shared_ptr<Ui::SendButton> _send;
	const std::unique_ptr<RecordLock> _lock;
	const std::unique_ptr<VoiceRecordButton> _level;
	const std::unique_ptr<CancelButton> _cancel;
	std::unique_ptr<Ui::AbstractButton> _ttlButton;
	std::unique_ptr<ListenWrap> _listen;

	Ui::RoundVideoResult _data;
	Resume _resume;
	int _resumePrefixSamples = 0;
	int _resumeRawSamples = 0;
	crl::time _pausedRawDuration = 0;
	bool _resumeFromTrimmedListen = false;
	rpl::variable<bool> _paused;
	std::shared_ptr<bool> _deleted;
	base::has_weak_ptr _resultGuard;
	PeerData *_recordingPeer = nullptr;
	std::optional<FullMsgId> _privateReplyAtSend;

	base::Timer _startTimer;

	rpl::event_stream<SendActionUpdate> _sendActionUpdates;
	rpl::event_stream<VoiceToSend> _sendVoiceRequests;
	rpl::event_stream<QString> _sendTextRequests;
	rpl::event_stream<> _cancelRequests;
	rpl::event_stream<> _listenChanges;
	rpl::event_stream<Error> _errors;

	int _centerY = 0;
	QRect _redCircleRect;
	QRect _durationRect;
	QRect _messageRect;

	Ui::Text::String _message;

	Fn<PeerData*()> _peer;
	Fn<FullMsgId()> _replyTo;
	Fn<Data::DraftKey()> _draftKey;
	std::unique_ptr<VoiceDraft> _draft;
	Fn<void()> _afterPause;
	bool _voicePauseRequested = false;
	bool _restored = false;
	QString _textOnlyRefusal;
	FilterCallback _startRecordingFilter;
	FilterCallback _hasTTLFilter;

	base::unique_qptr<QObject> _keyFilterInRecordingState;

	Ui::BoxPointer _discardBox;
	Ui::BoxPointer _settingsBox;
	bool _pauseInsteadSend = false;

	rpl::variable<bool> _recording = false;
	rpl::variable<bool> _inField = false;
	rpl::variable<bool> _lockShowing = false;
	int _recordingSamples = 0;
	float64 _redCircleProgress = 0.;

	rpl::event_stream<bool> _recordingTipRequests;
	crl::time _recordingTipRequire = 0;
	bool _recordingTipRefused = false;
	bool _lockFromBottom = false;

	std::unique_ptr<Ui::RoundVideoRecorder> _videoRecorder;
	std::vector<std::unique_ptr<Ui::RoundVideoRecorder>> _videoHiding;
	rpl::lifetime _videoCapturerLifetime;
	bool _recordingVideo = false;
	bool _fullRecord = false;
	bool _roundPauseRequested = false;

	std::shared_ptr<Speech::Recognizer> _recognizer;
	std::unique_ptr<VoiceLiveText> _liveText;
	base::unique_qptr<Ui::RpWidget> _liveTextGhost;
	Fn<rpl::producer<HistoryTranscription>()> _sendingTranscription;

	const style::font &_cancelFont;

	rpl::lifetime _recordingLifetime;

	std::optional<Ui::RoundRect> _backgroundRect;
	Ui::Animations::Simple _showLockAnimation;
	Ui::Animations::Simple _lockToStopAnimation;
	Ui::Animations::Simple _showListenAnimation;
	Ui::Animations::Simple _activeAnimation;
	Ui::Animations::Simple _showAnimation;

};

} // namespace HistoryView::Controls

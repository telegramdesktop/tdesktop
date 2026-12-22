/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/calls_panel.h"

#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/event_filter.h"
#include "base/power_save_blocker.h"
#include "boxes/peers/replace_boost_box.h" // CreateUserpicsWithMoreBadge
#include "calls/group/calls_group_common.h"
#include "calls/group/calls_group_invite_controller.h"
#include "calls/ui/calls_device_menu.h"
#include "calls/calls_emoji_fingerprint.h"
#include "calls/calls_instance.h"
#include "calls/calls_panel_background.h"
#include "calls/calls_rate_call.h"
#include "calls/calls_signal_bars.h"
#include "calls/calls_userpic.h"
#include "calls/calls_video_bubble.h"
#include "calls/calls_video_incoming.h"
#include "calls/calls_window.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/shortcuts.h"
#include "data/data_changes.h"
#include "data/data_cloud_file.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "media/streaming/media_streaming_utility.h"
#include "ui/controls/call_button.h"
#include "ui/controls/menu_volume_item.h"
#include "ui/gl/gl_surface.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/layer_manager.h"
#include "ui/platform/ui_platform_utility.h"
#include "ui/platform/ui_platform_window_title.h"
#include "ui/text/format_values.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/rp_window.h"
#include "ui/widgets/tooltip.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/integration.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "webrtc/webrtc_create_adm.h"
#include "webrtc/webrtc_environment.h"
#include "webrtc/webrtc_video_track.h"
#include "window/main_window.h"
#include "window/window_controller.h"
#include "window/window_unlock_passcode_box.h"

#include "styles/style_calls.h"
#include "styles/style_chat_helpers.h"

#include <QtCore/QTimer>
#include <QtGui/QWindow>
#include <QtSvg/QSvgRenderer>
#include <QtWidgets/QApplication>

namespace Calls {
namespace {

constexpr auto kHideControlsTimeout = 5 * crl::time(1000);
constexpr auto kHideControlsQuickTimeout = 2 * crl::time(1000);
constexpr auto kNameFadeDuration = crl::time(70);

[[nodiscard]] QByteArray BatterySvg(
		const QSize &s,
		const QColor &c) {
	const auto color = u"rgb(%1,%2,%3)"_q
		.arg(c.red())
		.arg(c.green())
		.arg(c.blue())
		.toUtf8();
	const auto width = QString::number(s.width()).toUtf8();
	const auto height = QString::number(s.height()).toUtf8();
	return R"(
<svg width=")" + width + R"(" height=")" + height
	+ R"(" viewBox="0 0 )" + width + R"( )" + height + R"(" fill="none">
	<rect x="1.33598" y="0.5" width="24" height="12" rx="4" stroke=")" + color + R"("/>
	<path
		d="M26.836 4.66666V8.66666C27.6407 8.32788 28.164 7.53979 28.164 6.66666C28.164 5.79352 27.6407 5.00543 26.836 4.66666Z"
		fill=")" + color + R"("/>
	<path
		d="M 5.5 3.5 H 5.5 A 0.5 0.5 0 0 1 6 4 V 9 A 0.5 0.5 0 0 1 5.5 9.5 H 5.5 A 0.5 0.5 0 0 1 5 9 V 4 A 0.5 0.5 0 0 1 5.5 3.5 Z M 5 4 V 9 A 0.5 0.5 0 0 0 5.5 9.5 H 5.5 A 0.5 0.5 0 0 0 6 9 V 4 A 0.5 0.5 0 0 0 5.5 3.5 H 5.5 A 0.5 0.5 0 0 0 5 4 Z"
		transform="matrix(1, 0, 0, 1, 0, 0)" + ")\" stroke=\"" + color + R"("/>
</svg>)";
}

} // namespace

Panel::Panel(not_null<Call*> call)
: _call(call)
, _user(call->user())
, _window(std::make_shared<Window>())
, _bodySt(&st::callBodyLayout)
, _answerHangupRedial(
	std::in_place,
	widget(),
	st::callAnswer,
	&st::callHangup)
, _decline(
	std::in_place,
	widget(),
	object_ptr<Ui::CallButton>(widget(), st::callHangup))
, _cancel(
	std::in_place,
	widget(),
	object_ptr<Ui::CallButton>(widget(), st::callCancel))
, _screencast(
	std::in_place,
	widget(),
	object_ptr<Ui::CallButton>(
		widget(),
		st::callScreencastOn,
		&st::callScreencastOff))
, _camera(std::in_place, widget(), st::callCameraMute, &st::callCameraUnmute)
, _mute(
	std::in_place,
	widget(),
	object_ptr<Ui::CallButton>(
		widget(),
		st::callMicrophoneMute,
		&st::callMicrophoneUnmute))
, _addPeople(
	std::in_place,
	widget(),
	object_ptr<Ui::CallButton>(widget(), st::callAddPeople))
, _name(std::in_place, widget(), st::callName)
, _status(std::in_place, widget(), st::callStatus)
, _hideControlsTimer([=] { requestControlsHidden(true); })
, _controlsShownForceTimer([=] { controlsShownForce(false); }) {
	_decline->setDuration(st::callPanelDuration);
	_decline->entity()->setText(tr::lng_call_decline());
	_decline->entity()->setAccessibleName(tr::lng_call_decline(tr::now));
	_cancel->setDuration(st::callPanelDuration);
	_cancel->entity()->setText(tr::lng_call_cancel());
	_cancel->entity()->setAccessibleName(tr::lng_call_cancel(tr::now));
	_screencast->setDuration(st::callPanelDuration);
	_screencast->entity()->setAccessibleName(tr::lng_call_screencast(tr::now));
	_addPeople->setDuration(st::callPanelDuration);
	_addPeople->entity()->setText(tr::lng_call_add_people());
	_addPeople->entity()->setAccessibleName(tr::lng_call_add_people(tr::now));
	_camera->setAccessibleName(tr::lng_call_start_video(tr::now));
	_mute->entity()->setAccessibleName(tr::lng_call_mute_audio(tr::now));

	initWindow();
	initWidget();
	initControls();
	initConferenceInvite();
	initLayout();
	initMediaDeviceToggles();
	showAndActivate();
}

Panel::~Panel() = default;

bool Panel::isVisible() const {
	return window()->isVisible()
		&& !(window()->windowState() & Qt::WindowMinimized);
}

bool Panel::isActive() const {
	return window()->isActiveWindow() && isVisible();
}

QRect Panel::panelGeometry() const {
	const auto saved = Core::App().settings().callPanelPosition();
	const auto adjusted = Core::AdjustToScale(saved, u"Call"_q);
	const auto center = Core::App().getPointForCallPanelCenter();
	const auto simple = QRect(0, 0, st::callWidth, st::callHeight);
	const auto initial = simple.translated(center - simple.center());
	const auto initialPosition = Core::WindowPosition{
		.moncrc = 0,
		.scale = cScale(),
		.x = initial.x(),
		.y = initial.y(),
		.w = initial.width(),
		.h = initial.height(),
	};
	return ::Window::CountInitialGeometry(
		window(),
		adjusted,
		initialPosition,
		{ st::callWidthMin, st::callHeightMin },
		u"Call"_q);
}

ConferencePanelMigration Panel::migrationInfo() const {
	return ConferencePanelMigration{ .window = _window };
}

std::shared_ptr<Main::SessionShow> Panel::sessionShow() {
	return Main::MakeSessionShow(uiShow(), &_user->session());
}

std::shared_ptr<Ui::Show> Panel::uiShow() {
	return _window->uiShow();
}

void Panel::showAndActivate() {
	if (window()->isHidden()) {
		window()->show();
	}
	const auto state = window()->windowState();
	if (state & Qt::WindowMinimized) {
		window()->setWindowState(state & ~Qt::WindowMinimized);
	}
	window()->raise();
	window()->activateWindow();
	window()->setFocus();
}

void Panel::minimize() {
	window()->setWindowState(window()->windowState() | Qt::WindowMinimized);
}

void Panel::toggleFullScreen() {
	toggleFullScreen(!window()->isFullScreen());
}

void Panel::replaceCall(not_null<Call*> call) {
	reinitWithCall(call);
	updateControlsGeometry();
}

void Panel::savePanelGeometry() {
	if (!window()->windowHandle()) {
		return;
	}
	const auto state = window()->windowHandle()->windowState();
	if (state == Qt::WindowMinimized) {
		return;
	}
	const auto &savedPosition = Core::App().settings().callPanelPosition();
	auto realPosition = savedPosition;
	if (state == Qt::WindowMaximized) {
		realPosition.maximized = 1;
		realPosition.moncrc = 0;
	} else {
		auto r = window()->body()->mapToGlobal(window()->body()->rect());
		realPosition.x = r.x();
		realPosition.y = r.y();
		realPosition.w = r.width();
		realPosition.h = r.height();
		realPosition.scale = cScale();
		realPosition.maximized = 0;
		realPosition.moncrc = 0;
	}
	realPosition = ::Window::PositionWithScreen(
		realPosition,
		window(),
		{ st::callWidthMin, st::callHeightMin },
		u"Call"_q);
	if (realPosition.w >= st::callWidthMin
		&& realPosition.h >= st::callHeightMin
		&& realPosition != savedPosition) {
		Core::App().settings().setCallPanelPosition(realPosition);
		Core::App().saveSettingsDelayed();
	}
}

bool Panel::canHandleShortcut() const {
	return _call
		&& isActive()
		&& !_window->isLayerShown()
		&& !_devicesMenu
		&& !QApplication::activePopupWidget();
}

void Panel::initWindow() {
	window()->setAttribute(Qt::WA_OpaquePaintEvent);
	window()->setAttribute(Qt::WA_NoSystemBackground);
	window()->setTitle(_user->name());
	window()->setTitleStyle(st::callTitle);
	Shortcuts::Listen(window());

	const auto filter = [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Close && handleClose()) {
			e->ignore();
			return base::EventFilterResult::Cancel;
		} else if (e->type() == QEvent::KeyPress) {
			const auto event = static_cast<QKeyEvent*>(e.get());
			const auto key = event->key();
			if (key == Qt::Key_Escape && window()->isFullScreen()) {
				window()->showNormal();
				return base::EventFilterResult::Cancel;
			}
			if (event->isAutoRepeat()
				|| (event->modifiers() & ~Qt::KeypadModifier)
				|| !canHandleShortcut()) {
				return base::EventFilterResult::Continue;
			}
			const auto enter = (key == Qt::Key_Return)
				|| (key == Qt::Key_Enter);
			if (enter && _call->state() == State::WaitingUserConfirmation) {
				_startOutgoingRequests.fire(false);
				return base::EventFilterResult::Cancel;
			} else if (_call->isIncomingWaiting()
				&& (enter || key == Qt::Key_Escape)) {
				const auto button = enter
					? _answerHangupRedial.get()
					: _decline->entity();
				button->clicked({}, Qt::LeftButton);
				return base::EventFilterResult::Cancel;
			}
		} else if (e->type() == QEvent::WindowStateChange) {
			const auto state = window()->windowState();
			_fullScreenOrMaximized = (state & Qt::WindowFullScreen)
				|| (state & Qt::WindowMaximized);
		} else if (e->type() == QEvent::Enter) {
			_mouseInside = true;
			Ui::Integration::Instance().registerLeaveSubscription(
				window().get());
			if (!_fullScreenOrMaximized.current()) {
				requestControlsHidden(false);
				_hideControlsTimer.cancel();
			}
		} else if (e->type() == QEvent::Leave) {
			_mouseInside = false;
			Ui::Integration::Instance().unregisterLeaveSubscription(
				window().get());
			if (!_fullScreenOrMaximized.current()) {
				_hideControlsTimer.callOnce(kHideControlsQuickTimeout);
			}
		}
		return base::EventFilterResult::Continue;
	};
	base::install_event_filter(window().get(), filter, lifetime());

	const auto guard = base::make_weak(this);
	window()->setBodyTitleArea([=](QPoint widgetPoint) {
		using Flag = Ui::WindowTitleHitTestFlag;
		if (!guard
			|| !widget()->rect().contains(widgetPoint)
			|| _window->controlsHasHitTest(widgetPoint)) {
			return Flag::None | Flag(0);
		}
		const auto buttonWidth = st::callCancel.button.width;
		const auto buttonsWidth = buttonWidth * 4;
		const auto inControls = (_fingerprint
			&& _fingerprint->geometry().contains(widgetPoint))
			|| pinOnTopRect().contains(widgetPoint)
			|| QRect(
				(widget()->width() - buttonsWidth) / 2,
				_answerHangupRedial->y(),
				buttonsWidth,
				_answerHangupRedial->height()).contains(widgetPoint)
			|| (_rateCall && _rateCall->geometry().contains(widgetPoint))
			|| (_rateClose && _rateClose->geometry().contains(widgetPoint))
			|| (!_outgoingPreviewInBody
				&& _outgoingVideoBubble->geometry().contains(widgetPoint));
		if (inControls) {
			return Flag::None | Flag(0);
		}
		const auto shown = _window->topShownLayer();
		return (!shown || !shown->geometry().contains(widgetPoint))
			? (Flag::Move | Flag::Menu | Flag::FullScreen)
			: Flag::None;
	});

	_window->maximizeRequests() | rpl::on_next([=](bool maximized) {
		toggleFullScreen(maximized);
	}, lifetime());

	_window->controlsLayoutChanges(
	) | rpl::on_next([=] {
		// _pinOnTop geometry depends on _controls arrangement.
		crl::on_main(this, [=] { updateControlsGeometry(); });
	}, lifetime());
	// Don't do that, it looks awful :(
//#ifdef Q_OS_WIN
//	// On Windows we replace snap-to-top maximizing with fullscreen.
//	//
//	// We have to switch first to showNormal, so that showFullScreen
//	// will remember correct normal window geometry and next showNormal
//	// will show it instead of a moving maximized window.
//	//
//	// We have to do it in InvokeQueued, otherwise it still captures
//	// the maximized window geometry and saves it.
//	//
//	// I couldn't find a less glitchy way to do that *sigh*.
//	const auto object = window()->windowHandle();
//	const auto signal = &QWindow::windowStateChanged;
//	QObject::connect(object, signal, [=](Qt::WindowState state) {
//		if (state == Qt::WindowMaximized) {
//			InvokeQueued(object, [=] {
//				window()->showNormal();
//				InvokeQueued(object, [=] {
//					window()->showFullScreen();
//				});
//			});
//		}
//	});
//#endif // Q_OS_WIN
}

void Panel::initWidget() {
	widget()->setMouseTracking(true);

	widget()->paintRequest(
	) | rpl::on_next([=](QRect clip) {
		paint(clip);
	}, lifetime());

	widget()->sizeValue(
	) | rpl::skip(1) | rpl::on_next([=] {
		updateControlsGeometry();
	}, lifetime());
}

void Panel::initControls() {
	if (!Platform::IsWayland()) {
		createPinOnTop();
	}

	for (const auto &button : bottomButtons()) {
		setupBottomButton(button);
	}

	_hangupShown = (_call->type() == Type::Outgoing);
	_mute->entity()->setClickedCallback([=] {
		if (_call) {
			_call->setMuted(!_call->muted());
		}
	});
	_screencast->entity()->setClickedCallback([=] {
		const auto env = &Core::App().mediaDevices();
		if (!_call) {
			return;
		} else if (!env->desktopCaptureAllowed()) {
			if (auto box = Group::ScreenSharingPrivacyRequestBox()) {
				uiShow()->showBox(std::move(box));
			}
		} else if (const auto source = env->uniqueDesktopCaptureSource()) {
			if (!chooseSourceActiveDeviceId().isEmpty()) {
				chooseSourceStop();
			} else if (chooseSourceWithAudioSupported()) {
				const auto sourceId = *source;
				Group::ShowUniqueCaptureOptions(
					uiShow(),
					crl::guard(this, [=](bool audio) {
						chooseSourceAccepted(sourceId, audio);
					}));
			} else {
				chooseSourceAccepted(*source, false);
			}
		} else {
			Group::Ui::DesktopCapture::ChooseSource(this);
		}
	});
	_camera->setClickedCallback([=] {
		if (!_call) {
			return;
		}
		_call->toggleCameraSharing(!_call->isSharingCamera());
	});
	_addPeople->entity()->setClickedCallback([=] { addPeople(); });

	Shortcuts::Requests(
	) | rpl::filter([=] {
		return canHandleShortcut()
			&& (_call->isIncomingWaiting()
				|| _call->state() == State::Established);
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		const auto mic = request->check(Command::ToggleCallMicrophone);
		if (mic || request->check(Command::ToggleCallCamera)) {
			request->handle([=] {
				controlsShownForce(true);
				_controlsShownForceTimer.callOnce(kHideControlsQuickTimeout);
				const auto button = mic ? _mute->entity() : _camera.get();
				button->clicked({}, Qt::LeftButton);
				return true;
			});
		}
	}, lifetime());

	_updateDurationTimer.setCallback([this] {
		if (_call) {
			updateStatusText(_call->state());
		}
	});
	_updateOuterRippleTimer.setCallback([this] {
		if (_call) {
			_answerHangupRedial->setOuterValue(
				_call->getWaitingSoundPeakValue());
		} else {
			_answerHangupRedial->setOuterValue(0.);
			_updateOuterRippleTimer.cancel();
		}
	});
	_answerHangupRedial->setClickedCallback([this] {
		if (!_call || _hangupShownProgress.animating()) {
			return;
		}
		auto state = _call->state();
		if (state == State::Busy) {
			_call->redial();
		} else if (_call->isIncomingWaiting()) {
			_call->answer();
		} else if (state == State::WaitingUserConfirmation) {
			_startOutgoingRequests.fire(false);
		} else {
			_call->hangup();
		}
	});
	auto hangupCallback = [this] {
		if (_call) {
			_call->hangup();
		}
	};
	_decline->entity()->setClickedCallback(hangupCallback);
	_cancel->entity()->setClickedCallback(hangupCallback);

	reinitWithCall(_call);

	_decline->finishAnimating();
	_cancel->finishAnimating();
	_screencast->finishAnimating();
}

void Panel::addPeople() {
	if (::Window::ShowUnlockPasscodeBox(
			uiShow(),
			Group::DarkUnlockPasscodeBoxStyle(),
			crl::guard(this, [=] { addPeople(); }))) {
		return;
	}
	if (!_call || _call->state() != Call::State::Established) {
		uiShow()->showToast(tr::lng_call_error_add_not_started(tr::now));
		return;
	}
	const auto call = _call;
	const auto create = [=](std::vector<InviteRequest> users) {
		const auto sharingLink = users.empty();
		Core::App().calls().startOrJoinConferenceCall({
			.show = sessionShow(),
			.invite = std::move(users),
			.sharingLink = sharingLink,
			.migrating = true,
			.muted = call->muted(),
			.videoCapture = (call->isSharingVideo()
				? call->peekVideoCapture()
				: nullptr),
			.videoCaptureScreenId = call->screenSharingDeviceId(),
		});
	};
	const auto invite = crl::guard(call, [=](
			std::vector<InviteRequest> users) {
		create(std::move(users));
	});
	const auto share = crl::guard(call, [=] {
		create({});
	});
	uiShow()->showBox(Group::PrepareInviteBox(call, invite, share));
}

void Panel::initConferenceInvite() {
	const auto &participants = _call->conferenceParticipants();
	const auto count = int(participants.size());
	if (count < 2) {
		return;
	}
	_conferenceParticipants = base::make_unique_q<Ui::RpWidget>(widget());
	_conferenceParticipants->show();
	const auto raw = _conferenceParticipants.get();

	auto peers = std::vector<not_null<PeerData*>>();
	for (const auto &peer : participants) {
		if (peer == _user && count > 3) {
			continue;
		}
		peers.push_back(peer);
		if (peers.size() == 3) {
			break;
		}
	}

	const auto userpics = CreateUserpicsWithMoreBadge(
		raw,
		rpl::single(peers),
		st::confcallInviteUserpics,
		peers.size()).release();

	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		raw,
		tr::lng_group_call_members(tr::now, lt_count, count),
		st::confcallInviteParticipants);
	const auto padding = st::confcallInviteParticipantsPadding;
	const auto add = padding.bottom();
	const auto width = add
		+ userpics->width()
		+ padding.left()
		+ label->width()
		+ padding.right();
	const auto height = add + userpics->height() + add;

	_status->geometryValue() | rpl::on_next([=] {
		const auto top = _bodyTop + _bodySt->participantsTop;
		const auto left = (widget()->width() - width) / 2;
		raw->setGeometry(left, top, width, height);
		userpics->move(add, add);
		label->move(add + userpics->width() + padding.left(), padding.top());
	}, raw->lifetime());

	raw->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(raw);
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = raw->height() / 2.;

		p.setPen(Qt::NoPen);
		p.setBrush(st::confcallInviteUserpicsBg);
		p.drawRoundedRect(raw->rect(), radius, radius);
	}, raw->lifetime());
}

void Panel::setIncomingSize(QSize size) {
	if (_incomingFrameSize == size) {
		return;
	}
	_incomingFrameSize = size;
	refreshIncomingGeometry();
	showControls();
}

QWidget *Panel::chooseSourceParent() {
	return window().get();
}

QString Panel::chooseSourceActiveDeviceId() {
	return _call->screenSharingDeviceId();
}

bool Panel::chooseSourceActiveWithAudio() {
	return _call->screenSharingWithAudio();
}

bool Panel::chooseSourceWithAudioSupported() {
	return Webrtc::LoopbackAudioCaptureSupported();
}

rpl::lifetime &Panel::chooseSourceInstanceLifetime() {
	return lifetime();
}

rpl::producer<bool> Panel::startOutgoingRequests() const {
	return _startOutgoingRequests.events(
	) | rpl::filter([=] {
		return _call && (_call->state() == State::WaitingUserConfirmation);
	});
}

void Panel::chooseSourceAccepted(
		const QString &deviceId,
		bool withAudio) {
	_call->toggleScreenSharing(deviceId, withAudio);
}

void Panel::chooseSourceStop() {
	_call->toggleScreenSharing(std::nullopt);
}

void Panel::refreshIncomingGeometry() {
	Expects(_call != nullptr);
	Expects(_incoming != nullptr);

	if (_incomingFrameSize.isEmpty()) {
		_incoming->widget()->hide();
		return;
	}
	const auto to = widget()->size();
	const auto use = ::Media::Streaming::DecideFrameResize(
		to,
		_incomingFrameSize
	).result;
	const auto pos = QPoint(
		(to.width() - use.width()) / 2,
		(to.height() - use.height()) / 2);
	_incoming->widget()->setGeometry(QRect(pos, use));
	_incoming->widget()->show();
}

void Panel::reinitWithCall(Call *call) {
	_callLifetime.destroy();
	_rateNameFade.stop();
	_rateCall = nullptr;
	_rateClose = nullptr;
	_rateNameSwapped = false;
	_endedDuration = 0;
	_rateEndedIconPosition = QPoint();
	_name->setOpacity(1.);
	_bodySt = _outgoingPreviewInBody
		? &st::callBodyWithPreview
		: &st::callBodyLayout;
	_call = call;
	const auto guard = gsl::finally([&] {
		updateControlsShown();
	});
	if (!_call) {
		_fingerprint = nullptr;
		_incoming = nullptr;
		_outgoingVideoBubble = nullptr;
		return;
	}

	_user = _call->user();

	_background = std::make_unique<PanelBackground>(
		_user,
		[=] {
			updateTextColors();
			widget()->update();
		});

	_call->confereceSupportedValue(
	) | rpl::on_next([=](bool supported) {
		_conferenceSupported = supported;
		_addPeople->toggle(_conferenceSupported
			&& (_call->state() != State::WaitingUserConfirmation),
			window()->isHidden() ? anim::type::instant : anim::type::normal);

		if (_bottomButtonsExtraHeight != bottomButtonsExtraHeight()) {
			updateControlsGeometry();
		} else {
			updateHangupGeometry();
		}
	}, _callLifetime);

	auto remoteMuted = _call->remoteAudioStateValue(
	) | rpl::map(rpl::mappers::_1 == Call::RemoteAudioState::Muted);
	rpl::duplicate(
		remoteMuted
	) | rpl::on_next([=](bool muted) {
		if (muted) {
			createRemoteAudioMute();
		} else {
			_remoteAudioMute = nullptr;
			showRemoteLowBattery();
		}
	}, _callLifetime);
	_call->remoteBatteryStateValue(
	) | rpl::on_next([=](Call::RemoteBatteryState state) {
		if (state == Call::RemoteBatteryState::Low) {
			createRemoteLowBattery();
		} else {
			_remoteLowBattery = nullptr;
		}
	}, _callLifetime);
	_userpic = std::make_unique<Userpic>(
		widget(),
		_user,
		std::move(remoteMuted));
	_outgoingVideoBubble = std::make_unique<VideoBubble>(
		widget(),
		_call->videoOutgoing());
	_incoming = std::make_unique<Incoming>(
		widget(),
		_call->videoIncoming(),
		_window->backend());
	_incoming->widget()->hide();

	_incoming->rp()->shownValue() | rpl::on_next([=] {
		updateControlsShown();
	}, _incoming->rp()->lifetime());

	_hideControlsFilter = nullptr;
	_fullScreenOrMaximized.value(
	) | rpl::on_next([=](bool fullScreenOrMaximized) {
		if (fullScreenOrMaximized) {
			class Filter final : public QObject {
			public:
				explicit Filter(Fn<void(QObject*)> moved) : _moved(moved) {
					qApp->installEventFilter(this);
				}

				bool eventFilter(QObject *watched, QEvent *event) {
					if (event->type() == QEvent::MouseMove) {
						_moved(watched);
					}
					return false;
				}

			private:
				Fn<void(QObject*)> _moved;

			};
			_hideControlsFilter.reset(new Filter([=](QObject *what) {
				_mouseInside = true;
				if (what->isWidgetType()
					&& window()->isAncestorOf(static_cast<QWidget*>(what))) {
					_hideControlsTimer.callOnce(kHideControlsTimeout);
					requestControlsHidden(false);
					updateControlsShown();
				}
			}));
			_hideControlsTimer.callOnce(kHideControlsTimeout);
		} else {
			_hideControlsFilter = nullptr;
			_hideControlsTimer.cancel();
			if (_mouseInside) {
				requestControlsHidden(false);
				updateControlsShown();
			}
		}
	}, _incoming->rp()->lifetime());

	_call->mutedValue(
	) | rpl::on_next([=](bool mute) {
		_mute->entity()->setProgress(mute ? 1. : 0.);
		_mute->entity()->setText(mute
			? tr::lng_call_unmute_audio()
			: tr::lng_call_mute_audio());
		_mute->entity()->setAccessibleName(mute
			? tr::lng_call_unmute_audio(tr::now)
			: tr::lng_call_mute_audio(tr::now));
	}, _callLifetime);

	_call->videoOutgoing()->stateValue(
	) | rpl::on_next([=] {
		{
			const auto active = _call->isSharingCamera();
			_camera->setProgress(active ? 0. : 1.);
			_camera->setText(active
				? tr::lng_call_stop_video()
				: tr::lng_call_start_video());
			_camera->setAccessibleName(active
				? tr::lng_call_stop_video(tr::now)
				: tr::lng_call_start_video(tr::now));
		}
		{
			const auto active = _call->isSharingScreen();
			_screencast->entity()->setProgress(active ? 0. : 1.);
			_screencast->entity()->setText(tr::lng_call_screencast());
			_outgoingVideoBubble->setMirrored(!active);
		}
	}, _callLifetime);

	_call->stateValue(
	) | rpl::on_next([=](State state) {
		stateChanged(state);
	}, _callLifetime);

	_call->videoIncoming()->renderNextFrame(
	) | rpl::on_next([=] {
		const auto track = _call->videoIncoming();
		setIncomingSize(track->state() == Webrtc::VideoState::Active
			? track->frameSize()
			: QSize());
		if (_incoming->widget()->isHidden()) {
			return;
		}
		const auto incoming = incomingFrameGeometry();
		const auto outgoing = outgoingFrameGeometry();
		_incoming->widget()->update();
		if (incoming.intersects(outgoing)) {
			widget()->update(outgoing);
		}
	}, _callLifetime);

	_call->videoIncoming()->stateValue(
	) | rpl::on_next([=](Webrtc::VideoState state) {
		setIncomingSize((state == Webrtc::VideoState::Active)
			? _call->videoIncoming()->frameSize()
			: QSize());
	}, _callLifetime);

	_call->videoOutgoing()->renderNextFrame(
	) | rpl::on_next([=] {
		const auto incoming = incomingFrameGeometry();
		const auto outgoing = outgoingFrameGeometry();
		widget()->update(outgoing);
		if (incoming.intersects(outgoing)) {
			_incoming->widget()->update();
		}
	}, _callLifetime);

	rpl::combine(
		_call->stateValue(),
		rpl::single(
			rpl::empty_value()
		) | rpl::then(_call->videoOutgoing()->renderNextFrame())
	) | rpl::on_next([=](State state, auto) {
		if (state != State::Ended
			&& state != State::EndedByOtherDevice
			&& state != State::Failed
			&& state != State::FailedHangingUp
			&& state != State::MigrationHangingUp
			&& state != State::HangingUp) {
			refreshOutgoingPreviewInBody(state);
		}
	}, _callLifetime);

	_call->errors(
	) | rpl::on_next([=](Error error) {
		const auto text = [=] {
			switch (error.type) {
			case ErrorType::NoCamera:
				return tr::lng_call_error_no_camera(tr::now);
			case ErrorType::NotVideoCall:
				return tr::lng_call_error_camera_outdated(
					tr::now,
					lt_user,
					_user->name());
			case ErrorType::NotStartedCall:
				return tr::lng_call_error_camera_not_started(tr::now);
				//case ErrorType::NoMicrophone:
				//	return tr::lng_call_error_no_camera(tr::now);
			case ErrorType::Unknown:
				return Lang::Hard::CallErrorIncompatible();
			}
			Unexpected("Error type in _call->errors().");
		}();
		uiShow()->showToast(text);
	}, _callLifetime);

	_name->setText(_user->name());
	updateStatusText(_call->state());
	updateTextColors();

	_answerHangupRedial->raise();
	_decline->raise();
	_cancel->raise();
	_camera->raise();
	if (_startVideo) {
		_startVideo->raise();
	}
	_mute->raise();
	_addPeople->raise();

	_incoming->widget()->lower();
}

void Panel::createRemoteAudioMute() {
	_remoteAudioMute = base::make_unique_q<Ui::PaddingWrap<Ui::FlatLabel>>(
		widget(),
		object_ptr<Ui::FlatLabel>(
			widget(),
			tr::lng_call_microphone_off(
				lt_user,
				_user->session().changes().peerFlagsValue(
					_user,
					Data::PeerUpdate::Flag::Name
				) | rpl::map([=] { return _user->shortName(); })),
			st::callRemoteAudioMute),
		st::callTooltipPadding);
	_remoteAudioMute->setAttribute(Qt::WA_TransparentForMouseEvents);

	_remoteAudioMute->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(_remoteAudioMute);
		const auto r = _remoteAudioMute->rect();

		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(_controlsShownAnimation.value(
			_controlsShown ? 1. : 0.));
		p.setBrush(st::videoPlayIconBg);
		p.setPen(Qt::NoPen);
		p.drawRoundedRect(r, r.height() / 2, r.height() / 2);

		st::callTooltipMutedIcon.paint(
			p,
			st::callTooltipMutedIconPosition,
			_remoteAudioMute->width());
	}, _remoteAudioMute->lifetime());

	showControls();
	updateControlsGeometry();
}

void Panel::createRemoteLowBattery() {
	_remoteLowBattery = base::make_unique_q<Ui::PaddingWrap<Ui::FlatLabel>>(
		widget(),
		object_ptr<Ui::FlatLabel>(
			widget(),
			tr::lng_call_battery_level_low(
				lt_user,
				_user->session().changes().peerFlagsValue(
					_user,
					Data::PeerUpdate::Flag::Name
				) | rpl::map([=] { return _user->shortName(); })),
			st::callRemoteAudioMute),
		st::callTooltipPadding);
	_remoteLowBattery->setAttribute(Qt::WA_TransparentForMouseEvents);

	style::PaletteChanged(
	) | rpl::on_next([=] {
		_remoteLowBattery = nullptr;
		createRemoteLowBattery();
	}, _remoteLowBattery->lifetime());

	constexpr auto kBatterySize = QSize(29, 13);
	const auto scaledBatterySize = QSize(
		style::ConvertScale(kBatterySize.width()),
		style::ConvertScale(kBatterySize.height()));

	const auto icon = [&] {
		auto svg = QSvgRenderer(
			BatterySvg(kBatterySize, st::videoPlayIconFg->c));
		auto image = QImage(
			scaledBatterySize * style::DevicePixelRatio(),
			QImage::Format_ARGB32_Premultiplied);
		image.setDevicePixelRatio(style::DevicePixelRatio());
		image.fill(Qt::transparent);
		{
			auto p = QPainter(&image);
			svg.render(&p, Rect(scaledBatterySize));
		}
		return image;
	}();

	_remoteLowBattery->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(_remoteLowBattery);
		const auto r = _remoteLowBattery->rect();

		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(_controlsShownAnimation.value(
			_controlsShown ? 1. : 0.));
		p.setBrush(st::videoPlayIconBg);
		p.setPen(Qt::NoPen);
		p.drawRoundedRect(r, r.height() / 2, r.height() / 2);

		p.drawImage(
			st::callTooltipMutedIconPosition.x(),
			(r.height() - scaledBatterySize.height()) / 2,
			icon);
	}, _remoteLowBattery->lifetime());

	showControls();
	updateControlsGeometry();
}

void Panel::showRemoteLowBattery() {
	if (_remoteLowBattery) {
		_remoteLowBattery->setVisible(!_remoteAudioMute
			|| _remoteAudioMute->isHidden());
	}
}

void Panel::initLayout() {
	initGeometry();

	_name->setAttribute(Qt::WA_TransparentForMouseEvents);
	_status->setAttribute(Qt::WA_TransparentForMouseEvents);

	using UpdateFlag = Data::PeerUpdate::Flag;
	_user->session().changes().peerUpdates(
		UpdateFlag::Name
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		// _user may change for the same Panel.
		return (_call != nullptr) && (update.peer == _user);
	}) | rpl::on_next([=](const Data::PeerUpdate &update) {
		_name->setText(_call->user()->name());
		updateControlsGeometry();
	}, lifetime());

	_window->raiseControls();
}

void Panel::showControls() {
	Expects(_call != nullptr);

	widget()->showChildren();
	if (_pinOnTop) {
		_pinOnTop->setVisible(!_fullScreenOrMaximized.current());
	}
	if (_rateCall) {
		hideControlsForRating();
	} else {
		_decline->setVisible(_decline->toggled());
		_cancel->setVisible(_cancel->toggled());
		_screencast->setVisible(_screencast->toggled());
		_addPeople->setVisible(_addPeople->toggled());
	}

	const auto shown = !_incomingFrameSize.isEmpty();
	_incoming->widget()->setVisible(shown);
	_name->setVisible(!shown);
	_status->setVisible(!shown);
	_userpic->setVisible(!shown);
	if (_remoteAudioMute) {
		_remoteAudioMute->setVisible(shown);
	}
	showRemoteLowBattery();
}

void Panel::closeBeforeDestroy(bool windowIsReused) {
	if (!windowIsReused) {
		window()->close();
	}
	reinitWithCall(nullptr);
	_lifetime.destroy();
}

rpl::lifetime &Panel::lifetime() {
	return _lifetime;
}

void Panel::initGeometry() {
	window()->setGeometry(panelGeometry());
	window()->setMinimumSize({ st::callWidthMin, st::callHeightMin });
	window()->show();
	updateControlsGeometry();

	_geometryLifetime = window()->geometryValue(
	) | rpl::skip(1) | rpl::on_next([=](QRect r) {
		savePanelGeometry();
	});
}

void Panel::initMediaDeviceToggles() {
	_cameraDeviceToggle = _camera->addCornerButton(
		st::callCornerButton,
		&st::callCornerButtonInactive);
	_audioDeviceToggle = _mute->entity()->addCornerButton(
		st::callCornerButton,
		&st::callCornerButtonInactive);

	_cameraDeviceToggle->setClickedCallback([=] {
		showDevicesMenu(_cameraDeviceToggle, {
			{ Webrtc::DeviceType::Camera, _call->cameraDeviceIdValue() },
		});
	});
	_cameraDeviceToggle->setAccessibleName(tr::lng_settings_call_camera(tr::now));
	_audioDeviceToggle->setClickedCallback([=] {
		showDevicesMenu(_audioDeviceToggle, {
			{ Webrtc::DeviceType::Playback, _call->playbackDeviceIdValue() },
			{ Webrtc::DeviceType::Capture, _call->captureDeviceIdValue() },
		});
	});
	_audioDeviceToggle->setAccessibleName(tr::lng_settings_call_section_output(tr::now));
}

void Panel::showDevicesMenu(
		not_null<QWidget*> button,
		std::vector<DeviceSelection> types) {
	if (!_call || _devicesMenu) {
		return;
	}
	const auto chosen = [=](Webrtc::DeviceType type, QString id) {
		switch (type) {
		case Webrtc::DeviceType::Playback:
			Core::App().settings().setCallPlaybackDeviceId(id);
			break;
		case Webrtc::DeviceType::Capture:
			Core::App().settings().setCallCaptureDeviceId(id);
			break;
		case Webrtc::DeviceType::Camera:
			Core::App().settings().setCameraDeviceId(id);
			break;
		}
		Core::App().saveSettingsDelayed();
	};
	controlsShownForce(true);
	updateControlsShown();

	_devicesMenu = MakeDeviceSelectionMenu(
		widget(),
		&Core::App().mediaDevices(),
		std::move(types),
		chosen);
	if (button == _audioDeviceToggle && !_call->conferenceInvite()) {
		_devicesMenu->addSeparator();
		Ui::AddVolumeAction(
			_devicesMenu.get(),
			_call->playbackVolume() / 200.,
			crl::guard(_call, [call = _call](float64 value) {
				call->setPlaybackVolume(base::SafeRound(value * 200));
			}),
			_devicesMenu->st().menu);
	}
	_devicesMenu->setForcedVerticalOrigin(
		Ui::PopupMenu::VerticalOrigin::Bottom);
	_devicesMenu->popup(button->mapToGlobal(QPoint())
		- QPoint(st::callDeviceSelectionMenu.menu.widthMin / 2, 0));
	QObject::connect(_devicesMenu.get(), &QObject::destroyed, window(), [=] {
		_controlsShownForceTimer.callOnce(kHideControlsQuickTimeout);
	});
}

void Panel::refreshOutgoingPreviewInBody(State state) {
	const auto inBody = (state != State::Established)
		&& (_call->videoOutgoing()->state() != Webrtc::VideoState::Inactive)
		&& !_call->videoOutgoing()->frameSize().isEmpty();
	if (_outgoingPreviewInBody == inBody) {
		return;
	}
	_outgoingPreviewInBody = inBody;
	_bodySt = inBody ? &st::callBodyWithPreview : &st::callBodyLayout;
	updateControlsGeometry();
}

void Panel::showRateCall() {
	Expects(_call != nullptr);
	Expects(_rateCall == nullptr);

	_call->takeRatingToPanel();
	const auto local = int(_call->getDurationMs() / 1000);
	_endedDuration = local ? local : _call->discardedDuration();
	_bodySt = &st::callBodyWithPreview;

	_rateCall = base::make_unique_q<RateCall>(widget());
	_rateCall->ratingValue(
	) | rpl::on_next([=](int rating) {
		if (_call) {
			_call->setRating(rating);
		}
	}, _rateCall->lifetime());
	_rateClose = base::make_unique_q<EndCloseButton>(widget());

	hideControlsForRating();
	updateControlsGeometry();
	updateTextColors();
	updateStatusText(_call->state());

	_rateCall->show();
	_rateCall->showAnimated();
	_rateClose->switchToClose(hangupCircleRect(), [=] { finishRateCall(); });

	_rateNameFade.start([=] {
		const auto value = _rateNameFade.value(1.);
		if (!_rateNameSwapped && value >= 0.5) {
			_rateNameSwapped = true;
			_name->setText(tr::lng_call_ended_title(tr::now));
			updateControlsGeometry();
		}
		_name->setOpacity(std::abs(2. * value - 1.));
	}, 0., 1., 2 * kNameFadeDuration);

	widget()->update();
}

void Panel::finishRateCall() {
	if (_call) {
		_call->finishRating();
	}
}

void Panel::hideControlsForRating() {
	_answerHangupRedial->hide();
	_camera->hide();
	if (_startVideo) {
		_startVideo->hide();
	}
	_decline->hide(anim::type::instant);
	_cancel->hide(anim::type::instant);
	_screencast->hide(anim::type::instant);
	_mute->hide(anim::type::instant);
	_addPeople->hide(anim::type::instant);
	if (_fingerprint) {
		_fingerprint->hide();
	}
	if (_remoteAudioMute) {
		_remoteAudioMute->hide();
	}
	if (_remoteLowBattery) {
		_remoteLowBattery->hide();
	}
	hideButtonTooltip();
}

QRect Panel::hangupCircleRect() const {
	const auto &st = st::callHangup;
	return QRect(
		_answerHangupRedial->x() + st.bgPosition.x(),
		_answerHangupRedial->y() + st.bgPosition.y(),
		st.bgSize,
		st.bgSize);
}

QRect Panel::rateCloseRect() const {
	const auto circle = hangupCircleRect();
	const auto width = std::min(
		st::callRateCloseWidth,
		widget()->width() - 2 * st::callRateCloseSkip);
	const auto height = st::callRateCloseHeight;
	return QRect(
		(widget()->width() - width) / 2,
		circle.y() + (circle.height() - height) / 2,
		width,
		height);
}

void Panel::createPinOnTop() {
	const auto wrap = _window->controlsWrap();
	_pinOnTop = base::make_unique_q<Ui::IconButton>(
		wrap ? wrap : widget().get(),
		wrap ? st::callTitlePinOnTop : st::callPinOnTop);
	const auto pinnedIcon = wrap
		? &st::callTitlePinnedIcon
		: &st::callPinnedOnTopIcon;
	const auto pinnedIconOver = wrap
		? &st::callTitlePinnedIconOver
		: &st::callPinnedOnTopIcon;
	const auto updateIcon = [=](bool pinned) {
		_pinOnTop->setIconOverride(
			pinned ? pinnedIcon : nullptr,
			pinned ? pinnedIconOver : nullptr);
	};
	const auto pin = [=](bool pin) {
		_window->setPinnedOnTop(pin);
		updateIcon(pin);
	};
	updateIcon(_window->pinnedOnTop());

	_fullScreenOrMaximized.value(
	) | rpl::on_next([=](bool fullScreenOrMaximized) {
		_pinOnTop->setVisible(!fullScreenOrMaximized);
		if (!fullScreenOrMaximized) {
			if (_unpinnedMaximized) {
				_unpinnedMaximized = false;
				pin(false);
			}
		} else if (_window->pinnedOnTop()) {
			if (_window->unpinFromTopMaximized()) {
				_unpinnedMaximized = true;
			} else {
				pin(false);
			}
		}
	}, _pinOnTop->lifetime());

	_pinOnTop->setClickedCallback([=] {
		const auto now = !_window->pinnedOnTop();
		pin(now);
		uiShow()->showToast({
			.text = { now
				? tr::lng_call_window_pinned_on_top(tr::now)
				: tr::lng_call_window_unpinned_on_top(tr::now) },
			.iconLottie = now ? u"toast/pin"_q : u"toast/unpin"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	});
}

QRect Panel::pinOnTopRect() const {
	if (!_pinOnTop || _pinOnTop->isHidden()) {
		return QRect();
	}
	return QRect(
		_pinOnTop->mapTo(widget().get(), QPoint()),
		_pinOnTop->size());
}

void Panel::toggleFullScreen(bool fullscreen) {
	if (fullscreen) {
		window()->showFullScreen();
	} else {
		window()->showNormal();
	}
}

QRect Panel::incomingFrameGeometry() const {
	return (!_incoming || _incoming->widget()->isHidden())
		? QRect()
		: _incoming->widget()->geometry();
}

QRect Panel::outgoingFrameGeometry() const {
	return _outgoingVideoBubble->geometry();
}

void Panel::requestControlsHidden(bool hidden) {
	_hideControlsRequested = hidden;
	updateControlsShown();
}

void Panel::controlsShownForce(bool shown) {
	_controlsShownForce = shown;
	if (shown) {
		_controlsShownForceTimer.cancel();
	}
	updateControlsShown();
}

void Panel::updateControlsShown() {
	const auto shown = !_incoming
		|| _incoming->widget()->isHidden()
		|| _controlsShownForce
		|| _rateCall
		|| !_hideControlsRequested;
	if (_controlsShown != shown) {
		_controlsShown = shown;
		if (!shown) {
			hideButtonTooltip();
		}
		_controlsShownAnimation.start([=] {
			updateControlsGeometry();
		}, shown ? 0. : 1., shown ? 1. : 0., st::slideDuration);
		updateControlsGeometry();
	}
}

void Panel::updateControlsGeometry() {
	if (widget()->size().isEmpty()) {
		return;
	}
	if (_incoming) {
		refreshIncomingGeometry();
	}
	const auto shown = _controlsShownAnimation.value(
		_controlsShown ? 1. : 0.);
	if (_fingerprint) {
#ifndef Q_OS_MACOS
		const auto controlsGeometry = _window->controlsGeometry();
		const auto halfWidth = widget()->width() / 2;
		const auto controlsWidth = controlsGeometry.width()
			+ ((_pinOnTop && !_pinOnTop->isHidden())
				? _pinOnTop->width()
				: 0);
		const auto minLeft = (controlsGeometry.center().x() < halfWidth)
			? (controlsWidth + st::callFingerprintTop)
			: 0;
		const auto minRight = (controlsGeometry.center().x() >= halfWidth)
			? (controlsWidth + st::callFingerprintTop)
			: 0;
		_incoming->setControlsAlignment(minLeft
			? style::al_left
			: style::al_right);
#else // !Q_OS_MACOS
		const auto minLeft = 0;
		const auto minRight = 0;
#endif // _controls
		const auto desired = (widget()->width() - _fingerprint->width()) / 2;
		const auto top = anim::interpolate(
			-_fingerprint->height(),
			st::callFingerprintTop,
			shown);
		if (minLeft) {
			_fingerprint->moveToLeft(std::max(desired, minLeft), top);
		} else {
			_fingerprint->moveToRight(std::max(desired, minRight), top);
		}
	}
	if (_pinOnTop) {
		if (_window->controlsWrap()) {
			const auto controls = _window->controlsGeometry();
			const auto onTheLeft = (controls.center().x()
				< widget()->width() / 2);
			_pinOnTop->move(
				(onTheLeft
					? (controls.x() + controls.width())
					: (controls.x() - _pinOnTop->width())),
				controls.y());
		} else {
			_pinOnTop->moveToRight(0, 0);
		}
	}
	const auto innerHeight = std::max(widget()->height(), st::callHeightMin);
	const auto innerWidth = widget()->width() - 2 * st::callInnerPadding;
	const auto availableTop = st::callFingerprintTop
		+ (_fingerprint ? _fingerprint->height() : 0)
		+ st::callFingerprintBottom;
	_bottomButtonsExtraHeight = bottomButtonsExtraHeight();
	const auto available = widget()->height()
		- st::callBottomControlsHeight
		- _bottomButtonsExtraHeight
		- availableTop;
	const auto bodyContentHeight = _bodySt->height
		+ (_conferenceParticipants
			? (_bodySt->participantsTop - _bodySt->statusTop)
			: 0);
	const auto bodyPreviewSizeMax = st::callOutgoingPreviewMin
		+ ((st::callOutgoingPreview
			- st::callOutgoingPreviewMin)
			* (innerHeight - st::callHeightMin)
			/ (st::callHeight - st::callHeightMin));
	const auto bodyPreviewHeightMax = std::max(
		available - bodyContentHeight - 3 * st::callOutgoingPreviewSkipMin,
		st::callOutgoingPreviewMin.height());
	const auto bodyPreviewSize = QSize(
		std::min(
			bodyPreviewSizeMax.width(),
			std::min(innerWidth, st::callOutgoingPreviewMax.width())),
		std::min({
			bodyPreviewSizeMax.height(),
			st::callOutgoingPreviewMax.height(),
			bodyPreviewHeightMax,
		}));
	const auto rateHeight = _rateCall
		? (st::callRateSkip + st::callRateHeight)
		: 0;
	const auto contentHeight = bodyContentHeight
		+ rateHeight
		+ (_outgoingPreviewInBody ? bodyPreviewSize.height() : 0);
	const auto remainingHeight = std::max(available - contentHeight, 0);
	const auto skipHeight = remainingHeight
		/ (_outgoingPreviewInBody ? 3 : 2);

	_bodyTop = availableTop + skipHeight;
	_buttonsTopShown = availableTop + available;
	_buttonsTop = anim::interpolate(
		widget()->height(),
		_buttonsTopShown,
		shown);
	const auto previewTop = _bodyTop + bodyContentHeight + skipHeight;

	_userpic->setGeometry(
		(widget()->width() - _bodySt->photoSize) / 2,
		_bodyTop + _bodySt->photoTop,
		_bodySt->photoSize);
	_userpic->setMuteLayout(
		_bodySt->mutePosition,
		_bodySt->muteSize,
		_bodySt->muteStroke);

	_name->resizeToNaturalWidth(innerWidth);
	_name->moveToLeft(
		(widget()->width() - _name->width()) / 2,
		_bodyTop + _bodySt->nameTop);
	updateStatusGeometry();

	if (_rateCall) {
		_rateCall->setGeometry(
			(widget()->width() - st::callRateWidth) / 2,
			_bodyTop + bodyContentHeight + st::callRateSkip,
			st::callRateWidth,
			RateCall::Height());
	}

	if (_remoteAudioMute) {
		_remoteAudioMute->moveToLeft(
			(widget()->width() - _remoteAudioMute->width()) / 2,
			(_buttonsTop
				- st::callRemoteAudioMuteSkip
				- _remoteAudioMute->height()));
		_remoteAudioMute->update();
		_remoteAudioMute->entity()->setOpacity(shown);
	}
	if (_remoteLowBattery) {
		_remoteLowBattery->moveToLeft(
			(widget()->width() - _remoteLowBattery->width()) / 2,
			(_buttonsTop
				- st::callRemoteAudioMuteSkip
				- _remoteLowBattery->height()));
		_remoteLowBattery->update();
		_remoteLowBattery->entity()->setOpacity(shown);
	}

	if (_outgoingPreviewInBody) {
		_outgoingVideoBubble->updateGeometry(
			VideoBubble::DragMode::None,
			QRect(
				(widget()->width() - bodyPreviewSize.width()) / 2,
				previewTop,
				bodyPreviewSize.width(),
				bodyPreviewSize.height()));
	} else if (_outgoingVideoBubble) {
		updateOutgoingVideoBubbleGeometry();
	}

	updateHangupGeometry();
	if (_rateClose) {
		_rateClose->setGeometry(rateCloseRect());
	}
	updateButtonTooltipGeometry();
}

void Panel::updateOutgoingVideoBubbleGeometry() {
	Expects(!_outgoingPreviewInBody);

	const auto size = st::callOutgoingDefaultSize;
	_outgoingVideoBubble->updateGeometry(
		VideoBubble::DragMode::SnapToCorners,
		widget()->rect() - Margins(st::callInnerPadding),
		size);
}

void Panel::updateHangupGeometry() {
	const auto isBusy = (_call
		&& _call->state() == State::Busy);
	const auto isWaitingUser = (_call
		&& _call->state() == State::WaitingUserConfirmation);
	const auto incomingWaiting = _call && _call->isIncomingWaiting();
	const auto hangupProgress = isWaitingUser
		? 0.
		: _hangupShownProgress.value(_hangupShown ? 1. : 0.);
	_answerHangupRedial->setProgress(hangupProgress);

	// Screencast - Camera - Cancel/Decline - Answer/Hangup/Redial - Mute.
	const auto buttonWidth = st::callCancel.button.width;
	const auto cancelWidth = buttonWidth * (1. - hangupProgress);
	const auto cancelLeft = (widget()->width() - buttonWidth) / 2
		- ((isBusy || incomingWaiting) ? buttonWidth : 0)
		+ ((isWaitingUser || _conferenceSupported) ? 0 : (buttonWidth / 2));

	_cancel->moveToLeft(cancelLeft, _buttonsTop);
	_decline->moveToLeft(cancelLeft, _buttonsTop);
	_camera->moveToLeft(cancelLeft - buttonWidth, _buttonsTop);
	_screencast->moveToLeft(_camera->x() - buttonWidth, _buttonsTop);
	_answerHangupRedial->moveToLeft(cancelLeft + cancelWidth, _buttonsTop);
	_mute->moveToLeft(_answerHangupRedial->x() + buttonWidth, _buttonsTop);
	_addPeople->moveToLeft(_mute->x() + buttonWidth, _buttonsTop);
	if (_startVideo) {
		_startVideo->moveToLeft(_camera->x(), _camera->y());
	}
}

void Panel::updateStatusGeometry() {
	if (widget()->size().isEmpty()) {
		return;
	}
	const auto &icon = st::callRateEndedIcon;
	const auto showIcon = (_rateCall && _endedDuration > 0);
	const auto skip = showIcon
		? (icon.width() + st::callRateEndedSkip)
		: 0;
	_status->resizeToNaturalWidth(
		widget()->width() - 2 * st::callInnerPadding - skip);
	const auto top = _bodyTop + _bodySt->statusTop;
	const auto left = (widget()->width() - _status->width() - skip) / 2;
	_status->moveToLeft(left + skip, top);
	_rateEndedIconPosition = showIcon
		? QPoint(left, top + (_status->height() - icon.height()) / 2)
		: QPoint();
}

auto Panel::bottomButtons() const
-> std::vector<not_null<Ui::CallButton*>> {
	auto result = std::vector<not_null<Ui::CallButton*>>{
		_answerHangupRedial.get(),
		_decline->entity(),
		_cancel->entity(),
		_screencast->entity(),
		_camera.get(),
		_mute->entity(),
		_addPeople->entity(),
	};
	if (_startVideo) {
		result.push_back(_startVideo.get());
	}
	return result;
}

int Panel::bottomButtonsExtraHeight() const {
	auto result = 0;
	const auto add = [&](not_null<Ui::CallButton*> button, bool shown) {
		if (shown) {
			result = std::max(result, button->labelExtraHeight());
		}
	};
	add(_answerHangupRedial.get(), true);
	add(_decline->entity(), _decline->toggled());
	add(_cancel->entity(), _cancel->toggled());
	add(_screencast->entity(), _screencast->toggled());
	add(_camera.get(), !_startVideo);
	add(_mute->entity(), _mute->toggled());
	add(_addPeople->entity(), _addPeople->toggled());
	if (_startVideo) {
		add(_startVideo.get(), true);
	}
	return result;
}

void Panel::setupBottomButton(not_null<Ui::CallButton*> button) {
	button->heightValue() | rpl::skip(1) | rpl::on_next([=] {
		updateControlsGeometry();
	}, button->lifetime());
	button->textFitsValue() | rpl::filter(
		rpl::mappers::_1
	) | rpl::on_next([=] {
		if (_buttonTooltipFor == button) {
			hideButtonTooltip();
		}
	}, button->lifetime());

	const auto over = button->lifetime().make_state<bool>(false);
	button->events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Enter) {
			// Enter events may come from widget destructors,
			// in that case sync-showing tooltip crashes the whole thing.
			*over = true;
			crl::on_main(button, [=] {
				if (*over) {
					showButtonTooltip(button);
				}
			});
		} else if (type == QEvent::Leave) {
			*over = false;
			crl::on_main(button, [=] {
				if (!*over && _buttonTooltipFor == button) {
					hideButtonTooltip();
				}
			});
		}
	}, button->lifetime());
}

void Panel::showButtonTooltip(not_null<Ui::CallButton*> button) {
	hideButtonTooltip();
	if (button->textFits() || !_controlsShown || button->isHidden()) {
		return;
	}
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		widget().get(),
		button->textValue(),
		st::groupCallNiceTooltipLabel);
	label->naturalWidthValue() | rpl::on_next([=](int width) {
		label->resizeToWidth(width);
		updateButtonTooltipGeometry();
	}, label->lifetime());
	_buttonTooltip.create(
		widget().get(),
		object_ptr<Ui::RpWidget>::fromRaw(label),
		st::groupCallNiceTooltip);
	const auto raw = _buttonTooltip.data();
	const auto weak = base::make_weak(raw);
	raw->setAttribute(Qt::WA_TransparentForMouseEvents);
	raw->setHiddenCallback([=] {
		delete weak.get();
	});
	raw->raise();
	_buttonTooltipFor = button;
	updateButtonTooltipGeometry();
	raw->toggleAnimated(true);
}

void Panel::hideButtonTooltip() {
	_buttonTooltipFor = nullptr;
	if (_buttonTooltip) {
		_buttonTooltip.release()->toggleAnimated(false);
	}
}

void Panel::updateButtonTooltipGeometry() {
	if (!_buttonTooltip) {
		return;
	} else if (!_buttonTooltipFor || _buttonTooltipFor->isHidden()) {
		hideButtonTooltip();
		return;
	}
	const auto button = _buttonTooltipFor.data();
	const auto geometry = QRect(
		button->mapTo(widget().get(), QPoint()),
		button->size());
	const auto countPosition = [=](QSize size) {
		const auto skip = st::callInnerPadding;
		const auto left = std::clamp(
			geometry.center().x() - size.width() / 2,
			skip,
			std::max(widget()->width() - skip - size.width(), skip));
		return QPoint(
			left,
			geometry.y() - st::groupCallNiceTooltipTop - size.height());
	};
	_buttonTooltip->pointAt(geometry, RectPart::Top, countPosition);
}

void Panel::paint(QRect clip) {
	auto p = QPainter(widget());

	auto region = QRegion(clip);
	if (!_incoming->widget()->isHidden()) {
		region = region.subtracted(QRegion(_incoming->widget()->geometry()));
	}

	if (_background) {
		_background->paint(
			p,
			widget()->size(),
			_bodyTop,
			_bodySt->photoTop,
			_bodySt->photoSize,
			region);
	} else {
		for (const auto &rect : region) {
			p.fillRect(rect, st::callBgOpaque);
		}
	}

	if (_rateCall && !_rateEndedIconPosition.isNull()) {
		const auto fg = st::callName.textFg;
		const auto color = (_background
			? _background->textColorOverride(fg)
			: std::optional<QColor>()).value_or(fg->c);
		st::callRateEndedIcon.paint(
			p,
			_rateEndedIconPosition,
			widget()->width(),
			color);
	}

	if (_incoming && _incoming->widget()->isHidden()) {
		_call->videoIncoming()->markFrameShown();
	}
}

bool Panel::handleClose() const {
	if (_call) {
		if (_call->ratingInPanel()) {
			_call->finishRating();
		} else if (_call->state() == Call::State::WaitingUserConfirmation
			|| _call->state() == Call::State::Busy
			|| _call->state() == Call::State::Starting
			|| _call->state() == Call::State::WaitingIncoming) {
			_call->hangup();
		} else {
			window()->hide();
			if (Platform::IsWayland()) {
				if (const auto handle = window()->windowHandle()) {
					handle->destroy();
				}
			}
		}
		return true;
	}
	return false;
}

not_null<Ui::RpWindow*> Panel::window() const {
	return _window->window();
}

not_null<Ui::RpWidget*> Panel::widget() const {
	return _window->widget();
}

not_null<UserData*> Panel::user() const {
	return _user;
}

void Panel::stateChanged(State state) {
	Expects(_call != nullptr);

	updateStatusText(state);

	const auto isBusy = (state == State::Busy);
	const auto isWaitingUser = (state == State::WaitingUserConfirmation);
	_window->togglePowerSaveBlocker(!isBusy && !isWaitingUser);

	if (!_rateCall
		&& _call->ratingRequested()
		&& !window()->isHidden()
		&& (state == State::Ended || state == State::EndedByOtherDevice)) {
		showRateCall();
	}

	if ((state != State::HangingUp)
		&& (state != State::MigrationHangingUp)
		&& (state != State::Ended)
		&& (state != State::EndedByOtherDevice)
		&& (state != State::FailedHangingUp)
		&& (state != State::Failed)) {
		if (_startVideo && !isWaitingUser) {
			_startVideo = nullptr;
			updateControlsGeometry();
		} else if (!_startVideo && isWaitingUser) {
			_startVideo = base::make_unique_q<Ui::CallButton>(
				widget(),
				st::callStartVideo);
			_startVideo->show();
			setupBottomButton(_startVideo.get());
			_startVideo->setText(tr::lng_call_start_video());
			_startVideo->setAccessibleName(tr::lng_call_start_video(tr::now));
			_startVideo->clicks() | rpl::map_to(true) | rpl::start_to_stream(
				_startOutgoingRequests,
				_startVideo->lifetime());
		}
		_camera->setVisible(!_startVideo);

		const auto windowHidden = window()->isHidden();
		const auto toggleButton = [&](auto &&button, bool visible) {
			button->toggle(
				visible,
				(windowHidden ? anim::type::instant : anim::type::normal));
		};
		const auto incomingWaiting = _call->isIncomingWaiting();
		if (incomingWaiting) {
			_updateOuterRippleTimer.callEach(Call::kSoundSampleMs);
		}
		toggleButton(_decline, incomingWaiting);
		toggleButton(_cancel, (isBusy || isWaitingUser));
		toggleButton(_mute, !isWaitingUser);
		toggleButton(
			_screencast,
			!(isBusy || isWaitingUser || incomingWaiting));
		toggleButton(_addPeople, !isWaitingUser && _conferenceSupported);
		if (_bottomButtonsExtraHeight != bottomButtonsExtraHeight()) {
			updateControlsGeometry();
		}
		const auto hangupShown = !_decline->toggled()
			&& !_cancel->toggled();
		if (_hangupShown != hangupShown) {
			_hangupShown = hangupShown;
			_hangupShownProgress.start(
				[this] { updateHangupGeometry(); },
				_hangupShown ? 0. : 1.,
				_hangupShown ? 1. : 0.,
				st::callPanelDuration,
				anim::sineInOut);
		}
		const auto answerHangupRedialState = incomingWaiting
			? AnswerHangupRedialState::Answer
			: isBusy
			? AnswerHangupRedialState::Redial
			: isWaitingUser
			? AnswerHangupRedialState::StartCall
			: AnswerHangupRedialState::Hangup;
		if (_answerHangupRedialState != answerHangupRedialState) {
			_answerHangupRedialState = answerHangupRedialState;
			refreshAnswerHangupRedialLabel();
		}
		if (!_call->isKeyShaForFingerprintReady()) {
			_fingerprint = nullptr;
		} else if (!_fingerprint) {
			_fingerprint = CreateFingerprintAndSignalBars(widget(), _call);
			updateControlsGeometry();
		}
	}
}

void Panel::refreshAnswerHangupRedialLabel() {
	Expects(_answerHangupRedialState.has_value());

	const auto phrase = [&] {
		switch (*_answerHangupRedialState) {
		case AnswerHangupRedialState::Answer: return tr::lng_call_accept;
		case AnswerHangupRedialState::Hangup: return tr::lng_call_end_call;
		case AnswerHangupRedialState::Redial: return tr::lng_call_redial;
		case AnswerHangupRedialState::StartCall: return tr::lng_call_start;
		}
		Unexpected("AnswerHangupRedialState value.");
	}();
	_answerHangupRedial->setText(phrase());
	_answerHangupRedial->setAccessibleName(phrase(tr::now));
}

void Panel::updateStatusText(State state) {
	auto statusText = [this, state]() -> QString {
		if (_rateCall && _endedDuration > 0) {
			return Ui::FormatDurationText(_endedDuration);
		}
		switch (state) {
		case State::Starting:
		case State::WaitingInit:
		case State::WaitingInitAck:
		case State::MigrationHangingUp: return tr::lng_call_status_connecting(tr::now);
		case State::Established: {
			if (_call) {
				auto durationMs = _call->getDurationMs();
				auto durationSeconds = durationMs / 1000;
				startDurationUpdateTimer(durationMs);
				return Ui::FormatDurationText(durationSeconds);
			}
			return tr::lng_call_status_ended(tr::now);
		} break;
		case State::FailedHangingUp:
		case State::Failed: return tr::lng_call_status_failed(tr::now);
		case State::HangingUp: return tr::lng_call_status_hanging(tr::now);
		case State::Ended:
		case State::EndedByOtherDevice: return tr::lng_call_status_ended(tr::now);
		case State::ExchangingKeys: return tr::lng_call_status_exchanging(tr::now);
		case State::Waiting: return tr::lng_call_status_waiting(tr::now);
		case State::Requesting: return tr::lng_call_status_requesting(tr::now);
		case State::WaitingIncoming:
			return (_call->conferenceInvite()
				? tr::lng_call_status_group_invite(tr::now)
				: tr::lng_call_status_incoming(tr::now));
		case State::Ringing: return tr::lng_call_status_ringing(tr::now);
		case State::Busy: return tr::lng_call_status_busy(tr::now);
		case State::WaitingUserConfirmation: return tr::lng_call_status_sure(tr::now);
		}
		Unexpected("State in stateChanged()");
	};
	_status->setText(statusText());
	updateStatusGeometry();
}

void Panel::updateTextColors() {
	const auto statusFg = _rateCall
		? st::callName.textFg
		: st::callStatus.textFg;
	if (!_background) {
		_name->setTextColorOverride(std::nullopt);
		_status->setTextColorOverride(_rateCall
			? std::make_optional(statusFg->c)
			: std::nullopt);
		if (_rateCall) {
			_rateCall->setTextColorOverride(std::nullopt);
		}
		return;
	}
	_name->setTextColorOverride(
		_background->textColorOverride(st::callName.textFg));
	auto status = _background->textColorOverride(statusFg);
	if (_rateCall && !status) {
		status = statusFg->c;
	}
	_status->setTextColorOverride(status);
	if (_rateCall) {
		_rateCall->setTextColorOverride(
			_background->textColorOverride(st::callRateTitle.textFg));
		_rateCall->setCardOverlay(_background->cardOverlay());
	}
}

void Panel::startDurationUpdateTimer(crl::time currentDuration) {
	auto msTillNextSecond = 1000 - (currentDuration % 1000);
	_updateDurationTimer.callOnce(msTillNextSecond + 5);
}

} // namespace Calls

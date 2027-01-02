/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/group/calls_group_panel.h"

#include "api/api_chat_participants.h" // api().kick.
#include "apiwrap.h" // api().kick.
#include "base/platform/base_platform_info.h"
#include "base/event_filter.h"
#include "base/qt_signal_producer.h"
#include "base/unixtime.h"
#include "calls/group/ui/calls_group_scheduled_labels.h"
#include "calls/group/ui/desktop_capture_choose_source.h"
#include "calls/group/calls_group_common.h"
#include "calls/group/calls_group_invite_controller.h"
#include "calls/group/calls_group_members.h"
#include "calls/group/calls_group_menu.h"
#include "calls/group/calls_group_message_field.h"
#include "calls/group/calls_group_messages.h"
#include "calls/group/calls_group_messages_ui.h"
#include "calls/group/calls_group_settings.h"
#include "calls/group/calls_group_toasts.h"
#include "calls/group/calls_group_viewport.h"
#include "calls/calls_emoji_fingerprint.h"
#include "calls/calls_window.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_file_origin.h"
#include "data/data_group_call.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "info/profile/info_profile_values.h" // Info::Profile::Value.
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "menu/menu_send.h"
#include "platform/platform_window_title.h"
#include "ui/chat/group_call_bar.h"
#include "ui/controls/call_button.h"
#include "ui/controls/call_mute_button.h"
#include "ui/image/image_prepare.h"
#include "ui/layers/generic_box.h"
#include "ui/platform/ui_platform_utility.h"
#include "ui/platform/ui_platform_window_title.h" // TitleLayout
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/dropdown_menu.h"
#include "ui/widgets/rp_window.h"
#include "ui/widgets/tooltip.h"
#include "ui/integration.h"
#include "ui/painter.h"
#include "ui/round_rect.h"
#include "webrtc/webrtc_audio_input_tester.h"
#include "webrtc/webrtc_create_adm.h"
#include "webrtc/webrtc_environment.h"
#include "window/window_unlock_passcode_box.h"

#include "styles/style_calls.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"

#include <QtWidgets/QApplication>
#include <QtGui/QWindow>
#include <QtGui/QScreen>

namespace Calls::Group {
namespace {

constexpr auto kSpacePushToTalkDelay = crl::time(250);
constexpr auto kRecordingAnimationDuration = crl::time(1200);
constexpr auto kRecordingOpacity = 0.6;
constexpr auto kStartNoConfirmation = TimeId(10);
constexpr auto kControlsBackgroundOpacity = 0.8;
constexpr auto kOverrideActiveColorBgAlpha = 172;
constexpr auto kHideControlsTimeout = 5 * crl::time(1000);
constexpr auto kMembersColumnSlideDuration = crl::time(200);

class Show final : public ChatHelpers::Show {
public:
	Show(not_null<Panel*> panel, std::shared_ptr<Ui::Show> base)
	: _panel(panel)
	, _base(std::move(base)) {
	}

	void activate() override {
		if (const auto panel = _panel.get()) {
			if (!panel->window()->isHidden()) {
				panel->window()->activateWindow();
			}
		}
	}

	void showOrHideBoxOrLayer(
			std::variant<
				v::null_t,
				object_ptr<Ui::BoxContent>,
				std::unique_ptr<Ui::LayerWidget>> &&layer,
			Ui::LayerOptions options,
			anim::type animated) const override {
		_base->showOrHideBoxOrLayer(
			std::move(layer),
			options,
			anim::type::normal);
	}
	not_null<QWidget*> toastParent() const override {
		return _base->toastParent();
	}
	bool valid() const override {
		return _panel.get() != nullptr;
	}
	operator bool() const override {
		return valid();
	}

	Main::Session &session() const override {
		const auto panel = _panel.get();
		Assert(panel != nullptr);

		return panel->call()->peer()->session();
	}
	bool paused(ChatHelpers::PauseReason reason) const override {
		const auto panel = _panel.get();
		if (!panel) {
			return false;
		} else if (panel->window()->isHidden()
			|| (!panel->window()->isFullScreen()
				&& !panel->window()->isActiveWindow())) {
			return true;
		} else if (reason < ChatHelpers::PauseReason::Layer
			&& panel->callWindow()->topShownLayer() != nullptr) {
			return true;
		}
		return false;
	}
	rpl::producer<> pauseChanged() const override {
		return rpl::never<>();
	}

	rpl::producer<bool> adjustShadowLeft() const override {
		return rpl::single(false);
	}
	SendMenu::Details sendMenuDetails() const override {
		return { SendMenu::Type::Disabled };
	}

	bool showMediaPreview(
			Data::FileOrigin origin,
			not_null<DocumentData*> document) const override {
		return false; // #TODO stories
	}
	bool showMediaPreview(
			Data::FileOrigin origin,
			not_null<PhotoData*> photo) const override {
		return false; // #TODO stories
	}

	void processChosenSticker(
			ChatHelpers::FileChosen &&chosen) const override {
		//_panel->emojiChosen(std::move(chosen));
	}

private:
	const base::weak_ptr<Panel> _panel;
	const std::shared_ptr<Ui::Show> _base;

};

} // namespace

struct Panel::ControlsBackgroundNarrow {
	explicit ControlsBackgroundNarrow(not_null<QWidget*> parent)
	: shadow(parent)
	, blocker(parent) {
	}

	Ui::RpWidget shadow;
	Ui::RpWidget blocker;
	int shadowHeight = 0;
};

Panel::Panel(not_null<GroupCall*> call)
: Panel(call, ConferencePanelMigration()) {
}

Panel::Panel(not_null<GroupCall*> call, ConferencePanelMigration info)
: _call(call)
, _peer(call->peer())
, _window(info.window ? info.window : std::make_shared<Window>())
, _viewport(
	std::make_unique<Viewport>(
		widget(),
		PanelMode::Wide,
		_window->backend()))
, _mute(std::make_unique<Ui::CallMuteButton>(
	widget(),
	st::callMuteButton,
	Core::App().appDeactivatedValue(),
	Ui::CallMuteButtonState{
		.text = (_call->scheduleDate()
			? tr::lng_group_call_start_now(tr::now)
			: tr::lng_group_call_connecting(tr::now)),
		.type = (!_call->scheduleDate()
			? Ui::CallMuteButtonType::Connecting
			: _peer->canManageGroupCall()
			? Ui::CallMuteButtonType::ScheduledCanStart
			: _call->scheduleStartSubscribed()
			? Ui::CallMuteButtonType::ScheduledNotify
			: Ui::CallMuteButtonType::ScheduledSilent),
		.expandType = ((_call->scheduleDate() || !_call->rtmp())
			? Ui::CallMuteButtonExpandType::None
			: Ui::CallMuteButtonExpandType::Normal),
	}))
, _hangup(widget(), st::groupCallHangup)
, _stickedTooltipsShown(Core::App().settings().hiddenGroupCallTooltips()
	& ~StickedTooltip::Microphone) // Always show tooltip about mic.
, _messages(std::make_unique<MessagesUi>(
	widget(),
	uiShow(),
	MessagesMode::GroupCall,
	_call->messages()->listValue(),
	nullptr,
	_call->messages()->idUpdates(),
	_call->canManageValue(),
	_call->messagesEnabledValue(),
	[=](QPoint globalPosition) {
		return _messageField
			&& _messageField->ownsReactionPanelInput(globalPosition);
	}))
, _toasts(std::make_unique<Toasts>(this))
, _controlsBackgroundColor([] {
	auto result = st::groupCallBg->c;
	result.setAlphaF(kControlsBackgroundOpacity);
	return result;
})
, _hideControlsTimer([=] {
	if (_rtmpFull || fullscreenForScreencastOnly()) {
		toggleWideControls(false);
	}
}) {
	_viewport->widget()->hide();
	if (!_viewport->requireARGB32()) {
		_call->setNotRequireARGB32();
	}

	SubscribeToMigration(
		_peer,
		lifetime(),
		[=](not_null<ChannelData*> channel) { migrate(channel); });
	setupRealCallViewers();

	initWindow();
	initWidget();
	initControls();
	initLayout(info);
	showAndActivate();
}

Panel::~Panel() {
	_menu.destroy();
	_viewport = nullptr;
}

void Panel::setupRealCallViewers() {
	_call->real(
	) | rpl::on_next([=](not_null<Data::GroupCall*> real) {
		subscribeToChanges(real);
	}, lifetime());
}

not_null<GroupCall*> Panel::call() const {
	return _call;
}

bool Panel::isVisible() const {
	return window()->isVisible()
		&& !(window()->windowState() & Qt::WindowMinimized);
}

bool Panel::isActive() const {
	return window()->isActiveWindow() && isVisible();
}

std::shared_ptr<ChatHelpers::Show> Panel::uiShow() {
	if (!_cachedShow) {
		_cachedShow = std::make_shared<Show>(this, _window->uiShow());
	}
	return _cachedShow;
}

void Panel::minimize() {
	window()->setWindowState(window()->windowState() | Qt::WindowMinimized);
}

void Panel::close() {
	window()->close();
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

void Panel::migrate(not_null<ChannelData*> channel) {
	_peer = channel;
	_peerLifetime.destroy();
	subscribeToPeerChanges();
	_title.destroy();
	_titleSeparator.destroy();
	_viewers.destroy();
	refreshTitle();
}

void Panel::subscribeToPeerChanges() {
	Info::Profile::NameValue(
		_peer
	) | rpl::on_next([=](const QString &name) {
		window()->setTitle(name);
	}, _peerLifetime);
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

void Panel::chooseSourceAccepted(
		const QString &deviceId,
		bool withAudio) {
	_call->toggleScreenSharing(deviceId, withAudio);
}

void Panel::chooseSourceStop() {
	_call->toggleScreenSharing(std::nullopt);
}

void Panel::initWindow() {
	window()->setAttribute(Qt::WA_OpaquePaintEvent);
	window()->setAttribute(Qt::WA_NoSystemBackground);
	window()->setTitleStyle(st::groupCallTitle);

	if (_call->conference()) {
		titleText() | rpl::on_next([=](const QString &text) {
			window()->setTitle(text);
		}, lifetime());
	} else {
		subscribeToPeerChanges();
	}

	const auto wasFullscreen = std::make_shared<bool>(
		(window()->windowState() & Qt::WindowFullScreen) != 0);
	const auto updateFullScreen = [=] {
		const auto state = window()->windowState();
		const auto fullscreen = ((state & Qt::WindowFullScreen) != 0);
		const auto maximized = ((state & Qt::WindowMaximized) != 0);
		const auto full = (fullscreen || maximized);
		if (!fullscreen) {
			_screencastOnlyInFullscreen = false;
		} else if (!*wasFullscreen && fullscreenForScreencast()) {
			_screencastOnlyInFullscreen = true;
		}
		*wasFullscreen = fullscreen;
		_rtmpFull = _call->rtmp() && full;
		_fullScreenOrMaximized = full;
		if (_subtitle && fullscreenForScreencastOnly()) {
			_subtitle.destroy();
		}
		updateControlsGeometry();
		if (fullscreenForScreencastOnly()) {
			_hideControlsTimer.callOnce(kHideControlsTimeout);
			toggleWideControls(true);
		} else if (!_rtmpFull) {
			_hideControlsTimer.cancel();
			toggleWideControls(_viewport->widget()->underMouse());
		}
	};
	base::install_event_filter(window().get(), [=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Close && handleClose()) {
			e->ignore();
			return base::EventFilterResult::Cancel;
		} else if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
			const auto key = static_cast<QKeyEvent*>(e.get())->key();
			if (_call->rtmp() && key == Qt::Key_Space) {
				_call->pushToTalk(
					e->type() == QEvent::KeyPress,
					kSpacePushToTalkDelay);
		} else if ((type == QEvent::KeyPress)
			&& (key == Qt::Key_Escape)
			&& (window()->isFullScreen()
				|| _fullScreenOrMaximized.current())) {
			toggleFullScreen(false);
		}
		} else if (type == QEvent::WindowStateChange) {
			const auto was = static_cast<QWindowStateChangeEvent*>(
				e.get())->oldState();
			updateFullScreen();
			if ((was & Qt::WindowFullScreen)
				!= (window()->windowState() & Qt::WindowFullScreen)) {
				updateControlsGeometry();
			}
		}
		return base::EventFilterResult::Continue;
	}, lifetime());
	updateFullScreen();

	const auto guard = base::make_weak(this);
	window()->setBodyTitleArea([=](QPoint widgetPoint) {
		using Flag = Ui::WindowTitleHitTestFlag;
		if (!guard) {
			return (Flag::None | Flag(0));
		}
		if (fullscreenForScreencast()
			&& _viewport->widget()->geometry().contains(widgetPoint)) {
			return window()->isFullScreen()
				? (Flag::None | Flag(0))
				: (Flag::FullScreen | Flag(0));
		}
		const auto titleRect = QRect(
			0,
			0,
			widget()->width(),
			(mode() == PanelMode::Wide
				? st::groupCallWideContentTop
				: st::groupCallMembersTop));
		const auto moveable = (titleRect.contains(widgetPoint)
			&& (!_menuToggle || !_menuToggle->geometry().contains(widgetPoint))
			&& (!_menu || !_menu->geometry().contains(widgetPoint))
			&& (!_recordingMark || !_recordingMark->geometry().contains(widgetPoint))
			&& ranges::none_of(titleButtons(), [&](not_null<Ui::IconButton*> button) {
				return titleButtonRect(button).contains(widgetPoint);
			}));
		if (!moveable) {
			return (Flag::None | Flag(0));
		}
		const auto shown = _window->topShownLayer();
		return (!shown || !shown->geometry().contains(widgetPoint))
			? (Flag::Move
				| Flag::Menu
				| (fullscreenForScreencast()
					? Flag::FullScreen
					: Flag::Maximize))
			: Flag::None;
	});

	_call->hasVideoWithFramesValue(
	) | rpl::on_next([=] {
		updateMode();
	}, lifetime());

	_window->maximizeRequests() | rpl::on_next([=](bool maximized) {
		if (_call->rtmp() || fullscreenForScreencast()) {
			_screencastOnlyInFullscreen = false;
			toggleFullScreen(maximized);
		} else {
			window()->setWindowState(maximized
				? Qt::WindowMaximized
				: Qt::WindowNoState);
		}
	}, lifetime());

	_window->showingLayer() | rpl::on_next([=] {
		hideStickedTooltip(StickedTooltipHide::Unavailable);
	}, lifetime());

	_window->setControlsStyle(st::groupCallTitle);
	_window->togglePowerSaveBlocker(true);

	uiShow()->hideLayer(anim::type::instant);
}

void Panel::initWidget() {
	widget()->setMouseTracking(true);

	widget()->paintRequest(
	) | rpl::on_next([=](QRect clip) {
		paint(clip);
	}, lifetime());

	widget()->sizeValue(
	) | rpl::skip(1) | rpl::on_next([=](QSize size) {
		if (!updateMode()) {
			updateControlsGeometry();
		}

		// some geometries depends on _controls->controls.geometry,
		// which is not updated here yet.
		crl::on_main(this, [=] { updateControlsGeometry(); });
	}, lifetime());
}

void Panel::toggleMessageTyping() {
	const auto typing = !_messageTyping.current();
	if (_messageField) {
		_messageField->toggle(typing);
	} else if (typing) {
		_messageField = std::make_unique<MessageField>(
			widget(),
			uiShow(),
			_call->conference() ? nullptr : _call->peer().get());

		updateButtonsGeometry();
		_messageField->toggle(true);

		_messageField->submitted(
		) | rpl::on_next([=](TextWithTags text) {
			_call->sendMessage(std::move(text));

			_messageField->toggle(false);
			_messageTyping = false;
			updateWideControlsVisibility();
		}, _messageField->lifetime());

		_messageField->heightValue() | rpl::on_next([=] {
			updateButtonsGeometry();
		}, _messageField->lifetime());

		_messageField->closeRequests() | rpl::on_next([=] {
			if (_messageTyping.current()) {
				toggleMessageTyping();
			}
		}, _messageField->lifetime());

		_messageField->closed() | rpl::on_next([=] {
			_messageField = nullptr;
			updateButtonsGeometry();
		}, _messageField->lifetime());
	}
	_messageTyping = typing;
	updateWideControlsVisibility();
}

void Panel::endCall() {
	if (!_call->canManage()) {
		_call->hangup();
		return;
	}
	uiShow()->showBox(Box(
		LeaveBox,
		_call,
		false,
		BoxContext::GroupCallPanel));
}

void Panel::startScheduledNow() {
	const auto date = _call->scheduleDate();
	const auto now = base::unixtime::now();
	if (!date) {
		return;
	} else if (now + kStartNoConfirmation >= date) {
		_call->startScheduledNow();
	} else {
		const auto box = std::make_shared<base::weak_qptr<Ui::GenericBox>>();
		const auto done = [=] {
			if (*box) {
				(*box)->closeBox();
			}
			_call->startScheduledNow();
		};
		auto owned = ConfirmBox({
			.text = (_call->peer()->isBroadcast()
				? tr::lng_group_call_start_now_sure_channel
				: tr::lng_group_call_start_now_sure)(),
			.confirmed = done,
			.confirmText = tr::lng_group_call_start_now(),
		});
		*box = owned.data();
		uiShow()->showBox(std::move(owned));
	}
}

void Panel::initControls() {
	_mute->clicks(
	) | rpl::filter([=](Qt::MouseButton button) {
		return (button == Qt::LeftButton);
	}) | rpl::on_next([=] {
		if (_call->scheduleDate()) {
			if (_call->canManage()) {
				startScheduledNow();
			} else if (const auto real = _call->lookupReal()) {
				_call->toggleScheduleStartSubscribed(
					!real->scheduleStartSubscribed());
			}
			return;
		} else if (_call->rtmp()) {
			toggleFullScreen();
			return;
		}

		const auto oldState = _call->muted();
		const auto newState = (oldState == MuteState::ForceMuted)
			? (_call->conference()
				? MuteState::ForceMuted
				: MuteState::RaisedHand)
			: (oldState == MuteState::RaisedHand)
			? MuteState::RaisedHand
			: (oldState == MuteState::Muted)
			? MuteState::Active
			: MuteState::Muted;
		_call->setMutedAndUpdate(newState);
	}, _mute->lifetime());

	initShareAction();
	createMessageButton();
	refreshLeftButton();
	refreshVideoButtons();
	if (!Platform::IsWayland()) {
		createPinOnTop();
	}
	if (_call->rtmp()) {
		setupFullScreenBehavior();
	}

	rpl::combine(
		_mode.value(),
		_call->canManageValue()
	) | rpl::on_next([=] {
		refreshTopButton();
	}, lifetime());

	trackSideButton(_hangup.data());
	_hangup->setClickedCallback([=] { endCall(); });
	_hangup->setAccessibleName(tr::lng_group_call_leave(tr::now));

	const auto scheduleDate = _call->scheduleDate();
	if (scheduleDate) {
		auto changes = _call->real(
		) | rpl::map([=](not_null<Data::GroupCall*> real) {
			return real->scheduleDateValue();
		}) | rpl::flatten_latest();

		setupScheduledLabels(rpl::single(
			scheduleDate
		) | rpl::then(rpl::duplicate(changes)));

		auto started = std::move(changes) | rpl::filter([](TimeId date) {
			return (date == 0);
		}) | rpl::take(1);

		rpl::merge(
			rpl::duplicate(started) | rpl::to_empty,
			_peer->session().changes().peerFlagsValue(
				_peer,
				Data::PeerUpdate::Flag::Username
			) | rpl::skip(1) | rpl::to_empty
		) | rpl::on_next([=] {
			refreshLeftButton();
			updateControlsGeometry();
		}, _callLifetime);

		std::move(started) | rpl::on_next([=] {
			refreshVideoButtons();
			updateButtonsStyles();
			setupMembers();
		}, _callLifetime);
	}

	_call->stateValue(
	) | rpl::before_next([=] {
		showStickedTooltip();
	}) | rpl::filter(&GroupCall::IsEnding) | rpl::on_next([=] {
		closeBeforeDestroy();
	}, _callLifetime);

	_call->levelUpdates(
	) | rpl::filter([=](const LevelUpdate &update) {
		return update.me;
	}) | rpl::on_next([=](const LevelUpdate &update) {
		_mute->setLevel(update.value);
	}, _callLifetime);

	_call->real(
	) | rpl::on_next([=](not_null<Data::GroupCall*> real) {
		setupRealMuteButtonState(real);
	}, _callLifetime);

	refreshControlsBackground();
}

void Panel::toggleFullScreen() {
	toggleFullScreen(
		!_fullScreenOrMaximized.current() && !window()->isFullScreen());
}

void Panel::toggleFullScreen(bool fullscreen) {
	if (!fullscreen) {
		_screencastOnlyInFullscreen = false;
	}
	if (fullscreen) {
		window()->showFullScreen();
	} else {
		window()->showNormal();
	}
}

void Panel::refreshLeftButton() {
	const auto share = _call->scheduleDate()
		&& _peer->isBroadcast()
		&& _peer->asChannel()->hasUsername();
	if ((share && _callShare) || (!share && _settings)) {
		return;
	}
	if (share) {
		_settings.destroy();
		_callShare.create(widget(), st::groupCallShare);
		trackSideButton(_callShare.data());
		_callShare->setClickedCallback(_callShareLinkCallback);
		_callShare->setAccessibleName(tr::lng_group_call_invite(tr::now));
	} else {
		_callShare.destroy();
		_settings.create(widget(), st::groupCallSettings);
		trackSideButton(_settings.data());
		_settings->setClickedCallback([=] {
			uiShow()->showBox(Box(SettingsBox, _call));
		});
		_settings->setAccessibleName(tr::lng_group_call_settings_title(tr::now));
		trackControls(_trackControls, true);
	}
	const auto raw = _callShare ? _callShare.data() : _settings.data();
	raw->show();
	raw->setColorOverrides(_mute->colorOverrides());
	updateButtonsStyles();
}

rpl::producer<Ui::CallButtonColors> Panel::toggleableOverrides(
		rpl::producer<bool> active) {
	return rpl::combine(
		std::move(active),
		_mute->colorOverrides()
	) | rpl::map([](bool active, Ui::CallButtonColors colors) {
		if (active && colors.bg) {
			colors.bg->setAlpha(kOverrideActiveColorBgAlpha);
		}
		return colors;
	});
}

void Panel::refreshVideoButtons(std::optional<bool> overrideWideMode) {
	const auto create = overrideWideMode.value_or(mode() == PanelMode::Wide)
		|| (!_call->scheduleDate() && _call->videoIsWorking());
	const auto created = _video && _screenShare;
	if (created == create) {
		return;
	} else if (created) {
		_video.destroy();
		_screenShare.destroy();
		if (!overrideWideMode) {
			updateButtonsGeometry();
		}
		return;
	}
	if (!_video) {
		_video.create(
			widget(),
			st::groupCallVideoSmall,
			&st::groupCallVideoActiveSmall);
		_video->show();
		trackSideButton(_video.data());
		_video->setClickedCallback([=] {
			hideStickedTooltip(
				StickedTooltip::Camera,
				StickedTooltipHide::Activated);
			_call->toggleVideo(!_call->isSharingCamera());
		});
		_video->setAccessibleName(tr::lng_call_start_video(tr::now));
		_video->setColorOverrides(
			toggleableOverrides(_call->isSharingCameraValue()));
		_call->isSharingCameraValue(
		) | rpl::on_next([=](bool sharing) {
			if (sharing) {
				hideStickedTooltip(
					StickedTooltip::Camera,
					StickedTooltipHide::Activated);
			}
			_video->setProgress(sharing ? 1. : 0.);
			_video->setAccessibleName(sharing
				? tr::lng_call_stop_video(tr::now)
				: tr::lng_call_start_video(tr::now));
		}, _video->lifetime());
	}
	if (!_screenShare) {
		_screenShare.create(widget(), st::groupCallScreenShareSmall);
		_screenShare->show();
		trackSideButton(_screenShare.data());
		_screenShare->setClickedCallback([=] {
			const auto narrow = (mode() == PanelMode::Default);
			// the wide row keeps the chooser while sharing
			if (narrow && _call->isSharingScreen()) {
				_call->toggleScreenSharing(std::nullopt);
			} else {
				chooseShareScreenSource();
			}
		});
		_screenShare->setAccessibleName(tr::lng_group_call_screen_share_start(tr::now));
		_screenShare->setColorOverrides(
			toggleableOverrides(_call->isSharingScreenValue()));
		_call->isSharingScreenValue(
		) | rpl::on_next([=](bool sharing) {
			_screenShare->setProgress(sharing ? 1. : 0.);
			_screenShare->setAccessibleName(sharing
				? tr::lng_group_call_screen_share_stop(tr::now)
				: tr::lng_group_call_screen_share_start(tr::now));
		}, _screenShare->lifetime());
	}
	if (!_wideMenu && _call->rtmp()) {
		_wideMenu.create(widget(), st::groupCallMenuToggleSmall);
		_wideMenu->show();
		_wideMenu->setClickedCallback([=] { showMainMenu(); });
		_wideMenu->setAccessibleName(tr::lng_sr_group_call_menu(tr::now));
		_wideMenu->setColorOverrides(
			toggleableOverrides(_wideMenuShown.value()));
	}
	updateButtonsStyles();
	updateButtonsGeometry();
	raiseControls();
}

void Panel::createMessageButton() {
	if (!_message) {
		_message.create(
			widget(),
			st::groupCallMessageSmall,
			&st::groupCallMessageActiveSmall);
		_message->show();
		trackSideButton(_message.data());
		_message->setClickedCallback([=] { toggleMessageTyping(); });
		_message->setAccessibleName(tr::lng_group_call_message(tr::now));
		_message->setColorOverrides(
			toggleableOverrides(_messageTyping.value()));
	}
}

void Panel::hideStickedTooltip(StickedTooltipHide hide) {
	if (!_stickedTooltipClose || !_niceTooltipControl) {
		return;
	}
	if (_niceTooltipControl.data() == _video.data()) {
		hideStickedTooltip(StickedTooltip::Camera, hide);
	} else if (_niceTooltipControl.data() == _mute->outer().get()) {
		hideStickedTooltip(StickedTooltip::Microphone, hide);
	}
}

void Panel::hideStickedTooltip(
		StickedTooltip type,
		StickedTooltipHide hide) {
	if (hide != StickedTooltipHide::Unavailable) {
		_stickedTooltipsShown |= type;
		if (hide == StickedTooltipHide::Discarded) {
			Core::App().settings().setHiddenGroupCallTooltip(type);
			Core::App().saveSettingsDelayed();
		}
	}
	const auto control = (type == StickedTooltip::Camera)
		? _video.data()
		: (type == StickedTooltip::Microphone)
		? _mute->outer().get()
		: nullptr;
	if (_niceTooltipControl.data() == control) {
		hideNiceTooltip();
	}
}

void Panel::hideNiceTooltip() {
	if (!_niceTooltip) {
		return;
	}
	_stickedTooltipClose = nullptr;
	_niceTooltip.release()->toggleAnimated(false);
	_niceTooltipControl = nullptr;
}

void Panel::initShareAction() {
	auto [shareLinkCallback, shareLinkLifetime] = ShareInviteLinkAction(
		_peer,
		uiShow());
	_callShareLinkCallback = [=, callback = std::move(shareLinkCallback)] {
		if (::Window::ShowUnlockPasscodeBox(
				uiShow(),
				DarkUnlockPasscodeBoxStyle(),
				crl::guard(this, [=] { _callShareLinkCallback(); }))) {
			return;
		}
		if (_call->lookupReal()) {
			callback();
		}
	};
	lifetime().add(std::move(shareLinkLifetime));
}

void Panel::setupRealMuteButtonState(not_null<Data::GroupCall*> real) {
	using namespace rpl::mappers;
	rpl::combine(
		_call->mutedValue() | MapPushToTalkToActive(),
		_call->instanceStateValue(),
		real->scheduleDateValue(),
		real->scheduleStartSubscribedValue(),
		_call->canManageValue(),
		_mode.value(),
		_fullScreenOrMaximized.value()
	) | rpl::distinct_until_changed(
	) | rpl::filter(
		_2 != GroupCall::InstanceState::TransitionToRtc
	) | rpl::on_next([=](
			MuteState mute,
			GroupCall::InstanceState state,
			TimeId scheduleDate,
			bool scheduleStartSubscribed,
			bool canManage,
			PanelMode mode,
			bool fullScreenOrMaximized) {
		const auto wide = (mode == PanelMode::Wide);
		using Type = Ui::CallMuteButtonType;
		using ExpandType = Ui::CallMuteButtonExpandType;
		const auto text = (wide
				? QString()
				: scheduleDate
				? (canManage
					? tr::lng_group_call_start_now(tr::now)
					: scheduleStartSubscribed
					? tr::lng_group_call_cancel_reminder(tr::now)
					: tr::lng_group_call_set_reminder(tr::now))
				: state == GroupCall::InstanceState::Disconnected
				? tr::lng_group_call_connecting(tr::now)
				: mute == MuteState::ForceMuted
				? tr::lng_group_call_force_muted(tr::now)
				: mute == MuteState::RaisedHand
				? tr::lng_group_call_raised_hand(tr::now)
				: mute == MuteState::Muted
				? tr::lng_group_call_unmute(tr::now)
				: tr::lng_group_call_you_are_live(tr::now));
		_mute->outer()->setAccessibleName(text);
		_mute->setState(Ui::CallMuteButtonState{
			.text = text,
			.tooltip = ((!scheduleDate && mute == MuteState::Muted)
				? tr::lng_group_call_unmute_sub(tr::now)
				: QString()),
			.type = (scheduleDate
				? (canManage
					? Type::ScheduledCanStart
					: scheduleStartSubscribed
					? Type::ScheduledNotify
					: Type::ScheduledSilent)
				: state == GroupCall::InstanceState::Disconnected
				? Type::Connecting
				: mute == MuteState::ForceMuted
				? (_call->conference()
					? Type::ConferenceForceMuted
					: Type::ForceMuted)
				: mute == MuteState::RaisedHand
				? Type::RaisedHand
				: mute == MuteState::Muted
				? Type::Muted
				: Type::Active),
			.expandType = ((scheduleDate || !_call->rtmp())
				? ExpandType::None
				: fullScreenOrMaximized
				? ExpandType::Expanded
				: ExpandType::Normal),
		});
	}, _callLifetime);
}

void Panel::setupScheduledLabels(rpl::producer<TimeId> date) {
	using namespace rpl::mappers;
	date = std::move(date) | rpl::take_while(_1 != 0);
	_startsWhen.create(
		widget(),
		Ui::StartsWhenText(rpl::duplicate(date)),
		st::groupCallStartsWhen);
	auto countdownCreated = std::move(
		date
	) | rpl::map([=](TimeId date) {
		_countdownData = std::make_shared<Ui::GroupCallScheduledLeft>(date);
		return rpl::empty;
	}) | rpl::start_spawning(lifetime());

	_countdown = Ui::CreateGradientLabel(widget(), rpl::duplicate(
		countdownCreated
	) | rpl::map([=] {
		return _countdownData->text(
			Ui::GroupCallScheduledLeft::Negative::Ignore);
	}) | rpl::flatten_latest());

	_startsIn.create(
		widget(),
		rpl::conditional(
			std::move(
				countdownCreated
			) | rpl::map(
				[=] { return _countdownData->late(); }
			) | rpl::flatten_latest(),
			tr::lng_group_call_late_by(),
			tr::lng_group_call_starts_in()),
		st::groupCallStartsIn);

	const auto top = [=] {
		const auto muteTop = widget()->height() - st::groupCallMuteBottomSkip;
		const auto membersTop = st::groupCallMembersTop;
		const auto height = st::groupCallScheduledBodyHeight;
		return (membersTop + (muteTop - membersTop - height) / 2);
	};
	rpl::combine(
		widget()->sizeValue(),
		_startsIn->widthValue()
	) | rpl::on_next([=](QSize size, int width) {
		_startsIn->move(
			(size.width() - width) / 2,
			top() + st::groupCallStartsInTop);
	}, _startsIn->lifetime());

	rpl::combine(
		widget()->sizeValue(),
		_startsWhen->widthValue()
	) | rpl::on_next([=](QSize size, int width) {
		_startsWhen->move(
			(size.width() - width) / 2,
			top() + st::groupCallStartsWhenTop);
	}, _startsWhen->lifetime());

	rpl::combine(
		widget()->sizeValue(),
		_countdown->widthValue()
	) | rpl::on_next([=](QSize size, int width) {
		_countdown->move(
			(size.width() - width) / 2,
			top() + st::groupCallCountdownTop);
	}, _startsWhen->lifetime());
}

PanelMode Panel::mode() const {
	return _mode.current();
}

void Panel::setupMembers() {
	if (_members) {
		return;
	}

	_startsIn.destroy();
	_countdown.destroy();
	_startsWhen.destroy();

	_members.create(widget(), _call, mode(), _window->backend());

	setupVideo(_viewport.get());
	setupVideo(_members->viewport());
	_viewport->mouseInsideValue(
	) | rpl::filter([=] {
		return !_rtmpFull;
	}) | rpl::on_next([=](bool inside) {
		if (fullscreenForScreencastOnly()) {
			if (inside) {
				_hideControlsTimer.callOnce(kHideControlsTimeout);
				toggleWideControls(true);
			} else {
				_hideControlsTimer.cancel();
				toggleWideControls(false);
			}
		} else {
			_hideControlsTimer.cancel();
			toggleWideControls(inside);
		}
	}, _viewport->lifetime());

	_viewport->rp()->events(
	) | rpl::filter([=](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseMove);
	}) | rpl::on_next([=] {
		if (fullscreenForScreencastOnly()) {
			_hideControlsTimer.callOnce(kHideControlsTimeout);
			toggleWideControls(true);
		}
	}, _viewport->lifetime());

	_members->show();

	setupEmptyRtmp();
	refreshControlsBackground();
	raiseControls();

	_members->desiredHeightValue(
	) | rpl::on_next([=] {
		updateMembersGeometry();
	}, _members->lifetime());

	_members->toggleMuteRequests(
	) | rpl::on_next([=](MuteRequest request) {
		_call->toggleMute(request);
	}, _callLifetime);

	_members->changeVolumeRequests(
	) | rpl::on_next([=](VolumeRequest request) {
		_call->changeVolume(request);
	}, _callLifetime);

	_members->kickParticipantRequests(
	) | rpl::on_next([=](not_null<PeerData*> participantPeer) {
		kickParticipant(participantPeer);
	}, _callLifetime);

	_members->addMembersRequests(
	) | rpl::on_next([=] {
		if (_call->conference()) {
			addMembers();
		} else if (!_peer->isBroadcast()
			&& Data::CanSend(_peer, ChatRestriction::SendOther, false)
			&& _call->joinAs()->isSelf()) {
			addMembers();
		} else if (const auto channel = _peer->asChannel()) {
			if (channel->hasUsername()) {
				_callShareLinkCallback();
			}
		}
	}, _callLifetime);

	_members->shareLinkRequests(
	) | rpl::on_next(shareConferenceLinkCallback(), _callLifetime);

	_call->videoEndpointLargeValue(
	) | rpl::on_next([=](const VideoEndpoint &large) {
		if (large && mode() != PanelMode::Wide) {
			enlargeVideo();
		}
		_viewport->showLarge(large);
		updateControlsGeometry();
		if (_screencastOnlyInFullscreen
			&& !fullscreenForScreencastOnly()) {
			_screencastOnlyInFullscreen = false;
			_hideControlsTimer.cancel();
			if (!_rtmpFull) {
				toggleWideControls(true);
			}
		}
	}, _callLifetime);
}

Fn<void()> Panel::shareConferenceLinkCallback() {
	return crl::guard(this, [=] { shareConferenceLink(); });
}

void Panel::shareConferenceLink() {
	Expects(_call->conference());

	if (::Window::ShowUnlockPasscodeBox(
			uiShow(),
			DarkUnlockPasscodeBoxStyle(),
			crl::guard(this, [=] { shareConferenceLink(); }))) {
		return;
	}
	ShowConferenceCallLinkBox(uiShow(), _call->sharedCall(), {
		.st = DarkConferenceCallLinkStyle(),
	});
}

void Panel::migrationShowShareLink() {
	ShowConferenceCallLinkBox(
		uiShow(),
		_call->sharedCall(),
		{ .st = DarkConferenceCallLinkStyle() });
}

void Panel::migrationInviteUsers(std::vector<InviteRequest> users) {
	const auto done = [=](InviteResult result) {
		uiShow()->showToast({ ComposeInviteResultToast(result) });
	};
	_call->inviteUsers(std::move(users), crl::guard(this, done));
}

void Panel::enlargeVideo() {
	// This is called from videoEndpointLargeValue(), so it can happen at any
	// moment - including while the last monitor is being removed, when
	// QGuiApplication has no screens at all and screen() is nullptr.
	const auto screen = window()->screen();
	if (!screen) {
		return;
	}
	_lastSmallGeometry = window()->geometry();

	const auto available = screen->availableGeometry();
	const auto width = std::max(
		window()->width(),
		std::max(
			std::min(available.width(), st::groupCallWideModeSize.width()),
			st::groupCallWideModeWidthMin));
	const auto height = std::max(
		window()->height(),
		std::min(available.height(), st::groupCallWideModeSize.height()));
	auto geometry = QRect(window()->pos(), QSize(width, height));
	if (geometry.x() < available.x()) {
		geometry.moveLeft(std::min(available.x(), window()->x()));
	}
	if (geometry.x() + geometry.width()
		> available.x() + available.width()) {
		geometry.moveLeft(std::max(
			available.x() + available.width(),
			window()->x() + window()->width()) - geometry.width());
	}
	if (geometry.y() < available.y()) {
		geometry.moveTop(std::min(available.y(), window()->y()));
	}
	if (geometry.y() + geometry.height() > available.y() + available.height()) {
		geometry.moveTop(std::max(
			available.y() + available.height(),
			window()->y() + window()->height()) - geometry.height());
	}
	if (_lastLargeMaximized) {
		window()->setWindowState(
			window()->windowState() | Qt::WindowMaximized);
	} else {
		window()->setGeometry((_lastLargeGeometry
			&& available.intersects(*_lastLargeGeometry))
			? *_lastLargeGeometry
			: geometry);
	}
}

void Panel::raiseControls() {
	if (_controlsBackgroundWide) {
		_controlsBackgroundWide->raise();
	}
	if (_controlsBackgroundNarrow) {
		_controlsBackgroundNarrow->shadow.raise();
		_controlsBackgroundNarrow->blocker.raise();
	}
	const auto buttons = {
		&_settings,
		&_callShare,
		&_screenShare,
		&_wideMenu,
		&_video,
		&_message,
		&_hangup
	};
	for (const auto button : buttons) {
		if (const auto raw = button->data()) {
			raw->raise();
		}
	}
	_mute->raise();
	if (_titleBackground) {
		_titleBackground->raise();
	}
	if (_title) {
		_title->raise();
	}
	if (_viewers) {
		_titleSeparator->raise();
		_viewers->raise();
	}
	if (_menuToggle) {
		_menuToggle->raise();
	}
	if (_recordingMark) {
		_recordingMark->raise();
	}
	if (_pinOnTop) {
		_pinOnTop->raise();
	}
	if (_titleColumn) {
		_titleColumn->raise();
	}
	if (_titleMenu) {
		_titleMenu->raise();
	}
	_messages->raise();
	if (_messageField) {
		_messageField->raise();
	}
	_window->raiseLayers();
	if (_niceTooltip) {
		_niceTooltip->raise();
	}
}

void Panel::setupVideo(not_null<Viewport*> viewport) {
	const auto setupTile = [=](
			const VideoEndpoint &endpoint,
			const std::unique_ptr<GroupCall::VideoTrack> &track) {
		using namespace rpl::mappers;
		const auto row = endpoint.rtmp()
			? _members->rtmpFakeRow(GroupCall::TrackPeer(track)).get()
			: _members->lookupRow(GroupCall::TrackPeer(track));
		Assert(row != nullptr);

		auto pinned = rpl::combine(
			_call->videoEndpointLargeValue(),
			_call->videoEndpointPinnedValue()
		) | rpl::map(_1 == endpoint && _2);
		const auto self = (endpoint.peer == _call->joinAs());
		viewport->add(
			endpoint,
			VideoTileTrack{ GroupCall::TrackPointer(track), row },
			GroupCall::TrackSizeValue(track),
			std::move(pinned),
			self,
			_call->shownVideoTracks().contains(endpoint));
	};
	for (const auto &[endpoint, track] : _call->activeVideoTracks()) {
		setupTile(endpoint, track);
	}
	_call->videoStreamActiveUpdates(
	) | rpl::on_next([=](const VideoStateToggle &update) {
		if (update.value) {
			// Add async (=> the participant row is definitely in Members).
			const auto endpoint = update.endpoint;
			crl::on_main(viewport->widget(), [=] {
				const auto &tracks = _call->activeVideoTracks();
				const auto i = tracks.find(endpoint);
				if (i != end(tracks)) {
					setupTile(endpoint, i->second);
				}
			});
		} else {
			// Remove sync.
			viewport->remove(update.endpoint);
		}
	}, viewport->lifetime());

	// Tiles keep a raw row pointer and the members list deletes the rows
	// of participants missing after a full reload before the call marks
	// their endpoints inactive, so drop such tiles while the row lives.
	_members->rowRemoved(
	) | rpl::on_next([=](not_null<MembersRow*> row) {
		viewport->removeByRow(row);
	}, viewport->lifetime());

	viewport->pinToggled(
	) | rpl::on_next([=](bool pinned) {
		_call->pinVideoEndpoint(pinned
			? _call->videoEndpointLarge()
			: VideoEndpoint{});
	}, viewport->lifetime());

	viewport->clicks(
	) | rpl::on_next([=](VideoEndpoint &&endpoint) {
		if (_call->videoEndpointLarge() == endpoint) {
			_call->showVideoEndpointLarge({});
		} else if (_call->videoEndpointPinned()) {
			_call->pinVideoEndpoint(std::move(endpoint));
		} else {
			_call->showVideoEndpointLarge(std::move(endpoint));
		}
	}, viewport->lifetime());

	if (viewport == _viewport.get()) {
		viewport->doubleClicks(
		) | rpl::on_next([=](const VideoEndpoint &endpoint) {
			if (endpoint.type != VideoEndpointType::Screen) {
				return;
			}
			const auto screencastOnly = fullscreenForScreencastOnly();
			if (!window()->isFullScreen()
				|| !screencastOnly
				|| _call->videoEndpointLarge() != endpoint) {
				_call->pinVideoEndpoint(endpoint);
			}
			if (!window()->isFullScreen()) {
				_screencastOnlyInFullscreen = true;
				toggleFullScreen(true);
				return;
			}
			_screencastOnlyInFullscreen = !screencastOnly;
			if (fullscreenForScreencastOnly()) {
				_hideControlsTimer.callOnce(kHideControlsTimeout);
			} else {
				_hideControlsTimer.cancel();
			}
			updateControlsGeometry();
		}, viewport->lifetime());
	}

	viewport->qualityRequests(
	) | rpl::on_next([=](const VideoQualityRequest &request) {
		_call->requestVideoQuality(request.endpoint, request.quality);
	}, viewport->lifetime());
}

void Panel::toggleWideControls(bool shown) {
	if (_showWideControls == shown) {
		return;
	}
	_showWideControls = shown;
	crl::on_main(this, [=] {
		updateWideControlsVisibility();
	});
}

void Panel::updateWideControlsVisibility() {
	const auto shown = _showWideControls
		|| (_stickedTooltipClose != nullptr)
		|| _messageTyping.current();
	if (_wideControlsShown == shown) {
		return;
	}
	_viewport->setCursorShown(
		(!_rtmpFull && !fullscreenForScreencastOnly()) || shown);
	_wideControlsShown = shown;
	_wideControlsAnimation.start(
		[=] { updateButtonsGeometry(); },
		_wideControlsShown ? 0. : 1.,
		_wideControlsShown ? 1. : 0.,
		st::slideWrapDuration);
}

void Panel::subscribeToChanges(not_null<Data::GroupCall*> real) {
	const auto livestream = real->peer()->isBroadcast();
	const auto validateRecordingMark = [=](bool recording) {
		if (!recording && _recordingMark) {
			_recordingMark.destroy();
		} else if (recording && !_recordingMark) {
			struct State {
				Ui::Animations::Simple animation;
				base::Timer timer;
				bool opaque = true;
			};
			_recordingMark.create(widget());
			_recordingMark->show();
			const auto state = _recordingMark->lifetime().make_state<State>();
			const auto size = st::groupCallRecordingMark;
			const auto skip = st::groupCallRecordingMarkSkip;
			_recordingMark->resize(size + 2 * skip, size + 2 * skip);
			_recordingMark->setClickedCallback([=] {
				uiShow()->showToast({ (livestream
					? tr::lng_group_call_is_recorded_channel
					: real->recordVideo()
					? tr::lng_group_call_is_recorded_video
					: tr::lng_group_call_is_recorded)(tr::now) });
			});
			const auto animate = [=] {
				const auto opaque = state->opaque;
				state->opaque = !opaque;
				state->animation.start(
					[=] { _recordingMark->update(); },
					opaque ? 1. : kRecordingOpacity,
					opaque ? kRecordingOpacity : 1.,
					kRecordingAnimationDuration);
			};
			state->timer.setCallback(animate);
			state->timer.callEach(kRecordingAnimationDuration);
			animate();

			_recordingMark->paintRequest(
			) | rpl::on_next([=] {
				auto p = QPainter(_recordingMark.data());
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(st::groupCallMemberMutedIcon);
				p.setOpacity(state->animation.value(
					state->opaque ? 1. : kRecordingOpacity));
				p.drawEllipse(skip, skip, size, size);
			}, _recordingMark->lifetime());
		}
		refreshTitleGeometry();
	};

	using namespace rpl::mappers;
	const auto startedAsVideo = std::make_shared<bool>(real->recordVideo());
	real->recordStartDateChanges(
	) | rpl::map(
		_1 != 0
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool recorded) {
		const auto livestream = _call->peer()->isBroadcast();
		const auto isVideo = real->recordVideo();
		if (recorded) {
			*startedAsVideo = isVideo;
			_call->playSoundRecordingStarted();
		}
		validateRecordingMark(recorded);
		uiShow()->showToast((recorded
			? (livestream
				? tr::lng_group_call_recording_started_channel
				: isVideo
				? tr::lng_group_call_recording_started_video
				: tr::lng_group_call_recording_started)
			: _call->recordingStoppedByMe()
			? ((*startedAsVideo)
				? tr::lng_group_call_recording_saved_video
				: tr::lng_group_call_recording_saved)
			: (livestream
				? tr::lng_group_call_recording_stopped_channel
				: tr::lng_group_call_recording_stopped))(
				tr::now,
				tr::rich));
	}, lifetime());
	validateRecordingMark(real->recordStartDate() != 0);

	rpl::combine(
		_call->videoIsWorkingValue(),
		_call->isSharingCameraValue()
	) | rpl::on_next([=] {
		refreshVideoButtons();
		showStickedTooltip();
	}, lifetime());

	_call->messagesEnabledValue() | rpl::on_next([=] {
		updateButtonsGeometry();
		raiseControls();
	}, lifetime());

	_call->mutedValue(
	) | rpl::skip(1) | rpl::on_next([=](MuteState state) {
		updateButtonsGeometry();
		if (state == MuteState::Active
			|| state == MuteState::PushToTalk) {
			hideStickedTooltip(
				StickedTooltip::Microphone,
				StickedTooltipHide::Activated);
		}
		showStickedTooltip();
	}, lifetime());

	updateControlsGeometry();
}

std::vector<not_null<Ui::IconButton*>> Panel::titleButtons() const {
	auto result = std::vector<not_null<Ui::IconButton*>>();
	// Ordered from the system buttons outward; the placement walk relies on it.
	const auto buttons = {
		_pinOnTop.data(),
		_titleColumn.data(),
		_titleMenu.data()
	};
	for (const auto button : buttons) {
		if (button && !button->isHidden()) {
			result.push_back(button);
		}
	}
	return result;
}

QRect Panel::titleButtonRect(not_null<Ui::IconButton*> button) const {
	return QRect(button->mapTo(widget().get(), QPoint()), button->size());
}

void Panel::createPinOnTop() {
	const auto wrap = _window->controlsWrap();
	_pinOnTop.create(
		wrap ? wrap : widget().get(),
		wrap ? st::groupCallTitlePinOnTop : st::groupCallPinOnTop);
	const auto pinnedIcon = wrap
		? &st::groupCallTitlePinnedIcon
		: &st::groupCallPinnedOnTop;
	const auto pinnedIconOver = wrap
		? &st::groupCallTitlePinnedIconOver
		: &st::groupCallPinnedOnTop;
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
			.text = { _call->rtmp()
				? (now
					? tr::lng_group_call_pinned_on_top(tr::now)
					: tr::lng_group_call_unpinned_on_top(tr::now))
				: (now
					? tr::lng_call_window_pinned_on_top(tr::now)
					: tr::lng_call_window_unpinned_on_top(tr::now)) },
			.iconLottie = now ? u"toast/pin"_q : u"toast/unpin"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	});

	updateControlsGeometry();
}

void Panel::createTitleMenu() {
	const auto wrap = _window->controlsWrap();
	_titleMenu.create(
		wrap ? wrap : widget().get(),
		wrap ? st::groupCallTitleMenu : st::groupCallMenuOnTop);
	_titleMenu->show();
	_titleMenu->setAccessibleName(tr::lng_sr_group_call_menu(tr::now));
	_titleMenu->setClickedCallback([=] { showMainMenu(); });

	_fullScreenOrMaximized.changes(
	) | rpl::on_next([=] {
		crl::on_main(this, [=] { updateControlsGeometry(); });
	}, _titleMenu->lifetime());

	updateControlsGeometry();
	raiseControls();
}

void Panel::createTitleColumn() {
	const auto wrap = _window->controlsWrap();
	_titleColumn.create(
		wrap ? wrap : widget().get(),
		wrap ? st::groupCallTitleColumn : st::groupCallColumnOnTop);
	_titleColumn->show();
	const auto shownIcon = wrap
		? &st::groupCallTitleColumnShownIcon
		: &st::groupCallColumnShownOnTop;
	const auto shownIconOver = wrap
		? &st::groupCallTitleColumnShownIconOver
		: &st::groupCallColumnShownOnTop;
	const auto updateLook = [=](bool shown) {
		_titleColumn->setIconOverride(
			shown ? shownIcon : nullptr,
			shown ? shownIconOver : nullptr);
		_titleColumn->setAccessibleName(shown
			? tr::lng_sr_group_call_column_hide(tr::now)
			: tr::lng_sr_group_call_column_show(tr::now));
	};
	updateLook(_membersColumnShown);
	_titleColumn->setClickedCallback([=] {
		toggleMembersColumn();
		updateLook(_membersColumnShown);
	});

	updateControlsGeometry();
	raiseControls();
}

void Panel::toggleMembersColumn() {
	const auto from = _membersColumnAnimation.value(
		_membersColumnShown ? 1. : 0.);
	_membersColumnShown = !_membersColumnShown;
	const auto shown = _membersColumnShown;
	_membersColumnAnimation.start(
		[=] {
			updateMembersGeometry();
			updateButtonsGeometry();
		},
		from,
		shown ? 1. : 0.,
		kMembersColumnSlideDuration,
		shown ? anim::easeOutCirc : anim::easeInCirc);
}

int Panel::membersColumnReserve() const {
	if (_call->rtmp()) {
		return 0;
	}
	const auto shown = _membersColumnAnimation.value(
		_membersColumnShown ? 1. : 0.);
	return anim::interpolate(
		0,
		st::groupCallNarrowSkip + st::groupCallNarrowMembersWidth,
		shown);
}

void Panel::setupFullScreenBehavior() {
	Expects(_call->rtmp());

	_fullScreenOrMaximized.value(
	) | rpl::on_next([=](bool fullScreenOrMaximized) {
		_window->setControlsStyle(fullScreenOrMaximized
			? st::callTitle
			: st::groupCallTitle);

		if (fullScreenOrMaximized) {
			_viewport->rp()->events(
			) | rpl::filter([](not_null<QEvent*> event) {
				return (event->type() == QEvent::MouseMove);
			}) | rpl::on_next([=] {
				_hideControlsTimer.callOnce(kHideControlsTimeout);
				toggleWideControls(true);
			}, _hideControlsTimerLifetime);

			_hideControlsTimer.callOnce(kHideControlsTimeout);
		} else {
			_hideControlsTimerLifetime.destroy();
			_hideControlsTimer.cancel();
			refreshTitleGeometry();
		}
		refreshTitleBackground();
		updateMembersGeometry();
	}, lifetime());
}

void Panel::refreshTopButton() {
	if (_mode.current() == PanelMode::Wide) {
		_menuToggle.destroy();
		if (!_call->rtmp()) {
			if (!_titleColumn) {
				createTitleColumn();
			}
			if (!_titleMenu) {
				createTitleMenu();
			}
		}
		updateButtonsGeometry(); // _wideMenu <-> _settings
	} else {
		_titleColumn.destroy();
		_titleMenu.destroy();
		if (!_menuToggle) {
			_menuToggle.create(widget(), st::groupCallMenuToggle);
			_menuToggle->show();
			_menuToggle->setAccessibleName(
				tr::lng_sr_group_call_menu(tr::now));
			_menuToggle->setClickedCallback([=] { showMainMenu(); });
			updateControlsGeometry();
			raiseControls();
		}
	}
}

void Panel::screenSharingPrivacyRequest() {
	if (auto box = ScreenSharingPrivacyRequestBox()) {
		uiShow()->showBox(std::move(box));
	}
}

void Panel::chooseShareScreenSource() {
	if (_call->emitShareScreenError()) {
		return;
	}
	const auto choose = [=] {
		const auto env = &Core::App().mediaDevices();
		if (!env->desktopCaptureAllowed()) {
			screenSharingPrivacyRequest();
		} else if (const auto source = env->uniqueDesktopCaptureSource()) {
			if (_call->isSharingScreen()) {
				_call->toggleScreenSharing(std::nullopt);
			} else if (chooseSourceWithAudioSupported()) {
				const auto sourceId = *source;
				ShowUniqueCaptureOptions(
					uiShow(),
					crl::guard(this, [=](bool audio) {
						chooseSourceAccepted(sourceId, audio);
					}));
			} else {
				chooseSourceAccepted(*source, false);
			}
		} else {
			Ui::DesktopCapture::ChooseSource(this);
		}
	};
	const auto screencastFromPeer = [&]() -> PeerData* {
		for (const auto &[endpoint, track] : _call->activeVideoTracks()) {
			if (endpoint.type == VideoEndpointType::Screen) {
				return endpoint.peer;
			}
		}
		return nullptr;
	}();
	if (!screencastFromPeer || _call->isSharingScreen()) {
		choose();
		return;
	}
	const auto text = tr::lng_group_call_sure_screencast(
		tr::now,
		lt_user,
		screencastFromPeer->shortName());
	const auto shared = std::make_shared<base::weak_qptr<Ui::GenericBox>>();
	const auto done = [=] {
		if (*shared) {
			base::take(*shared)->closeBox();
		}
		choose();
	};
	auto box = ConfirmBox({
		.text = text,
		.confirmed = done,
		.confirmText = tr::lng_continue(),
	});
	*shared = box.data();
	uiShow()->showBox(std::move(box));
}

void Panel::chooseJoinAs() {
	const auto context = ChooseJoinAsProcess::Context::Switch;
	const auto callback = [=](JoinInfo info) {
		_call->rejoinAs(info);
	};
	_joinAsProcess.start(
		_peer,
		context,
		uiShow(),
		callback,
		_call->joinAs());
}

void Panel::showMainMenu() {
	if (_menu) {
		return;
	}
	const auto wide = (_mode.current() == PanelMode::Wide);
	const auto title = wide ? _titleMenu.data() : nullptr;
	const auto row = (wide && !title) ? _wideMenu.data() : nullptr;
	const auto toggle = wide ? nullptr : _menuToggle.data();
	if (!title && !row && !toggle) {
		return;
	}
	_menu.create(widget(), st::groupCallDropdownMenu);
	FillMenu(
		_menu.data(),
		_peer,
		_call,
		[=] { chooseJoinAs(); },
		[=](auto box) { uiShow()->showBox(std::move(box)); });
	if (_menu->empty()) {
		_wideMenuShown = false;
		_menu.destroy();
		return;
	}

	const auto raw = _menu.data();
	const auto fromRow = (row != nullptr);
	const auto fromToggle = (toggle != nullptr);
	const auto markSource = [=](bool shown) {
		if (_menu != raw) {
			return;
		}
		_wideMenuShown = shown && fromRow;
		if (_menuToggle) {
			_menuToggle->setForceRippled(shown && fromToggle);
		}
		if (_titleMenu) {
			const auto over = shown ? &_titleMenu->st().iconOver : nullptr;
			_titleMenu->setIconOverride(over, over);
		}
	};
	raw->setHiddenCallback([=] {
		raw->deleteLater();
		if (_menu == raw) {
			markSource(false);
			_menu = nullptr;
			_trackControlsMenuLifetime.destroy();
		}
	});
	raw->setShowStartCallback([=] { markSource(true); });
	raw->setHideStartCallback([=] { markSource(false); });

	if (title) {
		title->installEventFilter(_menu);

		const auto rect = titleButtonRect(title);
		const auto &padding = st::groupCallDropdownMenu.wrap.padding;
		const auto top = rect.y() + rect.height() - padding.top();
		if (rect.center().x() > widget()->width() / 2) {
			_menu->move(
				rect.x() + rect.width() + padding.right() - _menu->width(),
				top);
			_menu->showAnimated(Ui::PanelAnimation::Origin::TopRight);
		} else {
			_menu->move(rect.x() - padding.left(), top);
			_menu->showAnimated(Ui::PanelAnimation::Origin::TopLeft);
		}
	} else if (row) {
		_wideMenu->installEventFilter(_menu);
		trackControl(_menu, _trackControlsMenuLifetime);

		const auto x = st::groupCallWideMenuPosition.x();
		const auto y = st::groupCallWideMenuPosition.y();
		_menu->moveToLeft(
			_wideMenu->x() + x,
			_wideMenu->y() - _menu->height() + y);
		_menu->showAnimated(Ui::PanelAnimation::Origin::BottomLeft);
	} else {
		_menuToggle->installEventFilter(_menu);
		const auto x = st::groupCallMenuPosition.x();
		const auto y = st::groupCallMenuPosition.y();
		if (_menuToggle->x() > widget()->width() / 2) {
			_menu->moveToRight(x, y);
			_menu->showAnimated(Ui::PanelAnimation::Origin::TopRight);
		} else {
			_menu->moveToLeft(x, y);
			_menu->showAnimated(Ui::PanelAnimation::Origin::TopLeft);
		}
	}
}

void Panel::addMembers() {
	if (::Window::ShowUnlockPasscodeBox(
			uiShow(),
			DarkUnlockPasscodeBoxStyle(),
			crl::guard(this, [=] { addMembers(); }))) {
		return;
	}
	const auto &appConfig = _call->peer()->session().appConfig();
	const auto conferenceLimit = appConfig.confcallSizeLimit();
	if (_call->conference()
		&& _call->sharedCall()->fullCount() >= conferenceLimit) {
		uiShow()->showToast({ tr::lng_group_call_invite_limit(tr::now) });
	}
	const auto showToastCallback = [=](TextWithEntities &&text) {
		uiShow()->showToast(std::move(text));
	};
	const auto link = _call->conference()
		? shareConferenceLinkCallback()
		: nullptr;
	if (auto box = PrepareInviteBox(_call, showToastCallback, link)) {
		uiShow()->showBox(std::move(box));
	}
}

void Panel::kickParticipant(not_null<PeerData*> participantPeer) {
	uiShow()->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box.get(),
				(!participantPeer->isUser()
					? (_peer->isBroadcast()
						? tr::lng_group_call_remove_channel_from_channel
						: tr::lng_group_call_remove_channel)(
							tr::now,
							lt_channel,
							participantPeer->name())
					: (_call->conference()
						? tr::lng_confcall_sure_remove
						: _peer->isBroadcast()
						? tr::lng_profile_sure_kick_channel
						: tr::lng_profile_sure_kick)(
							tr::now,
							lt_user,
							participantPeer->asUser()->firstName)),
				st::groupCallBoxLabel),
			style::margins(
				st::boxRowPadding.left(),
				st::boxPadding.top(),
				st::boxRowPadding.right(),
				st::boxPadding.bottom()));
		box->addButton(tr::lng_box_remove(), [=] {
			box->closeBox();
			kickParticipantSure(participantPeer);
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void Panel::kickParticipantSure(not_null<PeerData*> participantPeer) {
	if (_call->conference()) {
		if (const auto user = participantPeer->asUser()) {
			_call->removeConferenceParticipants({ peerToUser(user->id) });
		}
	} else if (const auto chat = _peer->asChat()) {
		chat->session().api().chatParticipants().kick(chat, participantPeer);
	} else if (const auto channel = _peer->asChannel()) {
		const auto currentRestrictedRights = [&] {
			const auto user = participantPeer->asUser();
			if (!channel->mgInfo || !user) {
				return ChatRestrictionsInfo();
			}
			const auto i = channel->mgInfo->lastRestricted.find(user);
			return (i != channel->mgInfo->lastRestricted.cend())
				? i->second.rights
				: ChatRestrictionsInfo();
		}();
		channel->session().api().chatParticipants().kick(
			channel,
			participantPeer,
			currentRestrictedRights);
	}
}

void Panel::initLayout(ConferencePanelMigration info) {
	initGeometry(info);

	_window->raiseControls();

	_window->controlsLayoutChanges(
	) | rpl::on_next([=] {
		// _menuToggle geometry depends on _controls arrangement.
		crl::on_main(this, [=] { updateControlsGeometry(); });
	}, lifetime());

	raiseControls();
	updateControlsGeometry();
}

void Panel::showControls() {
	Expects(_call != nullptr);

	widget()->showChildren();
}

void Panel::closeBeforeDestroy() {
	window()->close();
	_callLifetime.destroy();
}

rpl::lifetime &Panel::lifetime() {
	return _lifetime;
}

void Panel::initGeometry(ConferencePanelMigration info) {
	const auto minWidth = _call->rtmp()
		? st::groupCallWidthRtmpMin
		: st::groupCallWidth;
	const auto minHeight = _call->rtmp()
		? st::groupCallHeightRtmpMin
		: st::groupCallHeight;
	if (!info.window) {
		const auto center = Core::App().getPointForCallPanelCenter();
		const auto width = _call->rtmp()
			? st::groupCallWidthRtmp
			: st::groupCallWidth;
		const auto height = _call->rtmp()
			? st::groupCallHeightRtmp
			: st::groupCallHeight;
		const auto rect = QRect(0, 0, width, height);
		window()->setGeometry(rect.translated(center - rect.center()));
	}
	window()->setMinimumSize({ minWidth, minHeight });
	window()->show();
}

QRect Panel::computeTitleRect() const {
	const auto skip = st::groupCallTitleSeparator;
	auto custom = 0;
	if (!_window->controlsWrap()) {
		for (const auto &button : titleButtons()) {
			custom += button->width();
		}
	}
	const auto remove = skip + ((mode() == PanelMode::Wide)
		? custom
		: (st::groupCallMenuTogglePosition.x()
			+ (_menuToggle ? _menuToggle->width() : 0)
			+ custom));
	const auto width = widget()->width();
#ifdef Q_OS_MACOS
	const auto left = window()->isFullScreen()
		? st::groupCallNarrowSkip
		: st::groupCallTitleLeftMac;
	return QRect(left, 0, width - remove - left, 28);
#else // Q_OS_MACOS
	const auto controls = _window->controlsGeometry();
	const auto onTheLeft = (controls.center().x() < width / 2);
	auto band = controls;
	for (const auto &button : titleButtons()) {
		band = band.united(button->geometry());
	}
	const auto right = band.x() + band.width() + skip;
	return onTheLeft
		? QRect(right, 0, width - right - remove, band.height())
		: QRect(remove, 0, band.x() - skip - remove, band.height());
#endif // !Q_OS_MACOS
}

bool Panel::updateMode() {
	if (!_viewport) {
		return false;
	}
	const auto wide = _call->rtmp()
		|| (_call->hasVideoWithFrames()
			&& (widget()->width() >= st::groupCallWideModeWidthMin));
	const auto mode = wide ? PanelMode::Wide : PanelMode::Default;
	if (_mode.current() == mode) {
		return false;
	}
	if (!wide && _call->videoEndpointLarge()) {
		_call->showVideoEndpointLarge({});
	}
	refreshVideoButtons(wide);
	if (!_stickedTooltipClose
		|| _niceTooltipControl.data() != _mute->outer().get()) {
		_niceTooltip.destroy();
	}
	_mode = mode;
	refreshTitleColors();
	if (wide && _subtitle) {
		_subtitle.destroy();
	} else if (!wide && !_subtitle) {
		refreshTitle();
	} else if (!_members) {
		setupMembers();
	}
	_wideControlsShown = _showWideControls = true;
	_wideControlsAnimation.stop();
	_membersColumnAnimation.stop();
	_viewport->widget()->setVisible(wide);
	if (_members) {
		_members->setMode(mode);
	}
	updateButtonsStyles();
	refreshControlsBackground();
	updateControlsGeometry();
	showStickedTooltip();
	return true;
}

void Panel::updateButtonsStyles() {
	const auto wide = (_mode.current() == PanelMode::Wide);
	_mute->setStyle(wide ? st::callMuteButtonSmall : st::callMuteButton);
	if (_video) {
		_video->setStyle(
			wide ? st::groupCallVideoSmall : st::groupCallVideo,
			(wide
				? &st::groupCallVideoActiveSmall
				: &st::groupCallVideoActive));
		_video->setText(wide
			? rpl::single(QString())
			: tr::lng_group_call_video());
	}
	if (_message) {
		_message->setStyle(
			wide ? st::groupCallMessageSmall : st::groupCallMessage,
			(wide
				? &st::groupCallMessageActiveSmall
				: &st::groupCallMessageActive));
		_message->setText(wide
			? rpl::single(QString())
			: tr::lng_group_call_message());
	}
	if (_screenShare) {
		_screenShare->setStyle(wide
			? st::groupCallScreenShareSmall
			: st::groupCallScreenShare);
		_screenShare->setText(wide
			? rpl::single(QString())
			: tr::lng_group_call_screen());
	}
	if (_settings) {
		_settings->setStyle(wide
			? st::groupCallSettingsSmall
			: st::groupCallSettings);
		_settings->setText(wide
			? rpl::single(QString())
			: tr::lng_group_call_settings());
	}
	_hangup->setStyle(wide
		? st::groupCallHangupSmall
		: st::groupCallHangup);
	_hangup->setText(wide
		? rpl::single(QString())
		: _call->scheduleDate()
		? tr::lng_group_call_close()
		: tr::lng_group_call_leave());
}

void Panel::setupEmptyRtmp() {
	_call->emptyRtmpValue(
	) | rpl::on_next([=](bool empty) {
		if (!empty) {
			_emptyRtmp.destroy();
			return;
		} else if (_emptyRtmp) {
			return;
		}
		struct Label {
			Label(
				QWidget *parent,
				rpl::producer<QString> text,
				const style::color &color)
			: widget(parent, std::move(text), st::groupCallVideoLimitLabel)
			, corners(st::groupCallControlsBackRadius, color) {
			}

			Ui::FlatLabel widget;
			Ui::RoundRect corners;
		};
		_emptyRtmp.create(widget());
		const auto label = _emptyRtmp->lifetime().make_state<Label>(
			_emptyRtmp.data(),
			(_call->rtmpInfo().url.isEmpty()
				? tr::lng_group_call_no_stream(
					lt_group,
					rpl::single(_peer->name()))
				: tr::lng_group_call_no_stream_admin()),
			_controlsBackgroundColor.color());
		_emptyRtmp->setAttribute(Qt::WA_TransparentForMouseEvents);
		_emptyRtmp->show();
		_emptyRtmp->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(_emptyRtmp.data());
			label->corners.paint(p, _emptyRtmp->rect());
		}, _emptyRtmp->lifetime());

		widget()->sizeValue(
		) | rpl::on_next([=](QSize size) {
			const auto padding = st::groupCallWidth / 30;
			const auto width = std::min(
				size.width() - padding * 4,
				st::groupCallWidth);
			label->widget.resizeToWidth(width);
			label->widget.move(padding, padding);
			_emptyRtmp->resize(
				width + 2 * padding,
				label->widget.height() + 2 * padding);
			_emptyRtmp->move(
				(size.width() - _emptyRtmp->width()) / 2,
				(size.height() - _emptyRtmp->height()) / 3);
		}, _emptyRtmp->lifetime());

		raiseControls();
	}, lifetime());

}

void Panel::refreshControlsBackground() {
	if (!_members) {
		return;
	}
	if (mode() == PanelMode::Default) {
		trackControls(false);
		_controlsBackgroundWide.destroy();
		if (_controlsBackgroundNarrow) {
			return;
		}
		setupControlsBackgroundNarrow();
	} else {
		_controlsBackgroundNarrow = nullptr;
		if (_controlsBackgroundWide) {
			return;
		}
		setupControlsBackgroundWide();
	}
	raiseControls();
	updateButtonsGeometry();
}

void Panel::refreshTitleBackground() {
	if (!_rtmpFull) {
		_titleBackground.destroy();
		return;
	} else if (_titleBackground) {
		return;
	}
	_titleBackground.create(widget());
	_titleBackground->show();
	raiseControls();
	auto &lifetime = _titleBackground->lifetime();
	const auto corners = lifetime.make_state<Ui::RoundRect>(
		st::roundRadiusLarge,
		_controlsBackgroundColor.color());
	_titleBackground->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(_titleBackground.data());
		corners->paintSomeRounded(
			p,
			_titleBackground->rect(),
			RectPart::FullBottom);
	}, lifetime);
	refreshTitleGeometry();
}

void Panel::setupControlsBackgroundNarrow() {
	_controlsBackgroundNarrow = std::make_unique<ControlsBackgroundNarrow>(
		widget());
	_controlsBackgroundNarrow->shadow.show();
	_controlsBackgroundNarrow->blocker.show();
	auto &lifetime = _controlsBackgroundNarrow->shadow.lifetime();

	const auto factor = style::DevicePixelRatio();
	const auto height = std::max(
		st::groupCallMembersShadowHeight,
		st::groupCallMembersFadeSkip + st::groupCallMembersFadeHeight);
	_controlsBackgroundNarrow->shadowHeight = height;
	const auto full = lifetime.make_state<QImage>(
		QSize(1, height * factor),
		QImage::Format_ARGB32_Premultiplied);
	rpl::single(rpl::empty) | rpl::then(
		style::PaletteChanged()
	) | rpl::on_next([=] {
		full->fill(Qt::transparent);

		auto p = QPainter(full);
		const auto bottom = (height - st::groupCallMembersFadeSkip) * factor;
		p.fillRect(
			0,
			bottom,
			full->width(),
			st::groupCallMembersFadeSkip * factor,
			st::groupCallMembersBg);
		p.drawImage(
			QRect(
				0,
				bottom - (st::groupCallMembersFadeHeight * factor),
				full->width(),
				st::groupCallMembersFadeHeight * factor),
			Images::GenerateShadow(
				st::groupCallMembersFadeHeight,
				0,
				255,
				st::groupCallMembersBg->c));
		p.drawImage(
			QRect(
				0,
				(height - st::groupCallMembersShadowHeight) * factor,
				full->width(),
				st::groupCallMembersShadowHeight * factor),
			Images::GenerateShadow(
				st::groupCallMembersShadowHeight,
				0,
				255,
				st::groupCallBg->c));
	}, lifetime);

	_controlsBackgroundNarrow->shadow.resize(
		(widget()->width()
			- st::groupCallMembersMargin.left()
			- st::groupCallMembersMargin.right()),
		height);
	_controlsBackgroundNarrow->shadow.paintRequest(
	) | rpl::on_next([=](QRect clip) {
		auto p = QPainter(&_controlsBackgroundNarrow->shadow);
		clip = clip.intersected(_controlsBackgroundNarrow->shadow.rect());
		const auto inner = _members->getInnerGeometry().translated(
			_members->x() - _controlsBackgroundNarrow->shadow.x(),
			_members->y() - _controlsBackgroundNarrow->shadow.y());
		const auto bottom = _controlsBackgroundNarrow->shadowHeight;
		const auto faded = clip.intersected(inner).intersected(
			QRect(clip.x(), 0, clip.width(), bottom));
		if (!faded.isEmpty()) {
			const auto factor = style::DevicePixelRatio();
			p.drawImage(
				faded,
				*full,
				QRect(
					0,
					faded.y() * factor,
					full->width(),
					faded.height() * factor));
		}
		const auto after = clip.intersected(QRect(
			inner.x(),
			bottom,
			inner.width(),
			_controlsBackgroundNarrow->shadow.height() - bottom));
		if (!after.isEmpty()) {
			p.fillRect(after, st::groupCallBg);
		}
	}, lifetime);
	_controlsBackgroundNarrow->shadow.setAttribute(
		Qt::WA_TransparentForMouseEvents);
	_controlsBackgroundNarrow->blocker.setUpdatesEnabled(false);
}

void Panel::setupControlsBackgroundWide() {
	_controlsBackgroundWide.create(widget());
	_controlsBackgroundWide->show();
	auto &lifetime = _controlsBackgroundWide->lifetime();
	const auto corners = lifetime.make_state<Ui::RoundRect>(
		st::groupCallControlsBackRadius,
		_controlsBackgroundColor.color());
	_controlsBackgroundWide->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(_controlsBackgroundWide.data());
		corners->paint(p, _controlsBackgroundWide->rect());
	}, lifetime);

	trackControls(true);
}

void Panel::trackControl(Ui::RpWidget *widget, rpl::lifetime &lifetime) {
	if (!widget) {
		return;
	}
	const auto over = std::make_shared<bool>();
	widget->events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Enter) {
			// Enter events may come from widget destructors,
			// in that case sync-showing tooltip (calling Grab)
			// crashes the whole thing.
			*over = true;
			crl::on_main(widget, [=] {
				if (*over) {
					trackControlOver(widget, true);
				}
			});
			toggleWideControls(true);
			if (_rtmpFull || fullscreenForScreencastOnly()) {
				_hideControlsTimer.cancel();
			}
		} else if (type == QEvent::Leave) {
			*over = false;
			crl::on_main(widget, [=] {
				if (!*over) {
					trackControlOver(widget, false);
				}
			});
			toggleWideControls(false);
			if (_rtmpFull || fullscreenForScreencastOnly()) {
				_hideControlsTimer.callOnce(kHideControlsTimeout);
			}
		}
	}, lifetime);
}

void Panel::trackControlOver(not_null<Ui::RpWidget*> control, bool over) {
	if (_rtmpFull) {
		return;
	} else if (_stickedTooltipClose) {
		if (!over) {
			return;
		}
	} else {
		hideNiceTooltip();
	}
	if (over) {
		Ui::Integration::Instance().registerLeaveSubscription(control);
		showNiceTooltip(control);
	} else {
		Ui::Integration::Instance().unregisterLeaveSubscription(control);
	}
}

void Panel::showStickedTooltip() {
	static const auto kHasCamera = !Core::App().mediaDevices().defaultId(
		Webrtc::DeviceType::Camera).isEmpty();
	const auto callReady = (_call->state() == State::Joined
		|| _call->state() == State::Connecting);
	if (!(_stickedTooltipsShown & StickedTooltip::Camera)
		&& callReady
		&& (_mode.current() == PanelMode::Wide)
		&& _video
		&& _call->videoIsWorking()
		&& !_call->mutedByAdmin()
		&& kHasCamera) { // Don't recount this every time for now.
		showNiceTooltip(_video, NiceTooltipType::Sticked);
		return;
	}
	hideStickedTooltip(
		StickedTooltip::Camera,
		StickedTooltipHide::Unavailable);

	if (!(_stickedTooltipsShown & StickedTooltip::Microphone)
		&& callReady
		&& _mute
		&& !_call->mutedByAdmin()
		&& !_window->topShownLayer()
		&& !MicrophonePermissionUndecided()) {
		if (_stickedTooltipClose) {
			// Showing already.
			return;
		} else if (!_micLevelTester) {
			// Check if there is incoming sound.
			_micLevelTester = std::make_unique<MicLevelTester>([=] {
				showStickedTooltip();
			});
		}
		if (_micLevelTester->showTooltip()) {
			_micLevelTester = nullptr;
			showNiceTooltip(_mute->outer(), NiceTooltipType::Sticked);
		}
		return;
	}
	_micLevelTester = nullptr;
	hideStickedTooltip(
		StickedTooltip::Microphone,
		StickedTooltipHide::Unavailable);
}

void Panel::showNiceTooltip(
		not_null<Ui::RpWidget*> control,
		NiceTooltipType type) {
	auto text = [&]() -> rpl::producer<QString> {
		if (control == _screenShare.data()) {
			if (_call->mutedByAdmin()) {
				return nullptr;
			}
			return tr::lng_group_call_tooltip_screen();
		} else if (control == _video.data()) {
			if (_call->mutedByAdmin()) {
				return nullptr;
			}
			return _call->isSharingCameraValue(
			) | rpl::map([=](bool sharing) {
				return sharing
					? tr::lng_group_call_tooltip_camera_off()
					: tr::lng_group_call_tooltip_camera();
			}) | rpl::flatten_latest();
		} else if (control == _settings.data()) {
			return tr::lng_group_call_settings();
		} else if (control == _mute->outer()) {
			return MuteButtonTooltip(_call);
		} else if (control == _hangup.data()) {
			return tr::lng_group_call_leave();
		} else if (control == _message.data()) {
			return tr::lng_group_call_message();
		}
		return rpl::producer<QString>();
	}();
	if (!text || _stickedTooltipClose) {
		return;
	} else if (_wideControlsAnimation.animating() || !_wideControlsShown) {
		if (type == NiceTooltipType::Normal) {
			return;
		}
	}
	const auto inner = [&]() -> Ui::RpWidget* {
		const auto normal = (type == NiceTooltipType::Normal);
		auto container = normal
			? nullptr
			: Ui::CreateChild<Ui::RpWidget>(widget().get());
		const auto label = Ui::CreateChild<Ui::FlatLabel>(
			(normal ? widget().get() : container),
			std::move(text),
			st::groupCallNiceTooltipLabel);
		label->resizeToWidth(label->textMaxWidth());
		if (normal) {
			return label;
		}
		const auto button = Ui::CreateChild<Ui::IconButton>(
			container,
			st::groupCallStickedTooltipClose);
		rpl::combine(
			label->sizeValue(),
			button->sizeValue()
		) | rpl::on_next([=](QSize text, QSize close) {
			const auto height = std::max(text.height(), close.height());
			container->resize(text.width() + close.width(), height);
			label->move(0, (height - text.height()) / 2);
			button->move(text.width(), (height - close.height()) / 2);
		}, container->lifetime());
		button->setClickedCallback([=] {
			hideStickedTooltip(StickedTooltipHide::Discarded);
		});
		_stickedTooltipClose = button;
		updateWideControlsVisibility();
		return container;
	}();
	_niceTooltip.create(
		widget().get(),
		object_ptr<Ui::RpWidget>::fromRaw(inner),
		(type == NiceTooltipType::Sticked
			? st::groupCallStickedTooltip
			: st::groupCallNiceTooltip));
	const auto tooltip = _niceTooltip.data();
	const auto weak = base::make_weak(tooltip);
	const auto destroy = [=] {
		delete weak.get();
	};
	if (type != NiceTooltipType::Sticked) {
		tooltip->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	tooltip->setHiddenCallback(destroy);
	base::qt_signal_producer(
		control.get(),
		&QObject::destroyed
	) | rpl::on_next(destroy, tooltip->lifetime());

	_niceTooltipControl = control;
	updateTooltipGeometry();
	tooltip->toggleAnimated(true);
}

void Panel::updateTooltipGeometry() {
	if (!_niceTooltip) {
		return;
	} else if (!_niceTooltipControl) {
		hideNiceTooltip();
		return;
	}
	const auto geometry = _niceTooltipControl->geometry();
	const auto weak = base::make_weak(_niceTooltip);
	const auto countPosition = [=](QSize size) {
		const auto strong = weak.get();
		const auto wide = (_mode.current() == PanelMode::Wide);
		const auto top = geometry.y()
			- (wide ? st::groupCallNiceTooltipTop : 0)
			- size.height();
		const auto middle = geometry.center().x();
		if (!strong) {
			return QPoint();
		} else if (!wide) {
			return QPoint(
				std::max(
					std::min(
						middle - size.width() / 2,
						(widget()->width()
							- st::groupCallMembersMargin.right()
							- size.width())),
					st::groupCallMembersMargin.left()),
				top);
		}
		const auto back = _controlsBackgroundWide.data();
		if (size.width() >= _viewport->widget()->width()) {
			return QPoint(_viewport->widget()->x(), top);
		} else if (back && size.width() >= back->width()) {
			return QPoint(
				back->x() - (size.width() - back->width()) / 2,
				top);
		} else if (back && (middle - back->x() < size.width() / 2)) {
			return QPoint(back->x(), top);
		} else if (back
			&& (back->x() + back->width() - middle < size.width() / 2)) {
			return QPoint(back->x() + back->width() - size.width(), top);
		} else {
			return QPoint(middle - size.width() / 2, top);
		}
	};
	_niceTooltip->pointAt(geometry, RectPart::Top, countPosition);
}

void Panel::trackControls(bool track, bool force) {
	if (!force && _trackControls == track) {
		return;
	}
	_trackControls = track;
	_trackControlsOverStateLifetime.destroy();
	_trackControlsMenuLifetime.destroy();
	if (!track) {
		toggleWideControls(true);
		if (_wideControlsAnimation.animating()) {
			_wideControlsAnimation.stop();
			updateButtonsGeometry();
		}
		return;
	}

	const auto trackOne = [=](auto &&widget) {
		trackControl(widget, _trackControlsOverStateLifetime);
	};
	trackOne(_mute->outer());
	trackOne(_video);
	trackOne(_message);
	trackOne(_screenShare);
	trackOne(_wideMenu);
	trackOne(_settings);
	trackOne(_hangup);
	trackOne(_controlsBackgroundWide);
	trackControl(_menu, _trackControlsMenuLifetime);
}

void Panel::updateControlsGeometry() {
	if (widget()->size().isEmpty() || (!_settings && !_callShare)) {
		return;
	}
	updateButtonsGeometry();
	updateMembersGeometry();

	const auto wrap = _window->controlsWrap();
	const auto controls = _window->controlsGeometry();
	const auto controlsOnTheLeft = !wrap
		|| (controls.center().x() < widget()->width() / 2);
	const auto menux = st::groupCallMenuTogglePosition.x();
	const auto menuy = st::groupCallMenuTogglePosition.y();
	if (wrap) {
		auto x = controlsOnTheLeft
			? (controls.x() + controls.width())
			: controls.x();
		for (const auto &button : titleButtons()) {
			if (controlsOnTheLeft) {
				button->move(x, controls.y());
				x += button->width();
			} else {
				x -= button->width();
				button->move(x, controls.y());
			}
		}
	} else {
		const auto toggleWidth = _menuToggle ? _menuToggle->width() : 0;
		const auto wide = (mode() == PanelMode::Wide);
		auto right = wide ? 0 : (menux + toggleWidth);
		for (const auto &button : titleButtons()) {
			button->moveToRight(right, wide ? 0 : menuy);
			right += button->width();
		}
	}
	if (_menuToggle) {
		if (controlsOnTheLeft) {
			_menuToggle->moveToRight(menux, menuy);
		} else {
			_menuToggle->moveToLeft(menux, menuy);
		}
	}
	// computeTitleRect() reads the title buttons placed above.
	refreshTitle();
}

int Panel::sideButtonsLabelsExtra() const {
	const auto video = !_callShare && videoButtonInNarrowMode();
	const auto messages = !_callShare && _call->messagesEnabled();
	auto result = 0;
	const auto add = [&](Ui::CallButton *button, bool shown) {
		if (button && shown) {
			result = std::max(result, button->labelExtraHeight());
		}
	};
	add(_callShare.data(), true);
	add(_screenShare.data(), video);
	add(_video.data(), video);
	add(_settings.data(), !_callShare && !video);
	add(_message.data(), messages);
	add(_hangup.data(), true);
	return result;
}

void Panel::trackSideButton(not_null<Ui::CallButton*> button) {
	button->heightValue() | rpl::skip(1) | rpl::filter([=] {
		return (mode() != PanelMode::Wide)
			&& (sideButtonsLabelsExtra() != _sideButtonsLabelsExtra);
	}) | rpl::on_next([=] {
		crl::on_main(widget(), [=] { updateButtonsGeometry(); });
	}, button->lifetime());
}

void Panel::updateButtonsGeometry() {
	if (widget()->size().isEmpty() || (!_settings && !_callShare)) {
		return;
	}
	const auto toggle = [](auto &widget, bool shown) {
		if (widget && widget->isHidden() == shown) {
			widget->setVisible(shown);
		}
	};
	const auto messagesEnabled = _call->messagesEnabled();
	auto messagesBottomSkip = 0;
	if (mode() == PanelMode::Wide) {
		Assert(_video != nullptr);
		Assert(_message != nullptr);
		Assert(_screenShare != nullptr);
		Assert(_settings != nullptr);
		Assert(_callShare == nullptr);

		const auto rtmp = _call->rtmp();
		Assert(!rtmp || _wideMenu != nullptr);
		const auto shown = _wideControlsAnimation.value(
			_wideControlsShown ? 1. : 0.);
		const auto hidden = (shown == 0.);

		if (_viewport) {
			_viewport->setControlsShown(rtmp ? 0. : shown);
		}

		const auto addSkip = st::callMuteButtonSmall.active.outerRadius;
		const auto muteSize = _mute->innerSize().width() + 2 * addSkip;
		const auto skip = st::groupCallButtonSkipSmall;
		_mute->setLabelsMaxWidth(muteSize
			+ 2 * skip
			- st::callMuteButtonSmall.labelAdditional);
		const auto fullWidth = (rtmp
			? (_settings->width() + skip)
			: (_screenShare->width() + skip
				+ _video->width() + skip
				+ (messagesEnabled ? (_message->width() + skip) : 0)))
			+ (muteSize + skip)
			+ _hangup->width();
		const auto screencastOnly = fullscreenForScreencastOnly();
		const auto membersSkip = st::groupCallNarrowSkip;
		const auto membersWidth = membersSkip + membersColumnReserve();
		auto left = screencastOnly
			? (widget()->width() - fullWidth) / 2
			: membersSkip + (widget()->width()
				- membersWidth
				- membersSkip
				- fullWidth) / 2;

		const auto forMessagesLeft = left
			- st::groupCallControlsBackMargin.left();
		const auto forMessagesWidth = fullWidth
			+ st::groupCallControlsBackMargin.left()
			+ st::groupCallControlsBackMargin.right();
		const auto existingBottomSkip = st::groupCallButtonBottomSkipWide
			- _hangup->height()
			- st::groupCallControlsBackMargin.bottom();
		if (_messageField) {
			_messageField->resizeToWidth(forMessagesWidth);
			messagesBottomSkip += _messageField->height();

			const auto y = widget()->height()
				- messagesBottomSkip
				- (existingBottomSkip / 2);
			_messageField->move(forMessagesLeft, y);
		}

		const auto buttonsTop = widget()->height()
			- messagesBottomSkip
			- anim::interpolate(0, st::groupCallButtonBottomSkipWide, shown);
		const auto muteTop = buttonsTop + addSkip;

		const auto forMessagesBottom = buttonsTop
			- st::groupCallControlsBackMargin.top()
			- (existingBottomSkip / 6);
		const auto forMessagesHeight = forMessagesBottom
			- (st::groupCallWideVideoTop * 1.5);

		_messages->move(
			forMessagesLeft,
			forMessagesBottom,
			forMessagesWidth,
			forMessagesHeight);

		toggle(_screenShare, !hidden && !rtmp);
		toggle(_video, !hidden && !rtmp);
		toggle(_message, !hidden && !rtmp && messagesEnabled);
		const auto wideMenuShown = _call->canManage()
			|| _call->showChooseJoinAs();
		toggle(_settings, !hidden && rtmp && !wideMenuShown);
		toggle(_wideMenu, !hidden && rtmp && wideMenuShown);
		if (rtmp) {
			_wideMenu->moveToLeft(left, buttonsTop);
			_settings->moveToLeft(left, buttonsTop);
			left += _settings->width() + skip;
		} else {
			_screenShare->moveToLeft(left, buttonsTop);
			left += _screenShare->width() + skip;
			_video->moveToLeft(left, buttonsTop);
			left += _video->width() + skip;
		}
		toggle(_mute, !hidden);
		_mute->moveInner({ left + addSkip, muteTop });
		left += muteSize + skip;
		if (!rtmp && messagesEnabled) {
			_message->moveToLeft(left, buttonsTop);
			left += _message->width() + skip;
		}
		toggle(_hangup, !hidden);
		_hangup->moveToLeft(left, buttonsTop);
		left += _hangup->width();
		if (_controlsBackgroundWide) {
			const auto rect = QRect(
				left - fullWidth,
				buttonsTop,
				fullWidth,
				_hangup->height());
			_controlsBackgroundWide->setGeometry(
				rect.marginsAdded(st::groupCallControlsBackMargin));
		}
		if (_rtmpFull) {
			refreshTitleGeometry();
		}
	} else {
		const auto addSkip = st::callMuteButton.active.outerRadius;
		const auto muteSize = _mute->innerSize().width();
		const auto single = (_settings ? _settings : _callShare)->width();
		const auto showVideoButton = videoButtonInNarrowMode();
		const auto five = !_callShare && showVideoButton && messagesEnabled;
		const auto four = !_callShare
			&& !five
			&& (showVideoButton || messagesEnabled);
		const auto buttonSkip = four
			? (st::groupCallButtonSkip / 2)
			: five
			? ((st::groupCallWidth - 5 * single) / 6)
			: st::groupCallButtonSkip;
		const auto fullWidth = five
			? st::groupCallWidth
			: four
			? (4 * single + 3 * buttonSkip)
			: (muteSize + 2 * (single + st::groupCallButtonSkip));
		const auto forMessagesWidth = st::groupCallWidth
			- st::groupCallMembersMargin.left()
			- st::groupCallMembersMargin.right();
		const auto forMessagesLeft = (widget()->width() - forMessagesWidth)
			/ 2;
		const auto existingBottomSkip = st::groupCallButtonBottomSkip
			- _mute->innerSize().height();
		if (_messageField) {
			_messageField->resizeToWidth(forMessagesWidth);

			const auto height = _messageField->height();
			messagesBottomSkip += height;

			const auto y = widget()->height()
				- messagesBottomSkip
				- (existingBottomSkip / 3);
			_messageField->move(forMessagesLeft, y);
		}

		_sideButtonsLabelsExtra = sideButtonsLabelsExtra();
		const auto buttonsTop = widget()->height()
			- messagesBottomSkip
			- st::groupCallButtonBottomSkip
			- _sideButtonsLabelsExtra;
		const auto muteTop = buttonsTop + addSkip;
		//const auto muteTop = widget()->height()
		//	- messagesBottomSkip
		//	- st::groupCallMuteBottomSkip;
		const auto forMessagesBottom = muteTop
			- (existingBottomSkip / 3);
		const auto forMessagesHeight = forMessagesBottom
			- st::groupCallMembersTop
			- (st::normalFont->height / 2);

		_messages->move(
			forMessagesLeft,
			forMessagesBottom,
			forMessagesWidth,
			forMessagesHeight);

		toggle(_mute, true);
		const auto leftButtonLeft = (widget()->width() - fullWidth) / 2
			+ (five ? buttonSkip : 0);
		const auto nextButtonLeft = leftButtonLeft
			+ ((five || four) ? (single + buttonSkip) : 0);
		const auto muteButtonLeft = !four
			? ((widget()->width() - muteSize) / 2)
			: showVideoButton
			? (nextButtonLeft + single + buttonSkip + addSkip)
			: (nextButtonLeft + addSkip);
		_mute->moveInner({ muteButtonLeft, muteTop });
		_mute->setLabelsMaxWidth(muteSize
			+ 2 * buttonSkip
			- st::callMuteButton.labelAdditional);
		toggle(_wideMenu, false);
		toggle(_callShare, true);
		if (_callShare) {
			_callShare->moveToLeft(leftButtonLeft, buttonsTop);
		}
		toggle(_screenShare, !_callShare && showVideoButton);
		if (_screenShare) {
			_screenShare->moveToLeft(leftButtonLeft, buttonsTop);
		}
		toggle(_video, !_callShare && showVideoButton);
		if (_video) {
			_video->setStyle(st::groupCallVideo, &st::groupCallVideoActive);
			_video->moveToLeft(nextButtonLeft, buttonsTop);
		}
		toggle(_settings, !_callShare && !showVideoButton);
		if (_settings) {
			_settings->moveToLeft(leftButtonLeft, buttonsTop);
		}
		toggle(_message, !_callShare && messagesEnabled);
		if (_message) {
			_message->moveToRight(nextButtonLeft, buttonsTop);
		}

		toggle(_hangup, true);
		_hangup->moveToRight(leftButtonLeft, buttonsTop);
	}
	if (_controlsBackgroundNarrow) {
		const auto left = st::groupCallMembersMargin.left();
		const auto width = (widget()->width()
			- st::groupCallMembersMargin.left()
			- st::groupCallMembersMargin.right());
		_controlsBackgroundNarrow->shadow.setGeometry(
			left,
			(widget()->height()
				- messagesBottomSkip
				- st::groupCallMembersMargin.bottom()
				- _controlsBackgroundNarrow->shadowHeight),
			width,
			messagesBottomSkip + _controlsBackgroundNarrow->shadowHeight);
		_controlsBackgroundNarrow->blocker.setGeometry(
			left,
			(widget()->height()
				- messagesBottomSkip
				- st::groupCallMembersMargin.bottom()
				- st::groupCallMembersBottomSkip),
			width,
			messagesBottomSkip + st::groupCallMembersBottomSkip);
	}
	updateTooltipGeometry();
}

bool Panel::videoButtonInNarrowMode() const {
	return (_video != nullptr) && !_call->mutedByAdmin();
}

void Panel::updateMembersGeometry() {
	if (!_members) {
		return;
	}
	const auto screencastOnly = fullscreenForScreencastOnly();
	_members->setVisible(!_call->rtmp()
		&& !screencastOnly
		&& (mode() != PanelMode::Wide || membersColumnReserve() > 0));
	const auto desiredHeight = _members->desiredHeight();
	if (mode() == PanelMode::Wide) {
		const auto skip = (_rtmpFull || screencastOnly)
			? 0
			: st::groupCallNarrowSkip;
		const auto membersWidth = screencastOnly
			? 0
			: st::groupCallNarrowMembersWidth;
		const auto top = (_rtmpFull || screencastOnly)
			? 0
			: st::groupCallWideContentTop;
		const auto reserve = screencastOnly ? 0 : membersColumnReserve();
		_members->setGeometry(
			widget()->width() - reserve,
			top,
			membersWidth,
			std::min(desiredHeight, widget()->height() - top - skip));
		_viewport->setGeometry(_rtmpFull || screencastOnly, {
			skip,
			top,
			widget()->width() - reserve - 2 * skip,
			widget()->height() - top - skip,
		});
	} else {
		const auto membersBottom = widget()->height();
		const auto membersTop = st::groupCallMembersTop;
		const auto availableHeight = membersBottom
			- st::groupCallMembersMargin.bottom()
			- membersTop;
		const auto membersWidthAvailable = widget()->width()
			- st::groupCallMembersMargin.left()
			- st::groupCallMembersMargin.right();
		const auto membersWidthMin = st::groupCallWidth
			- st::groupCallMembersMargin.left()
			- st::groupCallMembersMargin.right();
		const auto membersWidth = std::clamp(
			membersWidthAvailable,
			membersWidthMin,
			st::groupCallMembersWidthMax);
		_members->setGeometry(
			(widget()->width() - membersWidth) / 2,
			membersTop,
			membersWidth,
			std::min(desiredHeight, availableHeight));
	}
}

bool Panel::fullscreenForScreencast() const {
	const auto &endpoint = _call->videoEndpointLarge();
	return endpoint && (endpoint.type == VideoEndpointType::Screen);
}

bool Panel::fullscreenForScreencastOnly() const {
	return _screencastOnlyInFullscreen
		&& window()->isFullScreen()
		&& fullscreenForScreencast();
}

rpl::producer<QString> Panel::titleText() {
	if (_call->conference()) {
		return tr::lng_confcall_join_title();
	}
	return rpl::combine(
		Info::Profile::NameValue(_peer),
		rpl::single(
			QString()
		) | rpl::then(_call->real(
		) | rpl::map([=](not_null<Data::GroupCall*> real) {
		return real->titleValue();
	}) | rpl::flatten_latest())
	) | rpl::map([=](const QString &name, const QString &title) {
		return title.isEmpty() ? name : title;
	});
}

void Panel::refreshTitle() {
	if (!_title) {
		auto text = titleText() | rpl::after_next([=] {
			refreshTitleGeometry();
		});
		_title.create(
			widget(),
			rpl::duplicate(text),
			st::groupCallTitleLabel);
		_title->show();
		_title->setAttribute(Qt::WA_TransparentForMouseEvents);
		if (_call->rtmp()) {
			_titleSeparator.create(
				widget(),
				rpl::single(Ui::kQBullet),
				st::groupCallTitleLabel);
			_titleSeparator->show();
			_titleSeparator->setAttribute(Qt::WA_TransparentForMouseEvents);
			auto countText = _call->real(
			) | rpl::map([=](not_null<Data::GroupCall*> real) {
				return tr::lng_group_call_rtmp_viewers(
					lt_count_decimal,
					real->fullCountValue(
					) | rpl::map([=](int count) {
						return std::max(float64(count), 1.);
					}));
			}) | rpl::flatten_latest(
			) | rpl::after_next([=] {
				refreshTitleGeometry();
			});
			_viewers.create(
				widget(),
				std::move(countText),
				st::groupCallTitleLabel);
			_viewers->show();
			_viewers->setAttribute(Qt::WA_TransparentForMouseEvents);
		}

		refreshTitleColors();
		style::PaletteChanged(
		) | rpl::on_next([=] {
			refreshTitleColors();
		}, _title->lifetime());
	}
	if (!_subtitle && mode() == PanelMode::Default) {
		_subtitle.create(
			widget(),
			rpl::single(
				_call->scheduleDate()
			) | rpl::then(
				_call->real(
				) | rpl::map([=](not_null<Data::GroupCall*> real) {
					return real->scheduleDateValue();
				}) | rpl::flatten_latest()
			) | rpl::map([=](TimeId scheduleDate) {
				if (scheduleDate) {
					return tr::lng_group_call_scheduled_status();
				} else if (!_members) {
					setupMembers();
				}
				return tr::lng_group_call_members(
					lt_count_decimal,
					_members->fullCountValue() | rpl::map([](int value) {
						return (value > 0) ? float64(value) : 1.;
					}));
			}) | rpl::flatten_latest(
			) | rpl::after_next([=] {
				if (Platform::WindowTitleAlignsLeft()) {
					refreshTitleGeometry();
				}
			}),
			st::groupCallSubtitleLabel);
		_subtitle->show();
		_subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	refreshTitleGeometry();
	if (_subtitle && !Platform::WindowTitleAlignsLeft()) {
		const auto top = _title
			? st::groupCallSubtitleTop
			: st::groupCallTitleTop;
		const auto left = (widget()->width() - _subtitle->width()) / 2;
		_subtitle->moveToLeft(left, top);
	}
}

void Panel::refreshTitleGeometry() {
	if (!_title) {
		return;
	}
	const auto fullRect = computeTitleRect();
	if (_subtitle && Platform::WindowTitleAlignsLeft()) {
		const auto width = std::min(
			_subtitle->textMaxWidth(),
			fullRect.width());
		_subtitle->resizeToWidth(width);
		const auto left = std::clamp(
			(widget()->width() - width) / 2,
			fullRect.x(),
			fullRect.x() + fullRect.width() - width);
		_subtitle->moveToLeft(left, st::groupCallSubtitleTop);
	}
	const auto titleRect = _recordingMark
		? QRect(
			fullRect.x(),
			fullRect.y(),
			fullRect.width() - _recordingMark->width(),
			fullRect.height())
		: fullRect;
	const auto sep = st::groupCallTitleSeparator;
	const auto best = _title->textMaxWidth() + (_viewers
		? (_titleSeparator->width() + sep * 2 + _viewers->textMaxWidth())
		: 0);
	const auto from = (widget()->width() - best) / 2;
	const auto shownTop = (mode() == PanelMode::Default)
		? st::groupCallTitleTop
		: (st::groupCallWideContentTop
			- st::groupCallTitleLabel.style.font->height) / 2;
	const auto shown = _rtmpFull
		? _wideControlsAnimation.value(_wideControlsShown ? 1. : 0.)
		: 1.;
	const auto top = anim::interpolate(
		-_title->height() - st::boxRadius,
		shownTop,
		shown);
	const auto left = titleRect.x();

	const auto notEnough = std::max(0, best - titleRect.width());
	const auto titleMaxWidth = _title->textMaxWidth();
	const auto viewersMaxWidth = _viewers ? _viewers->textMaxWidth() : 0;
	const auto viewersNotEnough = std::clamp(
		viewersMaxWidth - titleMaxWidth,
		0,
		notEnough
	) + std::max(
		(notEnough - std::abs(viewersMaxWidth - titleMaxWidth)) / 2,
		0);
	_title->resizeToWidth(
		_title->textMaxWidth() - (notEnough - viewersNotEnough));
	if (_viewers) {
		_viewers->resizeToWidth(_viewers->textMaxWidth() - viewersNotEnough);
	}
	const auto layout = [&](int position) {
		_title->moveToLeft(position, top);
		position += _title->width();
		if (_viewers) {
			_titleSeparator->moveToLeft(position + sep, top);
			position += sep + _titleSeparator->width() + sep;
			_viewers->moveToLeft(position, top);
			position += _viewers->width();
		}
		if (_recordingMark) {
			const auto markTop = top + st::groupCallRecordingMarkTop;
			_recordingMark->move(
				position,
				markTop - st::groupCallRecordingMarkSkip);
		}
		if (_titleBackground) {
			const auto bottom = _title->y()
				+ _title->height()
				+ (st::boxRadius / 2);
			const auto height = std::max(bottom, st::boxRadius * 2);
			_titleBackground->setGeometry(
				_title->x() - st::boxRadius,
				bottom - height,
				(position - _title->x()
					+ st::boxRadius
					+ (_recordingMark
						? (_recordingMark->width() + st::boxRadius / 2)
						: st::boxRadius)),
				height);
		}
	};

	if (mode() == PanelMode::Wide && Platform::WindowTitleAlignsLeft()) {
		layout(left);
	} else if (from >= left && from + best <= left + titleRect.width()) {
		layout(from);
	} else if (titleRect.width() < best) {
		layout(left);
	} else if (from < left) {
		layout(left);
	} else {
		layout(left + titleRect.width() - best);
	}
	_window->setControlsShown(shown);
}

void Panel::refreshTitleColors() {
	if (!_title) {
		return;
	}
	auto gray = st::groupCallMemberNotJoinedStatus->c;
	const auto wide = (_mode.current() == PanelMode::Wide);
	_title->setTextColorOverride(wide
		? std::make_optional(gray)
		: std::nullopt);
	if (_viewers) {
		_viewers->setTextColorOverride(gray);
		gray.setAlphaF(gray.alphaF() * 0.5);
		_titleSeparator->setTextColorOverride(gray);
	}
}

void Panel::paint(QRect clip) {
	auto p = QPainter(widget());

	auto region = QRegion(clip);
	for (const auto &rect : region) {
		p.fillRect(rect, st::groupCallBg);
	}
}

bool Panel::handleClose() {
	if (_call) {
		window()->hide();
		if (Platform::IsWayland()) {
			if (const auto handle = window()->windowHandle()) {
				handle->destroy();
			}
		}
		return true;
	}
	return false;
}

not_null<Window*> Panel::callWindow() const {
	return _window.get();
}

not_null<Ui::RpWindow*> Panel::window() const {
	return _window->window();
}

not_null<Ui::RpWidget*> Panel::widget() const {
	return _window->widget();
}

} // namespace Calls::Group

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/calls_instance.h"

#include "apiwrap.h"
#include "base/platform/base_platform_file_utilities.h"
#include "base/platform/base_platform_info.h"
#include "base/unixtime.h"
#include "boxes/abstract_box.h" // Ui::show().
#include "calls/group/calls_choose_join_as.h"
#include "calls/group/calls_group_call.h"
#include "calls/group/calls_group_call.h"
#include "calls/group/calls_group_common.h"
#include "calls/group/calls_group_panel.h"
#include "calls/group/calls_group_rtmp.h"
#include "calls/calls_call.h"
#include "calls/calls_call.h"
#include "calls/calls_panel.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_changes.h"
#include "data/data_group_call.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "media/audio/media_audio_track.h"
#include "mtproto/dedicated_file_loader.h"
#include "mtproto/mtproto_config.h"
#include "mtproto/mtproto_dh_utils.h"
#include "platform/platform_specific.h"
#include "ui/boxes/confirm_box.h"

#include <tgcalls/VideoCaptureInterface.h>
#include <tgcalls/StaticThreads.h>

#include <QtCore/QVersionNumber>

#include <opus.h>

namespace Calls {
namespace {

constexpr auto kDailyRefreshTimeout = 24 * 3600 * crl::time(1000);
constexpr auto kVoipModelsVersion = 1;
constexpr auto kVoipModelSize = 1'998'208;
constexpr auto kVoipModelWaitTimeout = crl::time(4000);

using CallSound = Call::Delegate::CallSound;
using GroupCallSound = GroupCall::Delegate::GroupCallSound;

[[nodiscard]] QString VoipModelsFolder() {
	return cWorkingDir() + u"tdata/voip_models"_q;
}

[[nodiscard]] QString VoipModelPath(uint64 id) {
	return VoipModelsFolder() + '/' + QString::number(id);
}

[[nodiscard]] uint64 VoipModelId(const QFileInfo &info) {
	const auto name = info.fileName();
	const auto id = name.toULongLong();
	return (id && name == QString::number(id)) ? id : 0;
}

[[nodiscard]] QFileInfoList VoipModelFiles() {
	return QDir(VoipModelsFolder()).entryInfoList(
		QDir::Files,
		QDir::Time);
}

[[nodiscard]] bool VoipModelsUsable() {
	static const auto result = [] {
		const auto version = QString::fromLatin1(opus_get_version_string());
		// The models are DRED weights, other versions use another format.
		const auto number = QVersionNumber::fromString(
			version.section(' ', 1));
		const auto usable = (opus_dred_get_size() > 0)
			&& (number.majorVersion() == 1)
			&& (number.minorVersion() == 6);
		if (!usable) {
			LOG(("Calls Info: No Opus DRED in %1, skipping VoIP models."
				).arg(version));
		}
		return usable;
	}();
	return result;
}

[[nodiscard]] QString FindVoipModel() {
	for (const auto &info : VoipModelFiles()) {
		const auto id = VoipModelId(info);
		if (id && info.size() > 0) {
			return VoipModelPath(id);
		}
	}
	return QString();
}

} // namespace

class Instance::Delegate final
	: public Call::Delegate
	, public GroupCall::Delegate {
public:
	explicit Delegate(not_null<Instance*> instance);

	DhConfig getDhConfig() const override;

	void callFinished(not_null<Call*> call) override;
	void callFailed(not_null<Call*> call) override;
	void callRedial(not_null<Call*> call) override;
	void callRequestPermissionsOrFail(
		Fn<void()> onSuccess,
		bool video) override;
	void callPlaySound(CallSound sound) override;
	auto callGetVideoCapture(
		const QString &deviceId,
		bool isScreenCapture)
	-> std::shared_ptr<tgcalls::VideoCaptureInterface> override;

	void groupCallFinished(not_null<GroupCall*> call) override;
	void groupCallFailed(not_null<GroupCall*> call) override;
	void groupCallRequestPermissionsOrFail(Fn<void()> onSuccess) override;
	void groupCallPlaySound(GroupCallSound sound) override;
	auto groupCallGetVideoCapture(const QString &deviceId)
		-> std::shared_ptr<tgcalls::VideoCaptureInterface> override;
	FnMut<void()> groupCallAddAsyncWaiter() override;

	std::optional<QString> recorderCameraId;

private:
	const not_null<Instance*> _instance;

};

Instance::Delegate::Delegate(not_null<Instance*> instance)
: _instance(instance) {
}

DhConfig Instance::Delegate::getDhConfig() const {
	return *_instance->_cachedDhConfig;
}

void Instance::Delegate::callFinished(not_null<Call*> call) {
	crl::on_main(call, [=] {
		if (call->ratingInPanel()) {
			return;
		}
		_instance->destroyCall(call);
	});
}

void Instance::Delegate::callFailed(not_null<Call*> call) {
	crl::on_main(call, [=] {
		_instance->destroyCall(call);
	});
}

void Instance::Delegate::callRedial(not_null<Call*> call) {
	Expects(!call->conferenceInvite());

	if (_instance->_currentCall.get() == call) {
		_instance->refreshDhConfig();
	}
}

void Instance::Delegate::callRequestPermissionsOrFail(
		Fn<void()> onSuccess,
		bool video) {
	_instance->requestPermissionsOrFail(std::move(onSuccess), video);
}

void Instance::Delegate::callPlaySound(CallSound sound) {
	_instance->playSoundOnce([&] {
		switch (sound) {
		case CallSound::Busy: return "call_busy";
		case CallSound::Ended: return "call_end";
		case CallSound::Connecting: return "call_connect";
		}
		Unexpected("CallSound in Instance::callPlaySound.");
	}());
}

auto Instance::Delegate::callGetVideoCapture(
	const QString &deviceId,
	bool isScreenCapture)
-> std::shared_ptr<tgcalls::VideoCaptureInterface> {
	return _instance->getVideoCapture(deviceId, isScreenCapture);
}

void Instance::Delegate::groupCallFinished(not_null<GroupCall*> call) {
	crl::on_main(call, [=] {
		_instance->destroyGroupCall(call);
	});
}

void Instance::Delegate::groupCallFailed(not_null<GroupCall*> call) {
	crl::on_main(call, [=] {
		_instance->destroyGroupCall(call);
	});
}

void Instance::Delegate::groupCallRequestPermissionsOrFail(
		Fn<void()> onSuccess) {
	_instance->requestPermissionsOrFail(std::move(onSuccess), false);
}

void Instance::Delegate::groupCallPlaySound(GroupCallSound sound) {
	_instance->playSoundOnce([&] {
		switch (sound) {
		case GroupCallSound::Started: return "group_call_start";
		case GroupCallSound::Ended: return "group_call_end";
		case GroupCallSound::AllowedToSpeak: return "group_call_allowed";
		case GroupCallSound::Connecting: return "group_call_connect";
		case GroupCallSound::RecordingStarted:
			return "group_call_recording_start";
		}
		Unexpected("GroupCallSound in Instance::groupCallPlaySound.");
	}());
}

auto Instance::Delegate::groupCallGetVideoCapture(const QString &deviceId)
-> std::shared_ptr<tgcalls::VideoCaptureInterface> {
	return _instance->getVideoCapture(deviceId, false);
}

FnMut<void()> Instance::Delegate::groupCallAddAsyncWaiter() {
	return _instance->addAsyncWaiter();
}

Instance::Instance()
: _delegate(std::make_unique<Delegate>(this))
, _cachedDhConfig(std::make_unique<DhConfig>())
, _chooseJoinAs(std::make_unique<Group::ChooseJoinAsProcess>())
, _startWithRtmp(std::make_unique<Group::StartRtmpProcess>())
, _voipModelPath(VoipModelsUsable() ? FindVoipModel() : QString())
, _voipModelsTimer([=] {
	if (const auto session = Core::App().maybePrimarySession()) {
		requestVoipModels(session);
	}
}) {
	Core::App().domain().activeSessionValue(
	) | rpl::on_next([=](Main::Session *session) {
		if (session && !_voipModelsTimer.isActive()) {
			requestVoipModels(session);
		}
	}, _lifetime);
}

Instance::~Instance() {
	destroyCurrentCall();

	while (!_asyncWaiters.empty()) {
		_asyncWaiters.front()->acquire();
		_asyncWaiters.erase(_asyncWaiters.begin());
	}
}

void Instance::startOutgoingCall(
		not_null<UserData*> user,
		StartOutgoingCallArgs args) {
	if (activateCurrentCall()
		|| (!args.isConfirmed && activateUnconfirmedCall(user))) {
		return;
	}
	if (user->callsStatus() == UserData::CallsStatus::Private) {
		// Request full user once more to refresh the setting in case it was changed.
		user->session().api().requestFullPeer(user);
		Ui::show(Ui::MakeInformBox(tr::lng_call_error_not_available(
			tr::now,
			lt_user,
			user->name())));
		return;
	}
	const auto session = &user->session();
	requestPermissionsOrFail(crl::guard(session, [=] {
		if (session->account().maybeSession() != session
			|| activateCurrentCall()
			|| (!args.isConfirmed && activateUnconfirmedCall(user))) {
			return;
		}
		createCall(user, Call::Type::Outgoing, args);
	}), args.video);
}

void Instance::startOrJoinGroupCall(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		StartGroupCallArgs args) {
	const auto start = [=](StartGroupCallArgs args) {
		using JoinConfirm = Calls::StartGroupCallArgs::JoinConfirm;
		const auto existing = peer->groupCall();
		const auto existingId = existing ? existing->id() : CallId();
		const auto context = (args.confirm == JoinConfirm::Always)
			? Group::ChooseJoinAsProcess::Context::JoinWithConfirm
			: existing
			? Group::ChooseJoinAsProcess::Context::Join
			: args.scheduleNeeded
			? Group::ChooseJoinAsProcess::Context::CreateScheduled
			: Group::ChooseJoinAsProcess::Context::Create;
		const auto done = [=](Group::JoinInfo info) {
			const auto call = info.peer->groupCall();
			if ((call ? call->id() : CallId()) != existingId) {
				return;
			} else if (call && !call->loaded() && !call->rtmp()) {
				return;
			}
			info.joinHash = args.joinHash;
			if (call) {
				info.rtmp = call->rtmp();
			}
			createGroupCall(
				std::move(info),
				call ? call->input() : MTP_inputGroupCall({}, {}));
		};
		_chooseJoinAs->start(peer, context, show, done);
	};
	confirmLeaveCurrent(show, peer, args, start);
}

void Instance::startOrJoinConferenceCall(StartConferenceInfo args) {
	Expects(args.call || args.show);

	const auto source = base::make_weak((args.migrating && !args.call)
		? currentCall()
		: nullptr);
	if (source
		&& _startingGroupCall
		&& _startingGroupCall->createRequestSent()
		&& _startingGroupCallSource.get() == source.get()) {
		return;
	}

	const auto migrationInfo = (args.migrating
		&& args.call
		&& _currentCallPanel)
		? _currentCallPanel->migrationInfo()
		: ConferencePanelMigration();
	if (!args.migrating) {
		destroyCurrentCall();
	}

	const auto session = args.show
		? &args.show->session()
		: &args.call->session();
	auto call = std::make_unique<GroupCall>(_delegate.get(), args);
	const auto raw = call.get();

	session->account().sessionChanges(
	) | rpl::on_next([=] {
		destroyGroupCall(raw);
	}, raw->lifetime());

	if (args.call) {
		_currentGroupCallPanel = std::make_unique<Group::Panel>(
			raw,
			migrationInfo);
		_currentGroupCall = std::move(call);
		_currentGroupCallChanges.fire_copy(raw);
		finishConferenceInvitations(args);
		if (args.migrating) {
			destroyCurrentCall(args.call.get(), args.linkSlug);
		}
	} else {
		if (const auto was = base::take(_startingGroupCall)) {
			destroyGroupCall(was.get());
		}
		_startingGroupCall = std::move(call);
		_startingGroupCallSource = source;
		_currentCallChanges.events() | rpl::filter([=](Call *now) {
			return now && (_startingGroupCall.get() == raw);
		}) | rpl::on_next([=] {
			_delegate->groupCallFinished(raw);
		}, raw->lifetime());
		if (source) {
			rpl::combine(
				source->mutedValue(),
				source->stateValue()
			) | rpl::filter([=](bool muted, Call::State state) {
				return (_startingGroupCall.get() == raw)
					&& (muted || state != Call::State::Established);
			}) | rpl::on_next([=] {
				raw->setMuted(MuteState::Muted);
			}, raw->lifetime());
		}
	}
}

void Instance::startedConferenceReady(
		not_null<GroupCall*> call,
		StartConferenceInfo args) {
	if (_startingGroupCall.get() != call) {
		return;
	}
	const auto current = currentCall();
	if (current && current != _startingGroupCallSource.get()) {
		_delegate->groupCallFinished(call);
		return;
	}
	const auto migrationInfo = _currentCallPanel
		? _currentCallPanel->migrationInfo()
		: ConferencePanelMigration();
	_currentGroupCallPanel = std::make_unique<Group::Panel>(
		call,
		migrationInfo);
	_currentGroupCall = std::move(_startingGroupCall);
	_currentGroupCallChanges.fire_copy(call);
	const auto real = call->sharedCall().get();
	const auto link = real->conferenceInviteLink();
	const auto slug = Group::ExtractConferenceSlug(link);
	finishConferenceInvitations(args);
	destroyCurrentCall(real, slug);
}

void Instance::finishConferenceInvitations(const StartConferenceInfo &args) {
	Expects(_currentGroupCallPanel != nullptr);

	if (!args.invite.empty()) {
		_currentGroupCallPanel->migrationInviteUsers(std::move(args.invite));
	} else if (args.sharingLink) {
		_currentGroupCallPanel->migrationShowShareLink();
	}
}

void Instance::confirmLeaveCurrent(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		StartGroupCallArgs args,
		Fn<void(StartGroupCallArgs)> confirmed) {
	using JoinConfirm = Calls::StartGroupCallArgs::JoinConfirm;

	auto confirmedArgs = args;
	confirmedArgs.confirm = JoinConfirm::None;

	const auto askConfirmation = [&](QString text, QString button) {
		show->showBox(Ui::MakeConfirmBox({
			.text = text,
			.confirmed = [=] {
				show->hideLayer();
				confirmed(confirmedArgs);
			},
			.confirmText = button,
		}));
	};
	if (args.confirm != JoinConfirm::None && inCall()) {
		// Do you want to leave your active voice chat
		// to join a voice chat in this group?
		askConfirmation(
			(peer->isBroadcast()
				? tr::lng_call_leave_to_other_sure_channel
				: tr::lng_call_leave_to_other_sure)(tr::now),
			tr::lng_call_bar_hangup(tr::now));
	} else if (args.confirm != JoinConfirm::None && inGroupCall()) {
		const auto now = currentGroupCall()->peer();
		if (now == peer) {
			activateCurrentCall(args.joinHash);
		} else if (currentGroupCall()->scheduleDate()) {
			confirmed(confirmedArgs);
		} else {
			askConfirmation(
				((peer->isBroadcast() && now->isBroadcast())
					? tr::lng_group_call_leave_channel_to_other_sure_channel
					: now->isBroadcast()
					? tr::lng_group_call_leave_channel_to_other_sure
					: peer->isBroadcast()
					? tr::lng_group_call_leave_to_other_sure_channel
					: tr::lng_group_call_leave_to_other_sure)(tr::now),
				tr::lng_group_call_leave(tr::now));
		}
	} else {
		confirmed(args);
	}
}

void Instance::showStartWithRtmp(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer) {
	_startWithRtmp->start(peer, show, [=](Group::JoinInfo info) {
		confirmLeaveCurrent(show, peer, {}, [=](auto) {
			_startWithRtmp->close();
			createGroupCall(std::move(info), MTP_inputGroupCall({}, {}));
		});
	});
}

not_null<Media::Audio::Track*> Instance::ensureSoundLoaded(
		const QString &key) {
	const auto i = _tracks.find(key);
	if (i != end(_tracks)) {
		return i->second.get();
	}
	const auto result = _tracks.emplace(
		key,
		Media::Audio::Current().createTrack()).first->second.get();
	result->fillFromFile(Core::App().settings().getSoundPath(key));
	return result;
}

void Instance::playSoundOnce(const QString &key) {
	ensureSoundLoaded(key)->playOnce();
}

void Instance::destroyCall(not_null<Call*> call) {
	if (_currentCall.get() == call) {
		const auto groupCallWindow = _currentGroupCallPanel
			? _currentGroupCallPanel->window().get()
			: nullptr;
		const auto reused = (_currentCallPanel->window() == groupCallWindow);
		_currentCallPanel->closeBeforeDestroy(reused);
		_currentCallPanel = nullptr;

		auto taken = base::take(_currentCall);
		_currentCallChanges.fire(nullptr);
		taken.reset();

		if (Core::Quitting()) {
			LOG(("Calls::Instance doesn't prevent quit any more."));
		}
		Core::App().quitPreventFinished();
	}
}

void Instance::createCall(
		not_null<UserData*> user,
		CallType type,
		StartOutgoingCallArgs args) {
	struct Performer final {
		explicit Performer(Fn<void(bool, bool, const Performer &)> callback)
		: callback(std::move(callback)) {
		}
		Fn<void(bool, bool, const Performer &)> callback;
	};
	const auto performer = Performer([=](
			bool video,
			bool isConfirmed,
			const Performer &repeater) {
		const auto delegate = _delegate.get();
		auto call = std::make_unique<Call>(delegate, user, type, video);
		if (isConfirmed) {
			call->applyUserConfirmation();
		}
		const auto raw = call.get();

		user->session().account().sessionChanges(
		) | rpl::on_next([=] {
			destroyCall(raw);
		}, raw->lifetime());

		if (_currentCall && _currentCall->ratingInPanel()) {
			_currentCall->finishRating();
			destroyCall(_currentCall.get());
		}
		if (_currentCall) {
			_currentCallPanel->replaceCall(raw);
			std::swap(_currentCall, call);
			call->hangup();
		} else {
			_currentCallPanel = std::make_unique<Panel>(raw);
			_currentCall = std::move(call);
		}
		if (raw->state() == Call::State::WaitingUserConfirmation) {
			_currentCallPanel->startOutgoingRequests(
			) | rpl::on_next([=](bool video) {
				repeater.callback(video, true, repeater);
			}, raw->lifetime());
		} else {
			refreshServerConfig(&user->session());
			refreshDhConfig();
		}
		_currentCallChanges.fire_copy(raw);
	});
	performer.callback(args.video, args.isConfirmed, performer);
}

void Instance::destroyGroupCall(not_null<GroupCall*> call) {
	if (_currentGroupCall.get() == call) {
		_currentGroupCallPanel->closeBeforeDestroy();
		_currentGroupCallPanel = nullptr;

		auto taken = base::take(_currentGroupCall);
		_currentGroupCallChanges.fire(nullptr);
		taken.reset();

		if (Core::Quitting()) {
			LOG(("Calls::Instance doesn't prevent quit any more."));
		}
		Core::App().quitPreventFinished();
	} else if (_startingGroupCall.get() == call) {
		base::take(_startingGroupCall);
	}
}

void Instance::createGroupCall(
		Group::JoinInfo info,
		const MTPInputGroupCall &inputCall) {
	destroyCurrentCall();

	auto call = std::make_unique<GroupCall>(
		_delegate.get(),
		std::move(info),
		inputCall);
	const auto raw = call.get();

	info.peer->session().account().sessionChanges(
	) | rpl::on_next([=] {
		destroyGroupCall(raw);
	}, raw->lifetime());

	_currentGroupCallPanel = std::make_unique<Group::Panel>(raw);
	_currentGroupCall = std::move(call);
	_currentGroupCallChanges.fire_copy(raw);
}

void Instance::refreshDhConfig() {
	Expects(_currentCall != nullptr);
	Expects(!_currentCall->conferenceInvite());

	const auto weak = base::make_weak(_currentCall);
	_currentCall->user()->session().api().request(MTPmessages_GetDhConfig(
		MTP_int(_cachedDhConfig->version),
		MTP_int(MTP::ModExpFirst::kRandomPowerSize)
	)).done([=](const MTPmessages_DhConfig &result) {
		const auto call = weak.get();
		const auto random = updateDhConfig(result);
		if (!call) {
			return;
		}
		if (!random.empty()) {
			Assert(random.size() == MTP::ModExpFirst::kRandomPowerSize);
			call->start(random);
		} else {
			_delegate->callFailed(call);
		}
	}).fail([=] {
		const auto call = weak.get();
		if (!call) {
			return;
		}
		_delegate->callFailed(call);
	}).send();
}

bytes::const_span Instance::updateDhConfig(
		const MTPmessages_DhConfig &data) {
	const auto validRandom = [](const QByteArray & random) {
		if (random.size() != MTP::ModExpFirst::kRandomPowerSize) {
			return false;
		}
		return true;
	};
	return data.match([&](const MTPDmessages_dhConfig &data)
	-> bytes::const_span {
		auto primeBytes = bytes::make_vector(data.vp().v);
		if (!MTP::IsPrimeAndGood(primeBytes, data.vg().v)) {
			LOG(("API Error: bad p/g received in dhConfig."));
			return {};
		} else if (!validRandom(data.vrandom().v)) {
			return {};
		}
		_cachedDhConfig->g = data.vg().v;
		_cachedDhConfig->p = std::move(primeBytes);
		_cachedDhConfig->version = data.vversion().v;
		return bytes::make_span(data.vrandom().v);
	}, [&](const MTPDmessages_dhConfigNotModified &data)
	-> bytes::const_span {
		if (!_cachedDhConfig->g || _cachedDhConfig->p.empty()) {
			LOG(("API Error: dhConfigNotModified on zero version."));
			return {};
		} else if (!validRandom(data.vrandom().v)) {
			return {};
		}
		return bytes::make_span(data.vrandom().v);
	});
}

void Instance::refreshServerConfig(not_null<Main::Session*> session) {
	if (_serverConfigRequestSession) {
		return;
	}
	if (_lastServerConfigUpdateTime
		&& ((crl::now() - _lastServerConfigUpdateTime)
			< kDailyRefreshTimeout)) {
		return;
	}
	_serverConfigRequestSession = session;
	session->api().request(MTPphone_GetCallConfig(
	)).done([=](const MTPDataJSON &result) {
		_serverConfigRequestSession = nullptr;
		_lastServerConfigUpdateTime = crl::now();

		const auto &json = result.c_dataJSON().vdata().v;
		UpdateConfig(std::string(json.data(), json.size()));
	}).fail([=] {
		_serverConfigRequestSession = nullptr;
	}).send();
}

QString Instance::voipModelPath() const {
	return _voipModelUnavailable ? QString() : _voipModelPath;
}

auto Instance::readVoipModel() const
-> std::shared_ptr<const std::vector<uint8_t>> {
	const auto path = voipModelPath();
	if (path.isEmpty()) {
		return nullptr;
	}
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)
		|| file.size() != kVoipModelSize) {
		return nullptr;
	}
	auto result = std::vector<uint8_t>(kVoipModelSize);
	const auto read = file.read(
		reinterpret_cast<char*>(result.data()),
		kVoipModelSize);
	return (read == kVoipModelSize)
		? std::make_shared<std::vector<uint8_t>>(std::move(result))
		: nullptr;
}

bool Instance::waitForVoipModel(
		rpl::lifetime &lifetime,
		Fn<void()> resume) {
	const auto loading = [=] {
		return voipModelPath().isEmpty()
			&& (_voipModelsRequestId || _voipModelLoader);
	};
	if (_voipModelWaitExpired || !loading()) {
		return false;
	}
	const auto timer = lifetime.make_state<base::Timer>([=] {
		_voipModelWaitExpired = true;
		resume();
	});
	timer->callOnce(kVoipModelWaitTimeout, Qt::PreciseTimer);
	_voipModelUpdates.events() | rpl::filter([=] {
		return timer->isActive() && !loading();
	}) | rpl::on_next([=] {
		timer->cancel();
		resume();
	}, lifetime);
	return true;
}

void Instance::requestVoipModels(not_null<Main::Session*> session) {
	if (!VoipModelsUsable()) {
		return;
	}
	_voipModelsTimer.callOnce(kDailyRefreshTimeout, Qt::PreciseTimer);
	_voipModelsRequestId = session->api().request(
		MTPmessages_GetVoipModels(MTP_int(kVoipModelsVersion))
	).done([=](
			const MTPVector<MTPVoipModel> &result,
			mtpRequestId requestId) {
		const auto &list = result.v;
		applyVoipModel(
			session,
			requestId,
			(list.empty()
				? nullptr
				: &list.front().data().vdocument()));
		_voipModelUpdates.fire({});
	}).fail([=](const MTP::Error &, mtpRequestId requestId) {
		applyVoipModel(session, requestId, nullptr);
		_voipModelUpdates.fire({});
	}).handleAllErrors().send();
}

void Instance::applyVoipModel(
		not_null<Main::Session*> session,
		mtpRequestId requestId,
		const MTPDocument *document) {
	if (_voipModelsRequestId != requestId) {
		return;
	}
	_voipModelsRequestId = 0;
	_voipModelLoader = nullptr;
	const auto fields = (document && document->type() == mtpc_document)
		? &document->c_document()
		: nullptr;
	const auto size = fields ? int64(fields->vsize().v) : int64();
	_voipModelUnavailable = !fields
		|| !fields->vid().v
		|| fields->vdc_id().v <= 0
		|| size <= 0
		|| size > MTP::DedicatedLoader::kMaxFileSize;
	if (_voipModelUnavailable) {
		return;
	}
	const auto id = fields->vid().v;
	const auto path = VoipModelPath(id);
	const auto info = QFileInfo(path);
	if (info.isFile() && info.size() == size) {
		selectVoipModel(id);
		return;
	} else if (_voipModelPath == path) {
		_voipModelPath = QString();
	}
	loadVoipModel(session, *fields);
}

void Instance::loadVoipModel(
		not_null<Main::Session*> session,
		const MTPDdocument &fields) {
	const auto folder = VoipModelsFolder();
	const auto name = u"model.part"_q;
	const auto part = folder + '/' + name;
	if (QFile::exists(part) && !QFile::remove(part)) {
		return;
	}
	const auto id = fields.vid().v;
	const auto size = int64(fields.vsize().v);
	_voipModelLoader = std::make_unique<MTP::DedicatedLoader>(
		base::make_weak(session),
		folder,
		MTP::DedicatedLoader::File{
			.name = name,
			.size = size,
			.dcId = fields.vdc_id().v,
			.location = MTP_inputDocumentFileLocation(
				fields.vid(),
				fields.vaccess_hash(),
				fields.vfile_reference(),
				MTP_string()),
		});
	const auto loader = _voipModelLoader.get();
	loader->ready() | rpl::on_next([=](QString stage) {
		_voipModelLoader = nullptr;
		const auto path = VoipModelPath(id);
		if (QFileInfo(stage).size() == size
			&& base::Platform::RenameWithOverwrite(stage, path)) {
			selectVoipModel(id);
		}
		_voipModelUpdates.fire({});
	}, loader->lifetime());
	loader->failed() | rpl::on_next([=] {
		_voipModelLoader = nullptr;
		_voipModelUpdates.fire({});
	}, loader->lifetime());
	loader->start();
}

void Instance::selectVoipModel(uint64 id) {
	_voipModelPath = VoipModelPath(id);
	for (const auto &info : VoipModelFiles()) {
		const auto other = VoipModelId(info);
		if (other && other != id) {
			QFile::remove(info.absoluteFilePath());
		}
	}
}

void Instance::handleUpdate(
		not_null<Main::Session*> session,
		const MTPUpdate &update) {
	update.match([&](const MTPDupdatePhoneCall &data) {
		handleCallUpdate(session, data.vphone_call());
	}, [&](const MTPDupdatePhoneCallSignalingData &data) {
		handleSignalingData(session, data);
	}, [&](const MTPDupdateGroupCall &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateGroupCallConnection &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateGroupCallParticipants &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateGroupCallChainBlocks &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateGroupCallMessage &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateGroupCallEncryptedMessage &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateDeleteGroupCallMessages &data) {
		handleGroupCallUpdate(session, update);
	}, [&](const MTPDupdateMessageID &data) {
		handleGroupCallUpdate(session, update);
	}, [](const auto &) {
		Unexpected("Update type in Calls::Instance::handleUpdate.");
	});
}

void Instance::showInfoPanel(not_null<Call*> call) {
	if (_currentCall.get() == call) {
		_currentCallPanel->showAndActivate();
	}
}

void Instance::showInfoPanel(not_null<GroupCall*> call) {
	if (_currentGroupCall.get() == call) {
		_currentGroupCallPanel->showAndActivate();
	}
}

FnMut<void()> Instance::addAsyncWaiter() {
	const auto semaphore = std::make_shared<crl::semaphore>();
	const auto weak = base::make_weak(this);
	_asyncWaiters.emplace(semaphore);
	return [semaphore, weak] {
		semaphore->release();
		crl::on_main(weak, [semaphore, weak] {
			weak->_asyncWaiters.remove(semaphore);
		});
	};
}

void Instance::registerVideoStream(not_null<GroupCall*> call) {
	_streams[&call->peer()->session()].push_back(call);
}

bool Instance::isSharingScreen() const {
	return (_currentCall && _currentCall->isSharingScreen())
		|| (_currentGroupCall && _currentGroupCall->isSharingScreen());
}

bool Instance::isQuitPrevent() {
	if (!_currentCall || _currentCall->isIncomingWaiting()) {
		return false;
	}
	_currentCall->hangup();
	if (!_currentCall) {
		return false;
	}
	LOG(("Calls::Instance prevents quit, hanging up a call..."));
	return true;
}

void Instance::handleCallUpdate(
		not_null<Main::Session*> session,
		const MTPPhoneCall &call) {
	if (call.type() == mtpc_phoneCallRequested) {
		auto &phoneCall = call.c_phoneCallRequested();
		auto user = session->data().userLoaded(phoneCall.vadmin_id());
		if (!user) {
			LOG(("API Error: User not loaded for phoneCallRequested."));
		} else if (user->isSelf()) {
			LOG(("API Error: Self found in phoneCallRequested."));
		} else if (_currentCall
			&& _currentCall->user() == user
			&& _currentCall->id() == phoneCall.vid().v) {
			// May be a repeated phoneCallRequested update from getDifference.
			return;
		}
		if (inCall()
			&& _currentCall->type() == Call::Type::Outgoing
			&& _currentCall->user()->id == session->userPeerId()
			&& (user->id == _currentCall->user()->session().userPeerId())) {
			// Ignore call from the same running app, other account.
			return;
		}

		const auto &config = session->serverConfig();
		if (inCall() || inGroupCall() || !user || user->isSelf()) {
			const auto flags = phoneCall.is_video()
				? MTPphone_DiscardCall::Flag::f_video
				: MTPphone_DiscardCall::Flag(0);
			session->api().request(MTPphone_DiscardCall(
				MTP_flags(flags),
				MTP_inputPhoneCall(phoneCall.vid(), phoneCall.vaccess_hash()),
				MTP_int(0),
				MTP_phoneCallDiscardReasonBusy(),
				MTP_long(0)
			)).send();
		} else if (phoneCall.vdate().v + (config.callRingTimeoutMs / 1000)
			< base::unixtime::now()) {
			LOG(("Ignoring too old call."));
		} else {
			createCall(user, Call::Type::Incoming, { phoneCall.is_video() });
			_currentCall->handleUpdate(call);
		}
	} else if (!_currentCall
		|| (&_currentCall->user()->session() != session)
		|| !_currentCall->handleUpdate(call)) {
		DEBUG_LOG(("API Warning: unexpected phone call update %1").arg(call.type()));
	}
}

void Instance::handleGroupCallUpdate(
		not_null<Main::Session*> session,
		const MTPUpdate &update) {
	if (const auto i = _streams.find(session); i != end(_streams)) {
		for (auto j = begin(i->second); j != end(i->second);) {
			if (const auto strong = j->get()) {
				update.match([&](const MTPDupdateGroupCall &data) {
					strong->handlePossibleCreateOrJoinResponse(data);
					strong->handleUpdate(update);
				}, [&](const MTPDupdateGroupCallMessage &data) {
					strong->handleIncomingMessage(data);
				}, [&](const MTPDupdateGroupCallEncryptedMessage &data) {
					strong->handleIncomingMessage(data);
				}, [&](const MTPDupdateDeleteGroupCallMessages &data) {
					strong->handleDeleteMessages(data);
				}, [&](const MTPDupdateMessageID &data) {
					strong->handleMessageSent(data);
				}, [&](const MTPDupdateGroupCallParticipants &data) {
					strong->handleUpdate(update);
				}, [&](const MTPDupdateGroupCallChainBlocks &data) {
					strong->handleUpdate(update);
				}, [](const auto &) {
				});
				++j;
			} else {
				j = i->second.erase(j);
			}
		}
	}

	const auto groupCall = _currentGroupCall
		? _currentGroupCall.get()
		: _startingGroupCall.get();
	if (groupCall && (&groupCall->peer()->session() == session)) {
		update.match([&](const MTPDupdateGroupCall &data) {
			groupCall->handlePossibleCreateOrJoinResponse(data);
		}, [&](const MTPDupdateGroupCallMessage &data) {
			groupCall->handleIncomingMessage(data);
		}, [&](const MTPDupdateGroupCallEncryptedMessage &data) {
			groupCall->handleIncomingMessage(data);
		}, [&](const MTPDupdateDeleteGroupCallMessages &data) {
			groupCall->handleDeleteMessages(data);
		}, [&](const MTPDupdateMessageID &data) {
			groupCall->handleMessageSent(data);
		}, [](const auto &) {
		});
	}

	if (update.type() == mtpc_updateGroupCallConnection
		|| update.type() == mtpc_updateGroupCallMessage
		|| update.type() == mtpc_updateGroupCallEncryptedMessage
		|| update.type() == mtpc_updateDeleteGroupCallMessages
		|| update.type() == mtpc_updateMessageID) {
		return;
	}
	const auto callId = update.match([](const MTPDupdateGroupCall &data) {
		return data.vcall().match([](const auto &data) {
			return data.vid().v;
		});
	}, [](const MTPDupdateGroupCallParticipants &data) {
		return data.vcall().match([&](const MTPDinputGroupCall &data) {
			return data.vid().v;
		}, [](const auto &) -> CallId {
			Unexpected("slug/msg in Instance::handleGroupCallUpdate");
		});
	}, [](const MTPDupdateGroupCallChainBlocks &data) {
		return data.vcall().match([&](const MTPDinputGroupCall &data) {
			return data.vid().v;
		}, [](const auto &) -> CallId {
			Unexpected("slug/msg in Instance::handleGroupCallUpdate");
		});
	}, [](const auto &) -> CallId {
		Unexpected("Type in Instance::handleGroupCallUpdate.");
	});
	if (update.type() == mtpc_updateGroupCallChainBlocks) {
		const auto existing = session->data().groupCall(callId);
		if (existing && groupCall && groupCall->lookupReal() == existing) {
			groupCall->handleUpdate(update);
		}
	} else if (const auto existing = session->data().groupCall(callId)) {
		existing->enqueueUpdate(update);
	} else {
		applyGroupCallUpdateChecked(session, update);
	}
}

void Instance::applyGroupCallUpdateChecked(
		not_null<Main::Session*> session,
		const MTPUpdate &update) {
	const auto groupCall = _currentGroupCall
		? _currentGroupCall.get()
		: _startingGroupCall.get();
	if (groupCall && (&groupCall->peer()->session() == session)) {
		groupCall->handleUpdate(update);
	}
}

void Instance::handleSignalingData(
		not_null<Main::Session*> session,
		const MTPDupdatePhoneCallSignalingData &data) {
	if (!_currentCall
		|| (&_currentCall->user()->session() != session)
		|| !_currentCall->handleSignalingData(data)) {
		DEBUG_LOG(("API Warning: unexpected call signaling data %1"
			).arg(data.vphone_call_id().v));
	}
}

bool Instance::inCall() const {
	if (!_currentCall || _currentCall->ratingInPanel()) {
		return false;
	}
	const auto state = _currentCall->state();
	return (state != Call::State::Busy)
		&& (state != Call::State::WaitingUserConfirmation);
}

bool Instance::inGroupCall() const {
	if (!_currentGroupCall) {
		return false;
	}
	const auto state = _currentGroupCall->state();
	return (state != GroupCall::State::HangingUp)
		&& (state != GroupCall::State::Ended)
		&& (state != GroupCall::State::FailedHangingUp)
		&& (state != GroupCall::State::Failed);
}

void Instance::destroyCurrentCall(
		Data::GroupCall *migrateCall,
		const QString &migrateSlug) {
	if (const auto current = currentCall()) {
		current->hangup(migrateCall, migrateSlug);
		if (const auto still = currentCall()) {
			destroyCall(still);
		}
	}
	if (const auto current = currentGroupCall()) {
		if (!migrateCall || current->lookupReal() != migrateCall) {
			current->hangup();
			if (const auto still = currentGroupCall()) {
				destroyGroupCall(still);
			}
		}
	}
	base::take(_startingGroupCall);
}

bool Instance::hasVisiblePanel(Main::Session *session) const {
	if (inCall()) {
		return _currentCallPanel->isVisible()
			&& (!session || (&_currentCall->user()->session() == session));
	} else if (inGroupCall()) {
		return _currentGroupCallPanel->isVisible()
			&& (!session || (&_currentGroupCall->peer()->session() == session));
	}
	return false;
}

bool Instance::hasActivePanel(Main::Session *session) const {
	if (inCall()) {
		return _currentCallPanel->isActive()
			&& (!session || (&_currentCall->user()->session() == session));
	} else if (inGroupCall()) {
		return _currentGroupCallPanel->isActive()
			&& (!session || (&_currentGroupCall->peer()->session() == session));
	}
	return false;
}

bool Instance::activateCurrentCall(const QString &joinHash) {
	if (inCall()) {
		_currentCallPanel->showAndActivate();
		return true;
	} else if (inGroupCall()) {
		if (!joinHash.isEmpty()) {
			_currentGroupCall->rejoinWithHash(joinHash);
		}
		_currentGroupCallPanel->showAndActivate();
		return true;
	}
	return false;
}

bool Instance::activateUnconfirmedCall(not_null<UserData*> user) {
	if (_currentCall
		&& _currentCall->user() == user
		&& _currentCall->state() == Call::State::WaitingUserConfirmation) {
		_currentCallPanel->showAndActivate();
		return true;
	}
	return false;
}

bool Instance::minimizeCurrentActiveCall() {
	if (inCall() && _currentCallPanel->isActive()) {
		_currentCallPanel->minimize();
		return true;
	} else if (inGroupCall() && _currentGroupCallPanel->isActive()) {
		_currentGroupCallPanel->minimize();
		return true;
	}
	return false;
}

bool Instance::toggleFullScreenCurrentActiveCall() {
	if (inCall() && _currentCallPanel->isActive()) {
		_currentCallPanel->toggleFullScreen();
		return true;
	} else if (inGroupCall() && _currentGroupCallPanel->isActive()) {
		_currentGroupCallPanel->toggleFullScreen();
		return true;
	}
	return false;
}

bool Instance::closeCurrentActiveCall() {
	if (inGroupCall() && _currentGroupCallPanel->isActive()) {
		_currentGroupCallPanel->close();
		return true;
	}
	return false;
}

void Instance::hidePanelLayers() {
	if (_currentCallPanel) {
		_currentCallPanel->uiShow()->hideLayer();
	}
	if (_currentGroupCallPanel) {
		_currentGroupCallPanel->uiShow()->hideLayer();
	}
}

Call *Instance::currentCall() const {
	return _currentCall.get();
}

rpl::producer<Call*> Instance::currentCallValue() const {
	return _currentCallChanges.events_starting_with(currentCall());
}

GroupCall *Instance::currentGroupCall() const {
	return _currentGroupCall.get();
}

rpl::producer<GroupCall*> Instance::currentGroupCallValue() const {
	return _currentGroupCallChanges.events_starting_with(currentGroupCall());
}

void Instance::requestPermissionsOrFail(Fn<void()> onSuccess, bool video) {
	using Type = Platform::PermissionType;
	requestPermissionOrFail(Type::Microphone, [=] {
		auto callback = [=] { crl::on_main(onSuccess); };
		if (video) {
			requestPermissionOrFail(Type::Camera, std::move(callback));
		} else {
			callback();
		}
	});
}

void Instance::requestPermissionOrFail(Platform::PermissionType type, Fn<void()> onSuccess) {
	using Status = Platform::PermissionStatus;
	const auto status = Platform::GetPermissionStatus(type);
	if (status == Status::Granted) {
		onSuccess();
	} else if (status == Status::CanRequest) {
		Platform::RequestPermission(type, crl::guard(this, [=](Status status) {
			if (status == Status::Granted) {
				crl::on_main(onSuccess);
			} else {
				if (_currentCall) {
					_currentCall->hangup();
				}
			}
		}));
	} else {
		if (inCall()) {
			_currentCall->hangup();
		}
		if (inGroupCall()) {
			_currentGroupCall->hangup();
		}
		Ui::show(Ui::MakeConfirmBox({
			.text = tr::lng_no_mic_permission(),
			.confirmed = crl::guard(this, [=](Fn<void()> &&close) {
				Platform::OpenSystemSettingsForPermission(type);
				close();
			}),
			.confirmText = tr::lng_menu_settings(),
		}));
	}
}

std::shared_ptr<tgcalls::VideoCaptureInterface> Instance::getVideoCapture(
		std::optional<QString> deviceId,
		bool isScreenCapture) {
	if (deviceId && !isScreenCapture) {
		_delegate->recorderCameraId = std::nullopt;
	}
	if (auto result = isScreenCapture ? nullptr : _videoCapture.lock()) {
		const auto group = _startingGroupCall || _currentGroupCall;
		const auto sharing = _currentCall && _currentCall->isSharingScreen();
		const auto idle = !group
			&& (_currentCall
				? !_currentCall->peekVideoCapture()
				: _delegate->recorderCameraId.has_value());
		if (!deviceId && (sharing || idle)) {
			const auto id = Core::App().settings().cameraDeviceId();
			if (_delegate->recorderCameraId != id) {
				if (group) {
					_delegate->recorderCameraId = std::nullopt;
				} else {
					_delegate->recorderCameraId = id;
				}
				deviceId = id;
			}
		}
		if (deviceId) {
			result->switchToDevice(
				(deviceId->isEmpty()
					? Core::App().settings().cameraDeviceId()
					: *deviceId).toStdString(),
				isScreenCapture);
		}
		return result;
	}
	const auto startDeviceId = (deviceId && !deviceId->isEmpty())
		? *deviceId
		: Core::App().settings().cameraDeviceId();
	auto result = std::shared_ptr<tgcalls::VideoCaptureInterface>(
		tgcalls::VideoCaptureInterface::Create(
			tgcalls::StaticThreads::getThreads(),
			startDeviceId.toStdString(),
			isScreenCapture));
	if (!isScreenCapture) {
		if constexpr (Platform::IsMac()) {
			_videoCaptureNative = result;
			result = std::shared_ptr<tgcalls::VideoCaptureInterface>(
				std::make_shared<decltype(result)>(result),
				result.get());
		}
		_videoCapture = result;
		if (!deviceId) {
			_delegate->recorderCameraId = startDeviceId;
		}
	}
	return result;
}

void Instance::holdVideoCaptureUntilDisabled(
		not_null<tgcalls::VideoCaptureInterface*> capture) {
	const auto native = _videoCaptureNative.lock();
	if (native.get() == capture.get()) {
		native->withNativeImplementation([native](void *) {});
	}
}

void Instance::registerConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		MsgId messageId,
		bool incoming) {
	auto &info = _conferenceInvites[conferenceId].users[user];
	(incoming ? info.incoming : info.outgoing).emplace(messageId);
}

void Instance::unregisterConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		MsgId messageId,
		bool incoming,
		bool onlyStopCalling) {
	const auto i = _conferenceInvites.find(conferenceId);
	if (i == end(_conferenceInvites)) {
		return;
	}
	const auto j = i->second.users.find(user);
	if (j == end(i->second.users)) {
		return;
	}
	auto &info = j->second;
	if (!(incoming ? info.incoming : info.outgoing).remove(messageId)) {
		return;
	}
	if (!incoming) {
		user->owner().unregisterInvitedToCallUser(
			conferenceId,
			user,
			onlyStopCalling);
	}
	if (info.incoming.empty() && info.outgoing.empty()) {
		i->second.users.erase(j);
		if (i->second.users.empty()) {
			_conferenceInvites.erase(i);
		}
	}
	if (_currentCall
		&& _currentCall->user() == user
		&& _currentCall->conferenceInviteMsgId() == messageId
		&& _currentCall->state() == Call::State::WaitingIncoming) {
		destroyCurrentCall();
	}
}

void Instance::declineIncomingConferenceInvites(CallId conferenceId) {
	const auto i = _conferenceInvites.find(conferenceId);
	if (i == end(_conferenceInvites)) {
		return;
	}
	for (auto j = begin(i->second.users); j != end(i->second.users);) {
		const auto api = &j->first->session().api();
		for (const auto &messageId : base::take(j->second.incoming)) {
			api->request(MTPphone_DeclineConferenceCallInvite(
				MTP_int(messageId.bare)
			)).send();
		}
		if (j->second.outgoing.empty()) {
			j = i->second.users.erase(j);
		} else {
			++j;
		}
	}
	if (i->second.users.empty()) {
		_conferenceInvites.erase(i);
	}
}

void Instance::declineOutgoingConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		bool discard) {
	const auto i = _conferenceInvites.find(conferenceId);
	if (i == end(_conferenceInvites)) {
		return;
	}
	const auto j = i->second.users.find(user);
	if (j == end(i->second.users)) {
		return;
	}
	const auto api = &user->session().api();
	auto ids = base::take(j->second.outgoing);
	auto inputs = QVector<MTPint>();
	for (const auto &messageId : ids) {
		if (discard) {
			inputs.push_back(MTP_int(messageId.bare));
		} else {
			api->request(MTPphone_DeclineConferenceCallInvite(
				MTP_int(messageId.bare)
			)).send();
		}
	}
	if (!inputs.empty()) {
		user->owner().histories().deleteMessages(
			user->owner().history(user),
			std::move(inputs),
			true);
		for (const auto &messageId : ids) {
			if (const auto item = user->owner().message(user, messageId)) {
				item->destroy();
			}
		}
	}
	if (j->second.incoming.empty()) {
		i->second.users.erase(j);
		if (i->second.users.empty()) {
			_conferenceInvites.erase(i);
		}
	}
	user->owner().unregisterInvitedToCallUser(conferenceId, user, !discard);
}

void Instance::showConferenceInvite(
		not_null<UserData*> user,
		MsgId conferenceInviteMsgId) {
	const auto item = user->owner().message(user, conferenceInviteMsgId);
	const auto media = item ? item->media() : nullptr;
	const auto call = media ? media->call() : nullptr;
	const auto conferenceId = call ? call->conferenceId : 0;
	if (!conferenceId
		|| call->state != Data::CallState::Invitation
		|| user->isSelf()
		|| user->session().appConfig().callsDisabledForSession()) {
		return;
	} else if (_currentCall
		&& _currentCall->conferenceId() == conferenceId) {
		return;
	} else if (inGroupCall()
		&& _currentGroupCall->conference()
		&& _currentGroupCall->sharedCall()->id() == conferenceId) {
		return;
	}

	auto conferenceParticipants = call->otherParticipants;
	if (!ranges::contains(conferenceParticipants, user)) {
		conferenceParticipants.push_back(user);
	}

	const auto &config = user->session().serverConfig();
	if (inCall() || inGroupCall()) {
		declineIncomingConferenceInvites(conferenceId);
	} else if (item->date() + (config.callRingTimeoutMs / 1000)
		< base::unixtime::now()) {
		declineIncomingConferenceInvites(conferenceId);
		LOG(("Ignoring too old conference call invitation."));
	} else {
		const auto delegate = _delegate.get();
		const auto video = call->video;
		auto call = std::make_unique<Call>(
			delegate,
			user,
			conferenceId,
			conferenceInviteMsgId,
			std::move(conferenceParticipants),
			video);
		const auto raw = call.get();

		user->session().account().sessionChanges(
		) | rpl::on_next([=] {
			destroyCall(raw);
		}, raw->lifetime());

		if (_currentCall && _currentCall->ratingInPanel()) {
			_currentCall->finishRating();
			destroyCall(_currentCall.get());
		}
		if (_currentCall) {
			_currentCallPanel->replaceCall(raw);
			std::swap(_currentCall, call);
			call->hangup();
		} else {
			_currentCallPanel = std::make_unique<Panel>(raw);
			_currentCall = std::move(call);
		}
		_currentCallChanges.fire_copy(raw);
	}
}


} // namespace Calls

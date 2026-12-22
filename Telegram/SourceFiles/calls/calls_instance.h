/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "mtproto/sender.h"

namespace crl {
class semaphore;
} // namespace crl

namespace Data {
class GroupCall;
} // namespace Data

namespace Platform {
enum class PermissionType;
} // namespace Platform

namespace Media::Audio {
class Track;
} // namespace Media::Audio

namespace Main {
class Session;
} // namespace Main

namespace MTP {
class DedicatedLoader;
} // namespace MTP

namespace Ui {
class Show;
} // namespace Ui

namespace Calls::Group {
struct JoinInfo;
struct ConferenceInfo;
class Panel;
class ChooseJoinAsProcess;
class StartRtmpProcess;
} // namespace Calls::Group

namespace tgcalls {
class VideoCaptureInterface;
} // namespace tgcalls

namespace Calls {

class Call;
enum class CallType;
class GroupCall;
class Panel;
struct DhConfig;
struct InviteRequest;
struct StartConferenceInfo;

struct StartOutgoingCallArgs {
	bool video = false;
	bool isConfirmed = false;
};

struct StartGroupCallArgs {
	enum class JoinConfirm {
		None,
		IfNowInAnother,
		Always,
	};
	QString joinHash;
	JoinConfirm confirm = JoinConfirm::IfNowInAnother;
	bool scheduleNeeded = false;
};

struct ConferenceInviteMessages {
	base::flat_set<MsgId> incoming;
	base::flat_set<MsgId> outgoing;
};

struct ConferenceInvites {
	base::flat_map<not_null<UserData*>, ConferenceInviteMessages> users;
};

class Instance final : public base::has_weak_ptr {
public:
	Instance();
	~Instance();

	void startOutgoingCall(not_null<UserData*> user, StartOutgoingCallArgs);
	void startOrJoinGroupCall(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		StartGroupCallArgs args);
	void startOrJoinConferenceCall(StartConferenceInfo args);
	void startedConferenceReady(
		not_null<GroupCall*> call,
		StartConferenceInfo args);
	void showStartWithRtmp(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer);
	void handleUpdate(
		not_null<Main::Session*> session,
		const MTPUpdate &update);

	// Called by Data::GroupCall when it is appropriate by the 'version'.
	void applyGroupCallUpdateChecked(
		not_null<Main::Session*> session,
		const MTPUpdate &update);

	void showInfoPanel(not_null<Call*> call);
	void showInfoPanel(not_null<GroupCall*> call);
	[[nodiscard]] Call *currentCall() const;
	[[nodiscard]] rpl::producer<Call*> currentCallValue() const;
	[[nodiscard]] GroupCall *currentGroupCall() const;
	[[nodiscard]] rpl::producer<GroupCall*> currentGroupCallValue() const;
	[[nodiscard]] bool inCall() const;
	[[nodiscard]] bool inGroupCall() const;
	[[nodiscard]] bool hasVisiblePanel(
		Main::Session *session = nullptr) const;
	[[nodiscard]] bool hasActivePanel(
		Main::Session *session = nullptr) const;
	bool activateCurrentCall(const QString &joinHash = QString());
	bool minimizeCurrentActiveCall();
	bool toggleFullScreenCurrentActiveCall();
	bool closeCurrentActiveCall();
	void hidePanelLayers();
	[[nodiscard]] auto getVideoCapture(
		std::optional<QString> deviceId = std::nullopt,
		bool isScreenCapture = false)
		-> std::shared_ptr<tgcalls::VideoCaptureInterface>;
	void holdVideoCaptureUntilDisabled(
		not_null<tgcalls::VideoCaptureInterface*> capture);
	void requestPermissionsOrFail(Fn<void()> onSuccess, bool video = true);

	void registerConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		MsgId messageId,
		bool incoming);
	void unregisterConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		MsgId messageId,
		bool incoming,
		bool onlyStopCalling = false);
	void showConferenceInvite(
		not_null<UserData*> user,
		MsgId conferenceInviteMsgId);
	void declineIncomingConferenceInvites(CallId conferenceId);
	void declineOutgoingConferenceInvite(
		CallId conferenceId,
		not_null<UserData*> user,
		bool discard = false);

	[[nodiscard]] FnMut<void()> addAsyncWaiter();

	void registerVideoStream(not_null<GroupCall*> call);

	[[nodiscard]] bool isSharingScreen() const;
	[[nodiscard]] bool isQuitPrevent();

	[[nodiscard]] QString voipModelPath() const;
	[[nodiscard]] auto readVoipModel() const
		-> std::shared_ptr<const std::vector<uint8_t>>;
	[[nodiscard]] bool waitForVoipModel(
		rpl::lifetime &lifetime,
		Fn<void()> resume);

private:
	class Delegate;
	friend class Delegate;

	not_null<Media::Audio::Track*> ensureSoundLoaded(const QString &key);
	void playSoundOnce(const QString &key);

	void createCall(
		not_null<UserData*> user,
		CallType type,
		StartOutgoingCallArgs);
	void destroyCall(not_null<Call*> call);
	void finishConferenceInvitations(const StartConferenceInfo &args);

	void createGroupCall(
		Group::JoinInfo info,
		const MTPInputGroupCall &inputCall);
	void destroyGroupCall(not_null<GroupCall*> call);
	void confirmLeaveCurrent(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		StartGroupCallArgs args,
		Fn<void(StartGroupCallArgs)> confirmed);

	void requestPermissionOrFail(
		Platform::PermissionType type,
		Fn<void()> onSuccess);

	void refreshDhConfig();
	void refreshServerConfig(not_null<Main::Session*> session);
	void requestVoipModels(not_null<Main::Session*> session);
	void applyVoipModel(
		not_null<Main::Session*> session,
		mtpRequestId requestId,
		const MTPDocument *document);
	void loadVoipModel(
		not_null<Main::Session*> session,
		const MTPDdocument &fields);
	void selectVoipModel(uint64 id);
	bytes::const_span updateDhConfig(const MTPmessages_DhConfig &data);
	bool activateUnconfirmedCall(not_null<UserData*> user);

	void destroyCurrentCall(
		Data::GroupCall *migrateCall = nullptr,
		const QString &migrateSlug = QString());
	void handleCallUpdate(
		not_null<Main::Session*> session,
		const MTPPhoneCall &call);
	void handleSignalingData(
		not_null<Main::Session*> session,
		const MTPDupdatePhoneCallSignalingData &data);
	void handleGroupCallUpdate(
		not_null<Main::Session*> session,
		const MTPUpdate &update);

	const std::unique_ptr<Delegate> _delegate;
	const std::unique_ptr<DhConfig> _cachedDhConfig;

	crl::time _lastServerConfigUpdateTime = 0;
	base::weak_ptr<Main::Session> _serverConfigRequestSession;
	std::weak_ptr<tgcalls::VideoCaptureInterface> _videoCapture;
	std::weak_ptr<tgcalls::VideoCaptureInterface> _videoCaptureNative;

	std::unique_ptr<Call> _currentCall;
	rpl::event_stream<Call*> _currentCallChanges;
	std::unique_ptr<Panel> _currentCallPanel;

	std::unique_ptr<GroupCall> _currentGroupCall;
	std::unique_ptr<GroupCall> _startingGroupCall;
	base::weak_ptr<Call> _startingGroupCallSource;
	rpl::event_stream<GroupCall*> _currentGroupCallChanges;
	std::unique_ptr<Group::Panel> _currentGroupCallPanel;

	base::flat_map<QString, std::unique_ptr<Media::Audio::Track>> _tracks;

	const std::unique_ptr<Group::ChooseJoinAsProcess> _chooseJoinAs;
	const std::unique_ptr<Group::StartRtmpProcess> _startWithRtmp;

	base::flat_map<CallId, ConferenceInvites> _conferenceInvites;

	base::flat_set<std::shared_ptr<crl::semaphore>> _asyncWaiters;

	base::flat_map<
		not_null<Main::Session*>,
		std::vector<base::weak_ptr<GroupCall>>> _streams;

	QString _voipModelPath;
	std::unique_ptr<MTP::DedicatedLoader> _voipModelLoader;
	base::Timer _voipModelsTimer;
	rpl::event_stream<> _voipModelUpdates;
	mtpRequestId _voipModelsRequestId = 0;
	bool _voipModelUnavailable = false;
	bool _voipModelWaitExpired = false;

	rpl::lifetime _lifetime;

};

} // namespace Calls

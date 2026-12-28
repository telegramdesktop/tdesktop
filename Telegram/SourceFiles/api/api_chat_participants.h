/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "data/data_chat_participant_status.h"
#include "mtproto/sender.h"

class ApiWrap;
class ChannelData;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class Show;
} // namespace Ui

namespace Api {

class ChatParticipant final {
public:
	enum class Type {
		Creator,
		Admin,
		Member,
		Restricted,
		Left,
		Banned,
	};

	explicit ChatParticipant(
		const MTPChannelParticipant &p,
		not_null<PeerData*> peer);
	ChatParticipant(
		Type type,
		PeerId peerId,
		UserId by,
		ChatRestrictionsInfo restrictions,
		ChatAdminRightsInfo rights,
		bool canBeEdited = false,
		QString rank = QString());

	bool isUser() const;
	bool isCreator() const;
	bool isCreatorOrAdmin() const;
	bool isKicked() const;
	bool canBeEdited() const;

	UserId by() const;
	PeerId id() const;
	UserId userId() const;

	ChatRestrictionsInfo restrictions() const;
	ChatAdminRightsInfo rights() const;

	TimeId subscriptionDate() const;
	TimeId promotedSince() const;
	TimeId restrictedSince() const;
	TimeId memberSince() const;

	Type type() const;
	QString rank() const;

	void tryApplyCreatorTo(not_null<ChannelData*> channel) const;
private:
	Type _type = Type::Member;

	PeerId _peer;
	UserId _by; // Banned/Restricted/Promoted.

	bool _canBeEdited = false;

	QString _rank;
	TimeId _subscriptionDate = 0;
	TimeId _date = 0;

	ChatRestrictionsInfo _restrictions;
	ChatAdminRightsInfo _rights;
};

class ChatParticipants final {
public:
	struct Parsed {
		const int availableCount = 0;
		const std::vector<ChatParticipant> list;
	};

	using TLMembers = MTPDchannels_channelParticipants;
	using Members = const std::vector<ChatParticipant> &;
	explicit ChatParticipants(not_null<ApiWrap*> api);

	void requestLast(not_null<ChannelData*> channel);
	void requestBots(not_null<ChannelData*> channel);
	void requestAdmins(not_null<ChannelData*> channel);
	void requestCountDelayed(not_null<ChannelData*> channel);

	static Parsed Parse(
		not_null<ChannelData*> channel,
		const TLMembers &data);
	static Parsed ParseRecent(
		not_null<ChannelData*> channel,
		const TLMembers &data);
	[[nodiscard]] static bool ListsAllMembers(
		not_null<ChannelData*> channel,
		int availableCount,
		Members list);
	static void Restrict(
		not_null<ChannelData*> channel,
		not_null<PeerData*> participant,
		ChatRestrictionsInfo oldRights,
		ChatRestrictionsInfo newRights,
		Fn<void()> onDone,
		Fn<void(const MTP::Error&)> onFail);
	void add(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		const std::vector<not_null<UserData*>> &users,
		bool passGroupHistory = true,
		Fn<void(bool)> done = nullptr);

	void requestSelf(not_null<ChannelData*> channel);
	bool resolveInNews(
		not_null<ChannelData*> channel,
		std::optional<bool> inNews);
	void applyInNews(not_null<ChannelData*> channel, bool inNews);

	void requestForAdd(
		not_null<ChannelData*> channel,
		Fn<void(const TLMembers&)> callback);

	void kick(
		not_null<ChatData*> chat,
		not_null<PeerData*> participant);
	void kick(
		not_null<ChannelData*> channel,
		not_null<PeerData*> participant,
		ChatRestrictionsInfo currentRights,
		Fn<void()> done = nullptr);
	void unblock(
		not_null<ChannelData*> channel,
		not_null<PeerData*> participant);

	[[nodiscard]] rpl::producer<bool> kickedValue(
		not_null<ChannelData*> channel,
		not_null<PeerData*> participant);

	void loadSimilarPeers(not_null<PeerData*> peer);

	struct Peers {
		std::vector<not_null<PeerData*>> list;
		int more = 0;

		friend inline bool operator==(
			const Peers &,
			const Peers &) = default;
	};
	[[nodiscard]] const Peers &similar(not_null<PeerData*> peer);
	[[nodiscard]] auto similarLoaded() const
		-> rpl::producer<not_null<PeerData*>>;

	void loadRecommendations();
	[[nodiscard]] const Peers &recommendations() const;
	[[nodiscard]] rpl::producer<> recommendationsLoaded() const;

private:
	struct SimilarPeers {
		Peers peers;
		mtpRequestId requestId = 0;
	};
	struct SelfRequest {
		mtpRequestId requestId = 0;
		bool news = false;
	};

	void sendSelfRequest(not_null<ChannelData*> channel, bool news);
	[[nodiscard]] bool finishSelfRequest(
		not_null<ChannelData*> channel,
		mtpRequestId requestId);
	void cancelSelfRequest(not_null<ChannelData*> channel, bool newsOnly);
	void checkNewsDelayed(not_null<ChannelData*> channel);
	void sendNewsChecks();

	const not_null<Main::Session*> _session;

	MTP::Sender _api;

	using PeerRequests = base::flat_map<PeerData*, mtpRequestId>;

	PeerRequests _participantsRequests;
	PeerRequests _botsRequests;
	PeerRequests _adminsRequests;
	base::DelayedCallTimer _participantsCountRequestTimer;

	struct {
		ChannelData *channel = nullptr;
		mtpRequestId requestId = 0;
		Fn<void(const TLMembers&)> callback;
	} _forAdd;

	base::flat_map<
		not_null<ChannelData*>,
		SelfRequest> _selfParticipantRequests;
	base::flat_set<not_null<ChannelData*>> _newsChecks;
	base::flat_map<not_null<ChannelData*>, bool> _newsConfirmed;
	base::Timer _newsChecksTimer;

	using KickRequest = std::pair<
		not_null<ChannelData*>,
		not_null<PeerData*>>;
	base::flat_map<KickRequest, mtpRequestId> _kickRequests;

	struct Kicked {
		rpl::variable<bool> value = false;
		mtpRequestId requestId = 0;
	};
	void applyKicked(
		not_null<ChannelData*> channel,
		not_null<PeerData*> participant,
		bool kicked);

	base::flat_map<KickRequest, std::unique_ptr<Kicked>> _kicked;

	base::flat_map<not_null<PeerData*>, SimilarPeers> _similar;
	rpl::event_stream<not_null<PeerData*>> _similarLoaded;

	SimilarPeers _recommendations;
	rpl::variable<bool> _recommendationsLoaded = false;

};

} // namespace Api

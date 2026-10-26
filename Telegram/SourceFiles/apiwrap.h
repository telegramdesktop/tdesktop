/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"
#include "base/timer.h"
#include "data/stickers/data_stickers_set.h"
#include "mtproto/sender.h"

class TaskQueue;
class HistoryItem;
struct HistoryTranscription;
struct MessageGroupId;
struct SendingAlbum;
enum class SendMediaType;
struct FileLoadTo;
struct ChatRestrictionsInfo;

namespace Main {
class Session;
} // namespace Main

namespace Iv {
struct RichPage;
} // namespace Iv

namespace Data {
struct SharedContact;
enum class LoadDirection : char;
struct MessagePosition;
struct ReactionId;
struct UpdatedFileReferences;
class WallPaper;
struct ResolvedForwardDraft;
enum class DefaultNotify : uint8_t;
enum class StickersType : uchar;
class Forum;
class ForumTopic;
class Thread;
class Story;
class SavedMessages;
} // namespace Data

namespace InlineBots {
class Result;
} // namespace InlineBots

namespace Storage {
enum class SharedMediaType : signed char;
class DownloadMtprotoTask;
class Account;
} // namespace Storage

namespace Dialogs {
class Key;
} // namespace Dialogs

namespace Ui {
struct PreparedList;
class Show;
} // namespace Ui

namespace Api {

struct RoundVideoSource;
struct SearchResult;
struct GlobalMediaResult;

class Updates;
class Authorizations;
class AttachedStickers;
class BlockedPeers;
class CloudPassword;
class SelfDestruct;
class SensitiveContent;
class GlobalPrivacy;
class ReactionsNotifySettings;
class UserPrivacy;
class InviteLinks;
class ChatLinks;
class ViewsManager;
class ConfirmPhone;
class PeerPhoto;
class PeerColors;
class ShareThemes;
class Stories;
class BotInfoLocalizations;
class Polls;
class TodoLists;
class RichTasks;
class ChatParticipants;
class Communities;
class UnreadThings;
class Ringtones;
class ComposeWithAi;
class AiComposeStyles;
class Transcribes;
class Premium;
class ReadMetrics;
class FeedEvents;
class NewsReadMark;
class NewsInterests;
class NewsSettings;
class NewsVisit;
class Usernames;
class Websites;
class AgentProviders;

namespace details {

inline QString ToString(const QString &value) {
	return value;
}

inline QString ToString(int32 value) {
	return QString::number(value);
}

inline QString ToString(uint64 value) {
	return QString::number(value);
}

template <uchar Shift>
inline QString ToString(ChatIdType<Shift> value) {
	return QString::number(value.bare);
}

inline QString ToString(PeerId value) {
	return QString::number(value.value);
}

} // namespace details

template <
	typename ...Types,
	typename = std::enable_if_t<(sizeof...(Types) > 0)>>
QString RequestKey(Types &&...values) {
	const auto strings = { details::ToString(values)... };
	if (strings.size() == 1) {
		return *strings.begin();
	}

	auto result = QString();
	result.reserve(
		ranges::accumulate(strings, 0, ranges::plus(), &QString::size));
	for (const auto &string : strings) {
		result.append(string);
	}
	return result;
}

[[nodiscard]] TimeId UnixtimeFromMsgId(mtpMsgId msgId);

} // namespace Api

class ApiWrap final : public MTP::Sender {
public:
	using SendAction = Api::SendAction;
	using MessageToSend = Api::MessageToSend;
	using ReopenRefused = Fn<std::shared_ptr<Ui::Show>(
		std::shared_ptr<const Iv::RichPage>)>;

	explicit ApiWrap(not_null<Main::Session*> session);
	~ApiWrap();

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] Storage::Account &local() const;
	[[nodiscard]] Api::Updates &updates() const;

	void applyUpdates(
		const MTPUpdates &updates,
		uint64 sentMessageRandomId = 0) const;
	int applyAffectedHistory(
		PeerData *peer, // May be nullptr, like for deletePhoneCallHistory.
		const MTPmessages_AffectedHistory &result) const;

	void registerModifyRequest(const QString &key, mtpRequestId requestId);
	void clearModifyRequest(const QString &key);

	void saveCurrentDraftToCloud();
	mtpRequestId saveDraftToCloud(
		not_null<Data::Thread*> thread,
		const Data::Draft &draft,
		Fn<void()> done = nullptr,
		Fn<void(const MTP::Error &)> fail = nullptr);

	void savePinnedOrder(Data::Folder *folder);
	void savePinnedOrder(not_null<Data::Forum*> forum);
	void savePinnedOrder(not_null<Data::SavedMessages*> saved);
	void toggleHistoryArchived(
		not_null<History*> history,
		bool archived,
		Fn<void()> callback);

	void toggleHistoriesArchived(
		const std::vector<not_null<History*>> &histories,
		bool archived,
		Fn<void()> callback = nullptr);

	void requestMessageData(PeerData *peer, MsgId msgId, Fn<void()> done);
	QString exportDirectMessageLink(
		not_null<HistoryItem*> item,
		bool inRepliesContext,
		bool forceNonPublicLink = false,
		std::optional<TimeId> videoTimestamp = {});
	QString exportDirectStoryLink(not_null<Data::Story*> item);
	[[nodiscard]] QString directStoryLink(
		not_null<Data::Story*> story) const;

	enum class InitialDialogs {
		Waiting,
		Pinned,
		FirstPage,
	};
	[[nodiscard]] auto initialDialogs() const
	-> const rpl::variable<InitialDialogs> & {
		return _initialDialogs;
	}

	void requestContacts();
	void requestDialogs(Data::Folder *folder = nullptr);
	void requestPinnedDialogs(Data::Folder *folder = nullptr);
	void reloadPinnedDialogs(Data::Folder *folder = nullptr);
	void retryPinnedDialogsIfRefused();
	void requestMoreBlockedByDateDialogs();
	void requestMoreDialogsIfNeeded();
	rpl::producer<bool> dialogsLoadMayBlockByDate() const;
	rpl::producer<bool> dialogsLoadBlockedByDate() const;

	void requestWallPaper(
		const QString &slug,
		Fn<void(const Data::WallPaper &)> done,
		Fn<void()> fail);

	void requestFullPeer(not_null<PeerData*> peer);
	void reloadFullPeer(not_null<PeerData*> peer);
	void requestPeerSettings(not_null<PeerData*> peer);

	using UpdatedFileReferences = Data::UpdatedFileReferences;
	using FileReferencesHandler = FnMut<void(const UpdatedFileReferences&)>;
	void refreshFileReference(
		Data::FileOrigin origin,
		FileReferencesHandler &&handler);
	void refreshFileReference(
		Data::FileOrigin origin,
		not_null<Storage::DownloadMtprotoTask*> task,
		int requestId,
		const QByteArray &current);

	void requestChangelog(
		const QString &sinceVersion,
		Fn<void(const MTPUpdates &result)> callback);
	void requestDeepLinkInfo(
		const QString &path,
		Fn<void(TextWithEntities message, bool updateRequired)> callback);
	void requestTermsUpdate();
	void acceptTerms(bytes::const_span termsId);

	void checkChatInvite(
		const QString &hash,
		FnMut<void(const MTPChatInvite &)> done,
		Fn<void(const MTP::Error &)> fail);
	void checkFilterInvite(
		const QString &slug,
		FnMut<void(const MTPchatlists_ChatlistInvite &)> done,
		Fn<void(const MTP::Error &)> fail);

	void processFullPeer(
		not_null<PeerData*> peer,
		const MTPmessages_ChatFull &result);

	void migrateChat(
		not_null<ChatData*> chat,
		FnMut<void(not_null<ChannelData*>)> done,
		Fn<void(const QString &)> fail = nullptr);

	void markContentsRead(
		const base::flat_set<not_null<HistoryItem*>> &items);
	void markContentsRead(not_null<HistoryItem*> item);

	void deleteAllFromParticipant(
		not_null<ChannelData*> channel,
		not_null<PeerData*> from);
	void deleteAllReactionsFromParticipant(
		not_null<PeerData*> peer,
		not_null<PeerData*> participant,
		MsgId originMsgId,
		const Data::ReactionId &originReaction);
	void deleteParticipantReaction(
		not_null<PeerData*> peer,
		MsgId msgId,
		not_null<PeerData*> participant,
		const Data::ReactionId &reaction);
	void deleteSublistHistory(
		not_null<ChannelData*> parentChat,
		not_null<PeerData*> sublistPeer);

	void requestWebPageDelayed(not_null<WebPageData*> page);
	void clearWebPageRequest(not_null<WebPageData*> page);

	void scheduleStickerSetRequest(uint64 setId, uint64 access);
	void requestStickerSets();
	void clearRecentStickers(bool attached, Fn<void()> failed = nullptr);
	void saveStickerSets(
		const Data::StickersSetsOrder &localOrder,
		const Data::StickersSetsOrder &localRemoved,
		Data::StickersType type);
	void updateStickers();
	void updateSavedGifs();
	void updateMasks();
	void updateCustomEmoji();
	[[nodiscard]] rpl::producer<bool> featuredEmojiLoadingValue() const;
	void requestSpecialStickersForce(
		bool faved,
		bool recent,
		bool attached);
	void setGroupStickerSet(
		not_null<ChannelData*> megagroup,
		const StickerSetIdentifier &set);
	void setGroupEmojiSet(
		not_null<ChannelData*> megagroup,
		const StickerSetIdentifier &set);
	[[nodiscard]] std::vector<not_null<DocumentData*>> *stickersByEmoji(
		const QString &key);

	enum class JoinChannelMode {
		Chats,
		News,
	};
	void joinChannel(
		not_null<ChannelData*> channel,
		JoinChannelMode mode = JoinChannelMode::Chats,
		Fn<void()> done = nullptr);
	void leaveChannel(
		not_null<ChannelData*> channel,
		Fn<void()> done = nullptr,
		Fn<void(const MTP::Error &)> fail = nullptr);
	void moveChannelToNews(
		not_null<ChannelData*> channel,
		Fn<void()> done = nullptr);

	void requestNotifySettings(const MTPInputNotifyPeer &peer);
	void updateNotifySettingsDelayed(not_null<const Data::Thread*> thread);
	void updateNotifySettingsDelayed(not_null<const PeerData*> peer);
	void updateNotifySettingsDelayed(Data::DefaultNotify type);
	void saveDraftToCloudDelayed(not_null<Data::Thread*> thread);

	void clearHistory(not_null<PeerData*> peer, bool revoke);
	void deleteConversation(not_null<PeerData*> peer, bool revoke);

	bool isQuitPrevent();

	void resolveJumpToDate(
		Dialogs::Key chat,
		const QDate &date,
		Fn<void(not_null<PeerData*>, MsgId)> callback);
	void resolveJumpToTime(
		Dialogs::Key chat,
		TimeId when,
		Fn<void(not_null<PeerData*>, MsgId)> callback);

	using SliceType = Data::LoadDirection;
	void requestHistory(
		not_null<History*> history,
		MsgId messageId,
		SliceType slice,
		Fn<void(const MTPmessages_Messages&)> received = nullptr);
	void requestSharedMedia(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		Storage::SharedMediaType type,
		MsgId messageId,
		SliceType slice);
	void requestPinnedMessagesIfNeeded(
		not_null<PeerData*> peer,
		MsgId messageId,
		MsgId topicRootId = 0,
		PeerId monoforumPeerId = 0);
	mtpRequestId requestGlobalMedia(
		Storage::SharedMediaType type,
		const QString &query,
		int32 offsetRate,
		Data::MessagePosition offsetPosition,
		bool onlyForwardable,
		Fn<void(Api::GlobalMediaResult)> done);

	void readFeaturedSetDelayed(uint64 setId);

	rpl::producer<SendAction> sendActions() const {
		return _sendActions.events();
	}
	void sendAction(const SendAction &action);
	void finishForwarding(const SendAction &action, bool forward = true);
	FullMsgId forwardMessages(
		Data::ResolvedForwardDraft &&draft,
		SendAction action,
		FnMut<void()> &&successCallback = nullptr,
		Fn<void(const MessageIdsList&)> sentCallback = nullptr);
	void shareContact(
		const Data::SharedContact &contact,
		const SendAction &action,
		const TextWithTags &caption);
	void shareContact(
		const QString &phone,
		const QString &firstName,
		const QString &lastName,
		const SendAction &action,
		Fn<void(bool)> done = nullptr);
	void shareContact(
		not_null<UserData*> user,
		const SendAction &action,
		Fn<void(bool)> done = nullptr,
		const TextWithTags &caption = {});
	void applyAffectedMessages(
		not_null<PeerData*> peer,
		const MTPmessages_AffectedMessages &result);

	void sendVoiceMessage(
		QByteArray result,
		VoiceWaveform waveform,
		crl::time duration,
		bool video,
		Api::RoundVideoSource videoSource,
		rpl::producer<HistoryTranscription> transcription,
		const SendAction &action);
	void sendFiles(
		Ui::PreparedList &&list,
		SendMediaType type,
		std::shared_ptr<SendingAlbum> album,
		SendAction action);
	void sendFile(
		const QByteArray &fileContent,
		SendMediaType type,
		const SendAction &action);

	void editMedia(
		Ui::PreparedList &&list,
		SendMediaType type,
		TextWithTags &&caption,
		const SendAction &action);

	void sendUploadedPhoto(
		FullMsgId localId,
		Api::RemoteFileInfo info,
		Api::SendOptions options);
	void sendUploadedDocument(
		FullMsgId localId,
		Api::RemoteFileInfo file,
		Api::SendOptions options);

	void cancelLocalItem(not_null<HistoryItem*> item);

	void sendShortcutMessages(
		not_null<PeerData*> peer,
		BusinessShortcutId id);
	void sendRichMessage(
		not_null<HistoryItem*> item,
		const MTPInputRichMessage &richMessage,
		SendAction action,
		ReopenRefused reopenRefused = nullptr);
	void sendRichMessage(
		std::shared_ptr<const Iv::RichPage> page,
		const TextWithEntities &summary,
		const MTPInputRichMessage &richMessage,
		SendAction action);
	void sendMessage(
		MessageToSend &&message,
		std::optional<MsgId> localMessageId = std::nullopt,
		Fn<void(bool)> finished = nullptr,
		bool commandOnly = false);
	void sendBotStart(
		std::shared_ptr<Ui::Show> show,
		not_null<UserData*> bot,
		PeerData *chat = nullptr,
		const QString &startTokenForChat = QString(),
		Fn<void(bool)> finished = nullptr,
		bool commandOnly = false);
	void sendInlineResult(
		not_null<UserData*> bot,
		not_null<InlineBots::Result*> data,
		SendAction action,
		std::optional<MsgId> localMessageId,
		Fn<void(bool)> done = nullptr);
	void sendMessageFail(
		const MTP::Error &error,
		not_null<PeerData*> peer,
		uint64 randomId = 0,
		FullMsgId itemId = FullMsgId());
	void sendMessageFail(
		const QString &error,
		not_null<PeerData*> peer,
		uint64 randomId = 0,
		FullMsgId itemId = FullMsgId(),
		std::shared_ptr<Ui::Show> reportTo = nullptr,
		bool keepScheduled = false);

	void reloadContactSignupSilent();
	rpl::producer<bool> contactSignupSilent() const;
	std::optional<bool> contactSignupSilentCurrent() const;
	void saveContactSignupSilent(bool silent);

	[[nodiscard]] auto botCommonGroups(not_null<UserData*> bot) const
		-> std::optional<std::vector<not_null<PeerData*>>>;
	void requestBotCommonGroups(not_null<UserData*> bot, Fn<void()> done);

	void saveSelfBio(const QString &text);

	void registerStatsRequest(MTP::DcId dcId, mtpRequestId id);
	void unregisterStatsRequest(MTP::DcId dcId, mtpRequestId id);

	[[nodiscard]] Api::Authorizations &authorizations();
	[[nodiscard]] Api::AttachedStickers &attachedStickers();
	[[nodiscard]] Api::BlockedPeers &blockedPeers();
	[[nodiscard]] Api::CloudPassword &cloudPassword();
	[[nodiscard]] Api::SelfDestruct &selfDestruct();
	[[nodiscard]] Api::SensitiveContent &sensitiveContent();
	[[nodiscard]] Api::GlobalPrivacy &globalPrivacy();
	[[nodiscard]] Api::ReactionsNotifySettings &reactionsNotifySettings();
	[[nodiscard]] Api::UserPrivacy &userPrivacy();
	[[nodiscard]] Api::InviteLinks &inviteLinks();
	[[nodiscard]] Api::ChatLinks &chatLinks();
	[[nodiscard]] Api::ViewsManager &views();
	[[nodiscard]] Api::ReadMetrics &readMetrics();
	[[nodiscard]] Api::FeedEvents &feedEvents();
	[[nodiscard]] Api::NewsReadMark &newsReadMark();
	[[nodiscard]] Api::NewsInterests &newsInterests();
	[[nodiscard]] Api::NewsSettings &newsSettings();
	[[nodiscard]] Api::NewsVisit &newsVisit();
	[[nodiscard]] Api::ConfirmPhone &confirmPhone();
	[[nodiscard]] Api::PeerPhoto &peerPhoto();
	[[nodiscard]] Api::Stories &stories();
	[[nodiscard]] Api::Polls &polls();
	[[nodiscard]] Api::TodoLists &todoLists();
	[[nodiscard]] Api::RichTasks &richTasks();
	[[nodiscard]] Api::ChatParticipants &chatParticipants();
	[[nodiscard]] Api::Communities &communities();
	[[nodiscard]] Api::UnreadThings &unreadThings();
	[[nodiscard]] Api::Ringtones &ringtones();
	[[nodiscard]] Api::ComposeWithAi &composeWithAi();
	[[nodiscard]] Api::AiComposeStyles &aiComposeStyles();
	[[nodiscard]] Api::Transcribes &transcribes();
	[[nodiscard]] Api::Premium &premium();
	[[nodiscard]] Api::Usernames &usernames();
	[[nodiscard]] Api::Websites &websites();
	[[nodiscard]] Api::PeerColors &peerColors();
	[[nodiscard]] Api::ShareThemes &shareThemes();
	[[nodiscard]] Api::BotInfoLocalizations &botInfoLocalizations();
	[[nodiscard]] Api::AgentProviders &agentProviders();

	void updatePrivacyLastSeens();
	void refreshFavedStickers();

	static constexpr auto kJoinErrorDuration = 5 * crl::time(1000);

	static void ProcessRecentSelfForwards(
		not_null<Main::Session*> session,
		const MTPUpdates &updates,
		PeerId targetPeerId,
		PeerId fromPeerId);

private:
	struct MessageDataRequest {
		using Callbacks = std::vector<Fn<void()>>;

		mtpRequestId requestId = 0;
		Callbacks callbacks;
	};
	using MessageDataRequests = base::flat_map<MsgId, MessageDataRequest>;
	using SharedMediaType = Storage::SharedMediaType;

	struct StickersByEmoji {
		std::vector<not_null<DocumentData*>> list;
		uint64 hash = 0;
		crl::time received = 0;
	};

	struct DialogsLoadState {
		TimeId offsetDate = 0;
		MsgId offsetId = 0;
		PeerData *offsetPeer = nullptr;
		mtpRequestId requestId = 0;
		bool listReceived = false;

		mtpRequestId pinnedRequestId = 0;
		bool pinnedReceived = false;
	};

	void setupSupportMode();
	void refreshDialogsLoadBlocked();
	void updateDialogsOffset(
		Data::Folder *folder,
		const QVector<MTPDialog> &dialogs,
		const QVector<MTPMessage> &messages);
	void requestMoreDialogs(Data::Folder *folder);
	mtpRequestId sendPinnedDialogsRequest(
		Data::Folder *folder,
		Fn<void()> finish);
	DialogsLoadState *dialogsLoadState(Data::Folder *folder);
	void dialogsLoadFinish(Data::Folder *folder);

	void checkQuitPreventFinished();

	void saveDraftsToCloud();
	mtpRequestId savePreparedDraftToCloud(
		not_null<Data::Thread*> thread,
		const Data::Draft &draft,
		bool clearOnFail,
		Fn<void()> done = nullptr,
		Fn<void(const MTP::Error &)> fail = nullptr);

	void resolveMessageDatas();
	void finalizeMessageDataRequest(
		ChannelData *channel,
		mtpRequestId requestId);

	[[nodiscard]] QVector<MTPInputMessage> collectMessageIds(
		const MessageDataRequests &requests);
	[[nodiscard]] MessageDataRequests *messageDataRequests(
		ChannelData *channel,
		bool onlyExisting = false);

	void gotChatFull(
		not_null<PeerData*> peer,
		const MTPmessages_ChatFull &result);
	void gotUserFull(
		not_null<UserData*> user,
		const MTPusers_UserFull &result);
	void resolveWebPages();
	void gotWebPages(
		ChannelData *channel,
		const MTPmessages_Messages &result,
		mtpRequestId req);
	void gotStickerSet(uint64 setId, const MTPmessages_StickerSet &result);

	void requestStickers(TimeId now);
	void requestMasks(TimeId now);
	void requestCustomEmoji(TimeId now);
	void requestRecentStickers(
		std::optional<TimeId> now,
		bool attached);
	void requestFavedStickers(std::optional<TimeId> now);
	void requestFeaturedStickers(TimeId now);
	void requestFeaturedEmoji(TimeId now);
	void requestSavedGifs(TimeId now);
	void readFeaturedSets();

	void resolveJumpToHistoryTime(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId when,
		Fn<void(not_null<PeerData*>, MsgId)> callback);
	template <typename Callback>
	void requestMessageAfterTime(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId when,
		Callback &&callback);

	void sharedMediaDone(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		SharedMediaType type,
		Api::SearchResult &&parsed);

	void sendSharedContact(
		const QString &phone,
		const QString &firstName,
		const QString &lastName,
		UserId userId,
		const QString &vcard,
		const TextWithTags &caption,
		const SendAction &action,
		Fn<void(bool)> done);

	void deleteHistory(
		not_null<PeerData*> peer,
		bool justClear,
		bool revoke);
	void deleteHistory(
		not_null<PeerData*> peer,
		bool justClear,
		bool revoke,
		int retries);
	void applyAffectedMessages(
		const MTPmessages_AffectedMessages &result) const;

	void deleteAllFromParticipantSend(
		not_null<ChannelData*> channel,
		not_null<PeerData*> from);
	void deleteSublistHistorySend(
		not_null<ChannelData*> parentChat,
		not_null<PeerData*> sublistPeer);

	void uploadAlbumMedia(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId,
		const MTPInputMedia &media);
	void sendAlbumWithUploaded(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId,
		const MTPInputMedia &media);
	void sendAlbumWithCancelled(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId);
	void sendAlbumIfReady(not_null<SendingAlbum*> album);
	void sendMedia(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		Api::SendOptions options,
		Fn<void(bool)> done = nullptr);
	void sendMediaWithRandomId(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		Api::SendOptions options,
		uint64 randomId,
		Fn<void(bool)> done = nullptr);
	void sendMultiPaidMedia(
		not_null<HistoryItem*> item,
		not_null<SendingAlbum*> album,
		Fn<void(bool)> done = nullptr);

	void sendNotifySettingsUpdates();

	template <typename Request>
	void requestFileReference(
		Data::FileOrigin origin,
		FileReferencesHandler &&handler,
		Request &&data);

	void migrateDone(
		not_null<PeerData*> peer,
		not_null<ChannelData*> channel);
	void migrateFail(not_null<PeerData*> peer, const QString &error);

	void checkStatsSessions();

	const not_null<Main::Session*> _session;

	base::flat_map<QString, int> _modifyRequests;

	MessageDataRequests _messageDataRequests;
	base::flat_map<
		not_null<ChannelData*>,
		MessageDataRequests> _channelMessageDataRequests;
	SingleQueuedInvokation _messageDataResolveDelayed;

	using PeerRequests = base::flat_map<PeerData*, mtpRequestId>;
	PeerRequests _fullPeerRequests;
	base::flat_set<not_null<PeerData*>> _requestedPeerSettings;

	base::flat_map<not_null<History*>, mtpRequestId> _historyArchivedRequests;

	base::flat_map<not_null<WebPageData*>, mtpRequestId> _webPagesPending;
	base::Timer _webPagesTimer;

	struct StickerSetRequest {
		uint64 accessHash = 0;
		mtpRequestId id = 0;
	};
	base::flat_map<uint64, StickerSetRequest> _stickerSetRequests;

	base::flat_map<
		not_null<ChannelData*>,
		mtpRequestId> _channelAmInRequests;

	struct NotifySettingsKey {
		PeerId peerId = 0;
		MsgId topicRootId = 0;

		friend inline constexpr auto operator<=>(
			NotifySettingsKey,
			NotifySettingsKey) = default;
	};
	base::flat_map<NotifySettingsKey, mtpRequestId> _notifySettingRequests;

	struct DraftSaveState {
		mtpRequestId requestId = 0;
		bool changedWhileSaving = false;
	};
	base::flat_map<
		base::weak_ptr<Data::Thread>,
		DraftSaveState> _draftSaves;
	base::Timer _draftsSaveTimer;

	base::flat_set<mtpRequestId> _stickerSetDisenableRequests;
	base::flat_set<mtpRequestId> _maskSetDisenableRequests;
	base::flat_set<mtpRequestId> _customEmojiSetDisenableRequests;
	mtpRequestId _masksReorderRequestId = 0;
	mtpRequestId _customEmojiReorderRequestId = 0;
	mtpRequestId _stickersReorderRequestId = 0;
	mtpRequestId _stickersClearRecentRequestId = 0;
	mtpRequestId _stickersClearRecentAttachedRequestId = 0;

	mtpRequestId _stickersUpdateRequest = 0;
	mtpRequestId _masksUpdateRequest = 0;
	mtpRequestId _customEmojiUpdateRequest = 0;
	mtpRequestId _recentStickersUpdateRequest = 0;
	mtpRequestId _recentAttachedStickersUpdateRequest = 0;
	mtpRequestId _favedStickersUpdateRequest = 0;
	mtpRequestId _featuredStickersUpdateRequest = 0;
	rpl::variable<bool> _featuredEmojiLoading = false;
	mtpRequestId _savedGifsUpdateRequest = 0;

	base::Timer _featuredSetsReadTimer;
	base::flat_set<uint64> _featuredSetsRead;

	base::flat_map<QString, StickersByEmoji> _stickersByEmoji;

	mtpRequestId _contactsRequestId = 0;
	mtpRequestId _contactsStatusesRequestId = 0;

	struct SharedMediaRequest {
		not_null<PeerData*> peer;
		MsgId topicRootId = 0;
		PeerId monoforumPeerId = 0;
		SharedMediaType mediaType = {};
		MsgId aroundId = 0;
		SliceType sliceType = {};

		friend inline auto operator<=>(
			const SharedMediaRequest&,
			const SharedMediaRequest&) = default;
	};
	base::flat_set<SharedMediaRequest> _sharedMediaRequests;

	struct HistoryRequest {
		not_null<PeerData*> peer;
		MsgId aroundId = 0;
		SliceType sliceType = {};

		friend inline auto operator<=>(
			const HistoryRequest&,
			const HistoryRequest&) = default;
	};
	base::flat_map<
		HistoryRequest,
		std::vector<Fn<void(const MTPmessages_Messages&)>>> _historyRequests;

	struct GlobalMediaRequest {
		SharedMediaType mediaType = {};
		FullMsgId aroundId;
		SliceType sliceType = {};

		friend inline auto operator<=>(
			const GlobalMediaRequest&,
			const GlobalMediaRequest&) = default;
	};
	base::flat_set<GlobalMediaRequest> _globalMediaRequests;

	rpl::variable<InitialDialogs> _initialDialogs = InitialDialogs::Waiting;
	std::unique_ptr<DialogsLoadState> _dialogsLoadState;
	TimeId _dialogsLoadTill = 0;
	bool _pinnedDialogsRefused = false;
	rpl::variable<bool> _dialogsLoadMayBlockByDate = false;
	rpl::variable<bool> _dialogsLoadBlockedByDate = false;

	base::flat_map<
		not_null<Data::Folder*>,
		DialogsLoadState> _foldersLoadState;
	base::flat_set<Data::Folder*> _pinnedDialogsReloads;

	rpl::event_stream<SendAction> _sendActions;

	std::unique_ptr<TaskQueue> _fileLoader;
	base::flat_map<uint64, std::shared_ptr<SendingAlbum>> _sendingAlbums;

	base::flat_set<not_null<const Data::ForumTopic*>> _updateNotifyTopics;
	base::flat_set<not_null<const PeerData*>> _updateNotifyPeers;
	base::flat_set<Data::DefaultNotify> _updateNotifyDefaults;
	base::Timer _updateNotifyTimer;
	rpl::lifetime _updateNotifyQueueLifetime;

	std::map<
		Data::FileOrigin,
		std::vector<FileReferencesHandler>> _fileReferenceHandlers;

	mtpRequestId _deepLinkInfoRequestId = 0;

	crl::time _termsUpdateSendAt = 0;
	mtpRequestId _termsUpdateRequestId = 0;

	mtpRequestId _checkInviteRequestId = 0;
	mtpRequestId _checkFilterInviteRequestId = 0;

	struct MigrateCallbacks {
		FnMut<void(not_null<ChannelData*>)> done;
		Fn<void(const QString&)> fail;
	};
	base::flat_map<
		not_null<PeerData*>,
		std::vector<MigrateCallbacks>> _migrateCallbacks;

	struct {
		mtpRequestId requestId = 0;
		QString requestedText;
	} _bio;

	base::flat_map<MTP::DcId, base::flat_set<mtpRequestId>> _statsRequests;
	base::Timer _statsSessionKillTimer;

	const std::unique_ptr<Api::Authorizations> _authorizations;
	const std::unique_ptr<Api::AttachedStickers> _attachedStickers;
	const std::unique_ptr<Api::BlockedPeers> _blockedPeers;
	const std::unique_ptr<Api::CloudPassword> _cloudPassword;
	const std::unique_ptr<Api::SelfDestruct> _selfDestruct;
	const std::unique_ptr<Api::SensitiveContent> _sensitiveContent;
	const std::unique_ptr<Api::GlobalPrivacy> _globalPrivacy;
	const std::unique_ptr<Api::ReactionsNotifySettings> _reactionsNotifySettings;
	const std::unique_ptr<Api::UserPrivacy> _userPrivacy;
	const std::unique_ptr<Api::InviteLinks> _inviteLinks;
	const std::unique_ptr<Api::ChatLinks> _chatLinks;
	const std::unique_ptr<Api::ViewsManager> _views;
	const std::unique_ptr<Api::ReadMetrics> _readMetrics;
	const std::unique_ptr<Api::FeedEvents> _feedEvents;
	const std::unique_ptr<Api::NewsReadMark> _newsReadMark;
	const std::unique_ptr<Api::NewsInterests> _newsInterests;
	const std::unique_ptr<Api::NewsSettings> _newsSettings;
	const std::unique_ptr<Api::NewsVisit> _newsVisit;
	const std::unique_ptr<Api::ConfirmPhone> _confirmPhone;
	const std::unique_ptr<Api::PeerPhoto> _peerPhoto;
	const std::unique_ptr<Api::Stories> _stories;
	const std::unique_ptr<Api::Polls> _polls;
	const std::unique_ptr<Api::TodoLists> _todoLists;
	const std::unique_ptr<Api::RichTasks> _richTasks;
	const std::unique_ptr<Api::ChatParticipants> _chatParticipants;
	const std::unique_ptr<Api::Communities> _communities;
	const std::unique_ptr<Api::UnreadThings> _unreadThings;
	const std::unique_ptr<Api::Ringtones> _ringtones;
	const std::unique_ptr<Api::ComposeWithAi> _composeWithAi;
	const std::unique_ptr<Api::AiComposeStyles> _aiComposeStyles;
	const std::unique_ptr<Api::Transcribes> _transcribes;
	const std::unique_ptr<Api::Premium> _premium;
	const std::unique_ptr<Api::Usernames> _usernames;
	const std::unique_ptr<Api::Websites> _websites;
	const std::unique_ptr<Api::PeerColors> _peerColors;
	const std::unique_ptr<Api::ShareThemes> _shareThemes;
	const std::unique_ptr<Api::BotInfoLocalizations> _botInfoLocalizations;
	const std::unique_ptr<Api::AgentProviders> _agentProviders;

	mtpRequestId _wallPaperRequestId = 0;
	QString _wallPaperSlug;
	Fn<void(const Data::WallPaper &)> _wallPaperDone;
	Fn<void()> _wallPaperFail;

	mtpRequestId _contactSignupSilentRequestId = 0;
	std::optional<bool> _contactSignupSilent;
	rpl::event_stream<bool> _contactSignupSilentChanges;

	base::flat_map<
		not_null<UserData*>,
		std::vector<not_null<PeerData*>>> _botCommonGroups;
	base::flat_map<not_null<UserData*>, Fn<void()>> _botCommonGroupsRequests;

	base::flat_map<FullMsgId, QString> _unlikelyMessageLinks;
	base::flat_map<FullStoryId, QString> _unlikelyStoryLinks;

};

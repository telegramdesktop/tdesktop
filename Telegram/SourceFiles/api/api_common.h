/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_drafts.h"

class History;
class PhotoData;

namespace Data {
class Thread;
} // namespace Data

namespace Api {

inline constexpr auto kScheduledUntilOnlineTimestamp = TimeId(0x7FFFFFFE);

[[nodiscard]] MTPSuggestedPost SuggestToMTP(SuggestOptions suggest);

struct SendOptions {
	uint64 price = 0;
	PeerData *sendAs = nullptr;
	TimeId scheduled = 0;
	TimeId scheduleRepeatPeriod = 0;
	BusinessShortcutId shortcutId = 0;
	EffectId effectId = 0;
	QByteArray stakeSeedHash;
	int64 stakeNanoTon = 0;
	int starsApproved = 0;
	std::optional<bool> silent;
	bool handleSupportSwitch = false;
	bool invertCaption = false;
	bool hideViaBot = false;
	bool mediaSpoiler = false;
	bool welcomeTemplate = false;
	bool fromStickerSet = false;
	bool skipComposerCleanup = false;
	bool skipAiRewrite = false;
	bool groupEphemeralFileReply = false;
	std::optional<bool> groupEphemeralFileCommand;
	crl::time ttlSeconds = 0;
	SuggestOptions suggest;

	[[nodiscard]] bool sendSilent() const;

	friend inline bool operator==(
		const SendOptions &,
		const SendOptions &) = default;
};
[[nodiscard]] SendOptions DefaultSendWhenOnlineOptions();

enum class SendType {
	Normal,
	Scheduled,
	ScheduledToUser, // For "Send when online".
};

struct SendAction {
	explicit SendAction(
		not_null<Data::Thread*> thread,
		SendOptions options = SendOptions());

	[[nodiscard]] static SendAction FromOutsideChat(
		not_null<Data::Thread*> thread,
		SendOptions options = SendOptions());

	not_null<History*> history;
	SendOptions options;
	FullReplyTo replyTo;
	bool clearDraft = true;
	bool generateLocal = true;
	bool keepReply = false;
	bool fromOutsideChat = false;
	MsgId replaceMediaOf = 0;

	[[nodiscard]] MTPInputReplyTo mtpReplyTo() const;

	friend inline bool operator==(
		const SendAction &,
		const SendAction &) = default;
};

struct MessageToSend {
	explicit MessageToSend(SendAction action) : action(action) {
	}

	SendAction action;
	TextWithTags textWithTags;
	Data::WebPageDraft webPage;
};

struct RemoteFileInfo {
	MTPInputFile file;
	std::optional<MTPInputFile> thumb;
	std::optional<MTPInputPhoto> videoCover;
	std::vector<MTPInputDocument> attachedStickers;
	bool forceFile = false;

};

struct AlbumOrder;

struct VideoCoverEdit {
	PhotoData *photo = nullptr;
	bool cleared = false;
	Fn<void(Fn<void(PhotoData*)> done)> refresh;

	[[nodiscard]] explicit operator bool() const {
		return (photo != nullptr) || cleared;
	}
};

} // namespace Api

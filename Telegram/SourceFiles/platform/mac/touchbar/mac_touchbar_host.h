/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QSize>
#include <QtCore/QString>
#include <QtGui/QImage>

#include <cstdint>
#include <vector>

#include <rpl/producer.h>

#include "base/basic_types.h"

namespace TouchBar {

using PeerId = uint64_t;
using DocumentId = uint64_t;
using EnterAppLoop = Fn<void(Fn<void()>)>;

enum class FormatKind {
	Bold,
	Italic,
	Underline,
	StrikeOut,
	Blockquote,
	Monospace,
	Clear,
	Link,
};

enum class PlaybackState {
	Stopped,
	StoppedAtEnd,
	StoppedAtError,
	StoppedAtStart,
	Starting,
	Playing,
	Stopping,
	Pausing,
	Paused,
	PausedAtEnd,
	Resuming,
};

struct TrackSnapshot {
	PlaybackState state = PlaybackState::Stopped;
	int64_t positionMs = 0;
	int64_t lengthMs = 0;
	bool nextAvailable = false;
	bool previousAvailable = false;

	[[nodiscard]] bool isPlaying() const {
		return state == PlaybackState::Playing;
	}
	[[nodiscard]] bool isStoppedOrStopping() const {
		return state == PlaybackState::Stopped
			|| state == PlaybackState::StoppedAtEnd
			|| state == PlaybackState::StoppedAtError
			|| state == PlaybackState::StoppedAtStart
			|| state == PlaybackState::Stopping;
	}
};

enum class MediaDisplay {
	None,
	Photo,
	Video,
};

struct RootSnapshot {
	enum class Mode {
		Hidden,
		Main,
		Audio,
	};

	Mode mode = Mode::Hidden;
	bool hasSession = false;
	bool markdownDisabled = false;
	bool pickerAvailable = false;
	uint64_t generation = 0;
};

enum class PinnedKind {
	Peer,
	Archive,
	Saved,
	Replies,
};

struct PinnedItem {
	PeerId peerId = 0;
	QString name;
	QImage userpic;
	int unreadCount = -1;
	bool unreadMuted = false;
	bool online = false;
	bool isSelf = false;
	bool isReplies = false;
};

struct PinnedSnapshot {
	std::vector<PinnedItem> items;
	bool hasArchive = false;
	QImage archiveUserpic;
	PeerId selfPeerId = 0;
	uint64_t generation = 0;
};

enum class ScrubberKind {
	Title,
	Sticker,
	Emoji,
};

struct ScrubberItem {
	ScrubberKind kind = ScrubberKind::Title;
	QString title;
	DocumentId documentId = 0;
	int emojiIndex = -1;
	QSize stickerSize;
	bool animated = false;
	bool webm = false;
};

struct ScrubberSnapshot {
	std::vector<ScrubberItem> items;
	QString error;
	uint64_t revision = 0;
};

struct HostCommands {
	EnterAppLoop enterAppLoop;

	Fn<void(PeerId)> openPeer;
	Fn<void()> openArchive;
	Fn<void(const std::vector<PeerId> &)> reorderPinned;

	Fn<bool(DocumentId)> sendSticker;
	Fn<bool(int)> insertEmoji;
	Fn<void(DocumentId)> previewSticker;
	Fn<void()> refreshStickers;
	Fn<void()> refreshEmoji;
	Fn<rpl::producer<QImage>(DocumentId)> stickerThumbnail;
	Fn<rpl::producer<QImage>(DocumentId)> stickerFrames;
	Fn<void(DocumentId)> stopStickerFrames;

	Fn<void()> playerPlayPause;
	Fn<void()> playerNext;
	Fn<void()> playerPrevious;
	Fn<void()> playerStopAndClose;
	Fn<void(bool, double)> playerSeek;

	Fn<void(FormatKind)> applyFormat;
};

struct RootHost {
	rpl::producer<RootSnapshot> root;
	rpl::producer<TrackSnapshot> audioTrack;
	rpl::producer<PinnedSnapshot> pinned;
	rpl::producer<ScrubberSnapshot> stickers;
	rpl::producer<ScrubberSnapshot> emoji;
	HostCommands commands;
};

struct MediaCommands {
	EnterAppLoop enterAppLoop;
	Fn<void()> play;
	Fn<void()> pause;
	Fn<void(bool, int64_t)> seek;
	Fn<void()> rotate;
	Fn<void()> toFullscreen;
	Fn<void()> fromFullscreen;
	Fn<void()> toPictureInPicture;
};

} // namespace TouchBar

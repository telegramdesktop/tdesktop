/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_cloud_themes.h"
#include "data/data_file_origin.h"
#include "data/data_stories.h"

class DocumentData;
class PeerData;
class PhotoData;
class HistoryItem;

namespace Window {
class SessionController;
} // namespace Window

namespace Media::View {

using GalleryMedia = std::variant<
	not_null<PhotoData*>,
	not_null<DocumentData*>>;

struct BotPreviewGallery {
	not_null<PeerData*> bot;
	std::vector<GalleryMedia> media;
	Fn<void(GalleryMedia)> edit;
	Fn<void(GalleryMedia)> remove;
	Fn<void(not_null<DocumentData*>, crl::time)> setCover;
};

struct OpenRequest {
public:
	OpenRequest() {
	}

	OpenRequest(
		Window::SessionController *controller,
		not_null<PhotoData*> photo,
		HistoryItem *item,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		bool showDrawButton = false)
	: _controller(controller)
	, _photo(photo)
	, _item(item)
	, _topicRootId(topicRootId)
	, _monoforumPeerId(monoforumPeerId)
	, _showDrawButton(showDrawButton) {
	}
	OpenRequest(
		Window::SessionController *controller,
		not_null<PhotoData*> photo,
		not_null<PeerData*> peer)
	: _controller(controller)
	, _photo(photo)
	, _peer(peer) {
	}
	OpenRequest(
		Window::SessionController *controller,
		BotPreviewGallery gallery,
		int index,
		Data::FileOrigin origin);

	OpenRequest(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		HistoryItem *item,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		bool continueStreaming = false,
		std::optional<crl::time> startTime = std::nullopt,
		bool showDrawButton = false,
		bool seekToStartTime = false)
	: _controller(controller)
	, _document(document)
	, _item(item)
	, _topicRootId(topicRootId)
	, _monoforumPeerId(monoforumPeerId)
	, _continueStreaming(continueStreaming)
	, _startTime(startTime)
	, _showDrawButton(showDrawButton)
	, _seekToStartTime(seekToStartTime) {
	}
	OpenRequest(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		const Data::CloudTheme &cloudTheme)
	: _controller(controller)
	, _document(document)
	, _cloudTheme(cloudTheme) {
	}

	OpenRequest(
		Window::SessionController *controller,
		not_null<Data::Story*> story,
		Data::StoriesContext context)
	: _controller(controller)
	, _story(story)
	, _storiesContext(context) {
	}

	OpenRequest(
		Window::SessionController *controller,
		std::shared_ptr<Data::GroupCall> call,
		QString linkSlug,
		MsgId joinMessageId)
	: _controller(controller)
	, _call(std::move(call))
	, _callLinkSlug(std::move(linkSlug))
	, _callJoinMessageId(joinMessageId) {
	}

	[[nodiscard]] PeerData *peer() const {
		return _peer;
	}

	[[nodiscard]] PhotoData *photo() const {
		return _photo;
	}

	[[nodiscard]] HistoryItem *item() const {
		return _item;
	}

	[[nodiscard]] MsgId topicRootId() const {
		return _topicRootId;
	}
	[[nodiscard]] PeerId monoforumPeerId() const {
		return _monoforumPeerId;
	}

	[[nodiscard]] DocumentData *document() const {
		return _document;
	}

	[[nodiscard]] Data::Story *story() const {
		return _story;
	}
	[[nodiscard]] Data::StoriesContext storiesContext() const {
		return _storiesContext;
	}

	[[nodiscard]] const std::shared_ptr<Data::GroupCall> &call() const {
		return _call;
	}
	[[nodiscard]] const QString &callLinkSlug() const {
		return _callLinkSlug;
	}
	[[nodiscard]] MsgId callJoinMessageId() const {
		return _callJoinMessageId;
	}

	[[nodiscard]] std::optional<Data::CloudTheme> cloudTheme() const {
		return _cloudTheme;
	}

	[[nodiscard]] Window::SessionController *controller() const {
		return _controller;
	}

	[[nodiscard]] bool continueStreaming() const {
		return _continueStreaming;
	}

	[[nodiscard]] std::optional<crl::time> startTime() const {
		return _startTime;
	}

	[[nodiscard]] bool showDrawButton() const {
		return _showDrawButton;
	}
	[[nodiscard]] bool seekToStartTime() const {
		return _seekToStartTime;
	}
	[[nodiscard]] const Data::FileOrigin &fileOrigin() const {
		return _fileOrigin;
	}
	[[nodiscard]] const auto &gallery() const {
		return _gallery;
	}
	[[nodiscard]] int galleryIndex() const {
		return _galleryIndex;
	}

private:
	Window::SessionController *_controller = nullptr;
	DocumentData *_document = nullptr;
	PhotoData *_photo = nullptr;
	Data::Story *_story = nullptr;
	Data::StoriesContext _storiesContext;
	PeerData *_peer = nullptr;
	HistoryItem *_item = nullptr;
	MsgId _topicRootId = 0;
	PeerId _monoforumPeerId = 0;
	std::optional<Data::CloudTheme> _cloudTheme = std::nullopt;
	bool _continueStreaming = false;
	std::optional<crl::time> _startTime = std::nullopt;
	bool _showDrawButton = false;
	bool _seekToStartTime = false;
	Data::FileOrigin _fileOrigin;
	std::shared_ptr<const BotPreviewGallery> _gallery;
	int _galleryIndex = 0;

	std::shared_ptr<Data::GroupCall> _call;
	QString _callLinkSlug;
	MsgId _callJoinMessageId = 0;

};

struct ShownMedia {
	uint64 sessionUniqueId = 0;
	FullMsgId itemId;
	PhotoId photoId = 0;
	DocumentId documentId = 0;

	friend inline bool operator==(ShownMedia, ShownMedia) = default;
};

struct ShownMediaState {
	ShownMedia window;
	ShownMedia pip;

	friend inline bool operator==(ShownMediaState, ShownMediaState) = default;
};

[[nodiscard]] TimeId ExtractVideoTimestamp(not_null<HistoryItem*> item);

[[nodiscard]] TextWithEntities StripQuoteEntities(TextWithEntities text);

} // namespace Media::View

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {
class PhotoMedia;
} // namespace Data

namespace HistoryView {

struct ItemPreviewImage {
	struct LoadingPhoto {
		std::shared_ptr<Data::PhotoMedia> media;
		QImage ready;
		Fn<void()> repaint;
	};

	QImage data;
	uint64 cacheKey = 0;
	std::shared_ptr<LoadingPhoto> loading = nullptr;

	[[nodiscard]] bool hasSpoiler() const {
		return (cacheKey & 1);
	}
	[[nodiscard]] bool isEllipse() const {
		return (cacheKey & 2);
	}

	explicit operator bool() const {
		return !data.isNull();
	}
};

struct ItemPreview {
	enum class Icon {
		None,
		ForwardedMessage,
		ReplyToStory,
	};
	TextWithEntities text;
	std::vector<ItemPreviewImage> images;
	int arrowInTextPosition = -1;
	int imagesInTextPosition = 0;
	std::any loadingContext;
	Icon icon = Icon::None;
};

struct ToPreviewOptions {
	const std::vector<ItemPreviewImage> *existing = nullptr;
	QStringView searchLowerText;
	bool hideSender = false;
	bool hideCaption = false;
	bool ignoreMessageText = false;
	bool generateImages = true;
	bool ignoreGroup = false;
	bool ignoreTopic = true;
	bool spoilerLoginCode = false;
	bool translated = false;
};

} // namespace HistoryView

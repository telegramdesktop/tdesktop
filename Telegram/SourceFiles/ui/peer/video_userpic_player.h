/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Media::Streaming {
class Instance;
struct Update;
struct Information;
enum class Error;
} // namespace Media::Streaming

class PhotoData;
class PeerData;

namespace Ui {

class VideoUserpicPlayer final {
public:
	explicit VideoUserpicPlayer(Fn<void()> repaint);
	~VideoUserpicPlayer();

	void setup(not_null<PeerData*> peer, not_null<PhotoData*> photo);
	void clear();

	[[nodiscard]] QImage frame(
		QSize size,
		not_null<PeerData*> peer,
		bool paused);
	[[nodiscard]] bool ready() const;

private:
	bool createStreaming(
		not_null<PeerData*> peer,
		not_null<PhotoData*> photo);
	void checkStarted();
	void handleUpdate(::Media::Streaming::Update &&update);
	void handleError(::Media::Streaming::Error &&error);
	void streamingReady(::Media::Streaming::Information &&info);
	[[nodiscard]] bool cyclePlayed(crl::time position);

	Fn<void()> _repaint;
	std::unique_ptr<::Media::Streaming::Instance> _streamed;
	PhotoData *_streamedPhoto = nullptr;
	QImage _ellipseMask;
	QImage _monoforumMask;
	PeerData *_peer = nullptr;
	crl::time _cycleStart = 0;
	crl::time _lastPosition = 0;

};

} // namespace Ui

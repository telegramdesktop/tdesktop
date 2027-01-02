/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_peer_id.h"

class DocumentData;

namespace Media {

[[nodiscard]] bool AllowSystemMediaControls(
	const DocumentData *document,
	PeerId context);

class SystemMediaControlsVideoDelegate {
public:
	virtual void smtcPlay() = 0;
	virtual void smtcPause() = 0;
	virtual void smtcPlayPause() = 0;
	virtual void smtcStop() = 0;
	virtual void smtcNext() = 0;
	virtual void smtcPrevious() = 0;
	virtual void smtcSeek(crl::time position) = 0;
	virtual void smtcSetVolume(float64 volume) = 0;
	virtual void smtcSetSpeed(float64 speed) = 0;

protected:
	~SystemMediaControlsVideoDelegate() = default;
};

class SystemMediaControlsVideoSink {
public:
	struct VideoState {
		QString title;
		QString artist;
		crl::time position = 0;
		crl::time duration = 0;
		float64 speed = 1.;
		bool playing = false;
		bool nextAvailable = false;
		bool previousAvailable = false;
		bool seekable = false;
		bool speedControllable = false;
	};

	virtual void videoStart(
		not_null<SystemMediaControlsVideoDelegate*> delegate,
		VideoState state) = 0;
	virtual void videoUpdate(
		not_null<SystemMediaControlsVideoDelegate*> delegate,
		VideoState state) = 0;
	virtual void videoSeeked(
		not_null<SystemMediaControlsVideoDelegate*> delegate) = 0;
	virtual void videoSetThumbnail(
		not_null<SystemMediaControlsVideoDelegate*> delegate,
		const QImage &thumbnail) = 0;
	virtual void videoFinish(
		not_null<SystemMediaControlsVideoDelegate*> delegate) = 0;

protected:
	~SystemMediaControlsVideoSink() = default;
};

} // namespace Media

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "media/clip/media_clip_reader.h"
#include "ui/dynamic_image.h"

namespace Media::Streaming {

using RoundFrameShaper = Fn<QImage(const QImage &frame, crl::time ms)>;

class RoundPreview final : public Ui::DynamicImage {
public:
	RoundPreview(const QByteArray &bytes, int size, RoundFrameShaper shaper);

	std::shared_ptr<DynamicImage> clone() override;

	QImage image(int size) override;
	void subscribeToUpdates(Fn<void()> callback) override;

private:
	void clipCallback(Clip::Notification notification);
	[[nodiscard]] Clip::FrameRequest request() const;

	const QByteArray _bytes;
	const RoundFrameShaper _shaper;
	Clip::ReaderPointer _reader;
	Fn<void()> _repaint;
	int _size = 0;

};

} // namespace Media::Streaming

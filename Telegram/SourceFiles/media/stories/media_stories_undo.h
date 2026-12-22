/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
struct StoryAlbumUpdate;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Media::Stories {

void ToggleInProfileWithUndo(
	not_null<Main::Session*> session,
	std::vector<FullStoryId> ids,
	bool inProfile,
	QWidget *source = nullptr);

void OfferAlbumUndo(
	std::shared_ptr<ChatHelpers::Show> show,
	const Data::StoryAlbumUpdate &changes);

} // namespace Media::Stories

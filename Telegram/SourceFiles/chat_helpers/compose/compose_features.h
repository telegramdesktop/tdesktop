/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace ChatHelpers {

struct ComposeFeatures {
	bool likes : 1 = false;
	bool sendAs : 1 = true;
	bool ttlInfo : 1 = true;
	bool attachments : 1 = true;
	bool botCommandSend : 1 = true;
	bool silentBroadcastToggle : 1 = true;
	bool attachBotsMenu : 1 = true;
	bool inlineBots : 1 = true;
	bool megagroupSet : 1 = true;
	bool collectibleStatus : 1 = false;
	bool stickersSettings : 1 = true;
	bool openStickerSets : 1 = true;
	bool photoButton : 1 = false;
	bool reactionButton : 1 = false;
	bool audioButton : 1 = false;
	bool linkButton : 1 = false;
	bool locationButton : 1 = false;
	bool weatherButton : 1 = false;
	bool autocompleteHashtags : 1 = true;
	bool autocompleteMentions : 1 = true;
	bool autocompleteCommands : 1 = true;
	bool suggestStickersByEmoji : 1 = true;
	bool commonTabbedPanel : 1 = true;
	bool webpagePreview : 1 = true;
	bool recordMediaMessage : 1 = true;
	bool editMessageStars : 1 = false;
	bool emojiOnlyPanel : 1 = false;
	bool allCustomEmojiPremium : 1 = false;
	bool videoStream : 1 = false;
	bool richEditor : 1 = true;
};

} // namespace ChatHelpers

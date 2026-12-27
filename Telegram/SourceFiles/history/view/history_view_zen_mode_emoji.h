/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui::Text {
struct MarkedContext;
} // namespace Ui::Text

namespace HistoryView {

// Hidden emoji keep their characters, so text offsets and copying still work.
[[nodiscard]] Ui::Text::MarkedContext HiddenEmojiContext(
	Ui::Text::MarkedContext context);
[[nodiscard]] TextWithEntities HideEmoji(TextWithEntities text);
[[nodiscard]] TextWithEntities HideEmojiInPreview(TextWithEntities text);

} // namespace HistoryView

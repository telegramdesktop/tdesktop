/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/history_view_message.h"
#include "ui/text/text_custom_emoji.h"

namespace HistoryView {

inline constexpr auto kFromNameMaxWidth = (1 << 16) - 1;

struct BadgePillGeometry {
	int textWidth = 0;
	int width = 0;
	int height = 0;
};

struct Message::FromNameStatus {
	EmojiStatusId id;
	std::unique_ptr<Ui::Text::CustomEmoji> custom;
	ClickHandlerPtr link;
	int skip = 0;
};

struct Message::NameLineLayout {
	PeerData *from = nullptr;
	const Ui::Text::String *nameText = nullptr;
	int verificationSkip = 0;
	int tagTextWidth = 0;
	QRect name;
	QRect status;
	QRect guestChat;
	QRect tag;
	QRect boosts;
	QRect time;
};

[[nodiscard]] bool IsPrivateBotChat(not_null<PeerData*> peer);

[[nodiscard]] DocumentId FromNameVerificationId(PeerData *from);
[[nodiscard]] int FromNameVerificationSkip(
	DocumentId iconId,
	int availableWidth = kFromNameMaxWidth);

[[nodiscard]] BadgePillGeometry ComputeBadgePillGeometry(
	not_null<const RightBadge*> badge,
	int textMaxWidth = kFromNameMaxWidth);
void PaintBadgePill(
	QPainter &p,
	not_null<const RightBadge*> badge,
	QRect rect,
	int textWidth,
	QColor color,
	float64 bgOpacity,
	int outerWidth,
	crl::time now);

} // namespace HistoryView

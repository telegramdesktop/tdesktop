/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Settings {

enum class PackPlaceholder { Created, Archived, Search, TrendingEmoji };

[[nodiscard]] Ui::VerticalLayout *AddPackRowsViewport(
	not_null<Ui::VerticalLayout*> container);

[[nodiscard]] Fn<void()> ShowStickerPackSkeleton(
	not_null<Ui::VerticalLayout*> rows,
	PackPlaceholder shape);

} // namespace Settings

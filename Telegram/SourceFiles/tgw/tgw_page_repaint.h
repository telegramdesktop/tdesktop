/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/src/display_list.h"

namespace Tgw {

struct PageRecord;

struct PagePatch {
	enum class Run : uchar {
		Paint,
		Skip,
		Hide,
	};

	std::vector<QRect> spans;
	std::vector<Run> runs;
	const PageRecord *record = nullptr;

	[[nodiscard]] bool skips(std::size_t index) const;
	[[nodiscard]] bool hides(std::size_t index) const;
	[[nodiscard]] bool drawn(std::size_t index) const;
};

[[nodiscard]] std::optional<PagePatch> PlanPagePatch(
	const PageRecord &before,
	const PageRecord &after,
	const std::vector<twlite::Rect> &damage,
	crl::time started);

} // namespace Tgw

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "iv/iv_instance.h"

namespace Api {
enum class FeedEventKind : uchar;
} // namespace Api

namespace HistoryView {

class ListWidget;

[[nodiscard]] Fn<void()> VisitLinkOpenedCallback(
	const QVariant &context,
	Api::FeedEventKind kind);
[[nodiscard]] Iv::Instance::ShownCallback VisitIvShownCallback(
	const QVariant &context);
void ReportVisitPostLinkCopy(
	not_null<ListWidget*> list,
	FullMsgId itemId);

} // namespace HistoryView

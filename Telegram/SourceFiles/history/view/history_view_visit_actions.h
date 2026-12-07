/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "iv/iv_instance.h"

class DocumentData;
class HistoryItem;
class PhotoData;

namespace Api {
enum class FeedEventKind : uchar;
struct ReadMetricTag;
} // namespace Api

namespace HistoryView {

class ListWidget;

[[nodiscard]] Fn<void()> VisitLinkOpenedCallback(
	const QVariant &context,
	Api::FeedEventKind kind);
[[nodiscard]] ClickHandlerPtr VisitForwardHeaderLink(ClickHandlerPtr open);
[[nodiscard]] Iv::Instance::ShownCallback VisitIvShownCallback(
	const QVariant &context);
void ReportVisitPostLinkCopy(
	not_null<ListWidget*> list,
	FullMsgId itemId);
void OpenVisitPhoto(
	not_null<HistoryItem*> item,
	const Api::ReadMetricTag &tag,
	not_null<PhotoData*> photo,
	FnMut<void()> open);
void OpenVisitDocument(
	not_null<HistoryItem*> item,
	const Api::ReadMetricTag &tag,
	not_null<DocumentData*> document,
	FnMut<void(Fn<void()> opened)> open);

} // namespace HistoryView

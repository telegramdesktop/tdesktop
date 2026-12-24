/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;
struct SendPaymentDetails;

namespace Api {
struct SendOptions;
} // namespace Api

namespace HistoryView {

[[nodiscard]] Fn<void()> WithPaidSendUndo(
	not_null<PeerData*> peer,
	const Api::SendOptions &options,
	SendPaymentDetails details,
	Fn<void()> send);

} // namespace HistoryView

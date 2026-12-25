/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <optional>

namespace Api {
struct SendAction;
} // namespace Api

namespace Data {
struct Draft;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Iv::Editor {

class State;
class Widget;

[[nodiscard]] std::optional<::Data::Draft> PrepareRichDraft(
	not_null<Main::Session*> session,
	::Data::Draft draft,
	const State &state,
	Widget *editor);

[[nodiscard]] std::optional<::Data::Draft> SavedDraft(
	const Api::SendAction &action);
void SendFromEditor(
	Api::SendAction action,
	const std::optional<::Data::Draft> &submitted,
	bool windowOpen,
	Fn<void(const Api::SendAction&)> send);
void ShowWaitingDraft(const Api::SendAction &action);

} // namespace Iv::Editor

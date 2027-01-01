/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Dialogs {
class Key;
} // namespace Dialogs

namespace Window {
class SectionMemento;
class SessionController;
} // namespace Window

namespace Api {
enum class SearchFilter;
} // namespace Api

namespace Ui {
class RpWidget;
} // namespace Ui

class History;

namespace HistoryView {

[[nodiscard]] std::shared_ptr<Window::SectionMemento> MakeSecretSearch(
	not_null<History*> history,
	const QString &query);

void SetupSearchResultMenuShortcut(
	not_null<Ui::RpWidget*> field,
	not_null<Window::SessionController*> window,
	rpl::producer<bool> focused,
	rpl::producer<> queryChanges);

class ComposeSearch final {
public:
	ComposeSearch(
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> window,
		not_null<History*> history,
		PeerData *from = nullptr,
		const QString &query = QString());
	~ComposeSearch();

	void hideAnimated();
	void setInnerFocus();
	void setQuery(const QString &query, PeerData *from = nullptr);

	void setTopMsgId(MsgId topMsgId);
	void setSearchFilter(Api::SearchFilter filter);
	void setCalendarChat(const Dialogs::Key &chat);
	void setCalendarJumpHandler(Fn<void(FullMsgId, Fn<void()>)> jump);

	struct Activation {
		not_null<HistoryItem*> item;
		QString query;
	};
	[[nodiscard]] rpl::producer<Activation> activations() const;
	[[nodiscard]] rpl::producer<> destroyRequests() const;

	[[nodiscard]] rpl::lifetime &lifetime();

private:
	class Inner;
	const std::unique_ptr<Inner> _inner;

};

} // namespace HistoryView

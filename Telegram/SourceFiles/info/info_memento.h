/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"
#include "dialogs/dialogs_key.h"
#include "info/info_wrap_widget.h"
#include "ui/rp_widget.h"
#include "window/section_memento.h"

namespace Api {
struct WhoReadList;
} // namespace Api

namespace Storage {
enum class SharedMediaType : signed char;
} // namespace Storage

namespace Data {
class ForumTopic;
class SavedMessages;
class SavedSublist;
class Thread;
struct ReactionId;
} // namespace Data

namespace Ui {
class ScrollArea;
struct ScrollToRequest;
} // namespace Ui

namespace Info {
namespace Settings {
struct Tag;
} // namespace Settings

namespace Downloads {
struct Tag;
} // namespace Downloads

class ContentMemento;
class Memento;
class WrapWidget;

struct MementoThreadLifetime {
	Memento *memento = nullptr;
	Fn<void(not_null<Data::Thread*>)> removeFromWrap;
	rpl::lifetime lifetime;
};

class Memento final : public Window::SectionMemento {
public:
	explicit Memento(not_null<PeerData*> peer);
	Memento(not_null<PeerData*> peer, Section section);
	explicit Memento(not_null<Data::ForumTopic*> topic);
	Memento(not_null<Data::ForumTopic*> topic, Section section);
	explicit Memento(not_null<Data::SavedSublist*> sublist);
	Memento(not_null<Data::SavedSublist*> sublist, Section section);
	explicit Memento(not_null<Data::SavedMessages*> savedMessages);
	Memento(Settings::Tag settings, Section section);
	Memento(not_null<PollData*> poll, FullMsgId contextId);
	Memento(
		std::shared_ptr<Api::WhoReadList> whoReadIds,
		FullMsgId contextId,
		Data::ReactionId selected);
	explicit Memento(
		std::vector<std::shared_ptr<ContentMemento>> stack,
		std::vector<std::unique_ptr<MementoThreadLifetime>> threadLifetimes
			= {});

	object_ptr<Window::SectionWidget> createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) override;

	object_ptr<Ui::LayerWidget> createLayer(
		not_null<Window::SessionController*> controller,
		const QRect &geometry) override;
	[[nodiscard]] bool opensLayer(const QRect &geometry) const;
	[[nodiscard]] bool hasDyingContent() const;

	rpl::producer<> removeRequests() const override {
		return _removeRequests.events();
	}

	int stackSize() const {
		return int(_stack.size());
	}
	std::vector<std::shared_ptr<ContentMemento>> takeStack();

	not_null<ContentMemento*> content() {
		Expects(!_stack.empty());

		return _stack.back().get();
	}

	static std::shared_ptr<Memento> Default(not_null<PeerData*> peer);
	static std::shared_ptr<Memento> ProfileWithMediaTab(
		not_null<PeerData*> peer,
		Storage::SharedMediaType mediaTab);
	[[nodiscard]] static std::unique_ptr<MementoThreadLifetime> WatchThread(
		not_null<Data::Thread*> thread,
		rpl::producer<> destroyed,
		Fn<void(not_null<Data::Thread*>)> removeFromWrap = nullptr);

	~Memento();

private:
	static Section DefaultSection(not_null<PeerData*> peer);

	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		not_null<PeerData*> peer,
		Section section);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		not_null<Data::ForumTopic*> topic,
		Section section);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		not_null<Data::SavedSublist*> sublist,
		Section section);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		not_null<Data::SavedMessages*> savedMessages);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		Settings::Tag settings,
		Section section);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		not_null<PollData*> poll,
		FullMsgId contextId);
	static std::vector<std::shared_ptr<ContentMemento>> DefaultStack(
		std::shared_ptr<Api::WhoReadList> whoReadIds,
		FullMsgId contextId,
		Data::ReactionId selected);

	static std::shared_ptr<ContentMemento> DefaultContent(
		not_null<PeerData*> peer,
		Section section);
	static std::shared_ptr<ContentMemento> DefaultContent(
		not_null<Data::ForumTopic*> topic,
		Section section);
	static std::shared_ptr<ContentMemento> DefaultContent(
		not_null<Data::SavedSublist*> sublist,
		Section section);

	void removeThread(not_null<Data::Thread*> thread);
	[[nodiscard]] History *removeDyingContent();

	std::vector<std::shared_ptr<ContentMemento>> _stack;
	std::vector<std::unique_ptr<MementoThreadLifetime>> _threadLifetimes;
	std::vector<base::weak_ptr<Data::Thread>> _prunedThreads;
	rpl::event_stream<> _removeRequests;
	rpl::lifetime _lifetime;

};

class MoveMemento final : public Window::SectionMemento {
public:
	MoveMemento(object_ptr<WrapWidget> content);

	object_ptr<Window::SectionWidget> createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) override;

	object_ptr<Ui::LayerWidget> createLayer(
		not_null<Window::SessionController*> controller,
		const QRect &geometry) override;

	object_ptr<WrapWidget> takeContent(
		QWidget *parent,
		Wrap wrap);

private:
	object_ptr<WrapWidget> _content;

};

} // namespace Info

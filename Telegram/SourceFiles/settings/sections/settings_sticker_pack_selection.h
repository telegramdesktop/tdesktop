/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_set.h"
#include "ui/rp_widget.h"

namespace Data {
enum class StickersType : uchar;
} // namespace Data

namespace Info {
struct SelectedItems;
enum class SelectionAction;
} // namespace Info

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

class StickerPackSelection final {
public:
	enum class RowState : uchar {
		Normal,
		Unchecked,
		Checked,
	};

	StickerPackSelection(
		not_null<Ui::RpWidget*> owner,
		not_null<Window::SessionController*> controller,
		Data::StickersType type);

	[[nodiscard]] bool active() const;
	[[nodiscard]] auto activeValue() const -> rpl::producer<bool>;
	[[nodiscard]] rpl::producer<RowState> rowStateValue(uint64 id) const;

	void toggle(uint64 id);
	[[nodiscard]] auto selectedItemsValue() const
		-> rpl::producer<Info::SelectedItems>;
	void selectionAction(Info::SelectionAction action);

private:
	void clear();
	void share();
	void confirmChange(bool archive);

	const not_null<Ui::RpWidget*> _owner;
	const not_null<Window::SessionController*> _controller;
	const Data::StickersType _type;
	rpl::variable<base::flat_set<uint64>> _selected;
	rpl::variable<bool> _sending;

};

} // namespace Settings

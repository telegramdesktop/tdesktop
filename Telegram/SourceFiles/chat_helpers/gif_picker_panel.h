/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"

class DocumentData;
class PeerData;

namespace Ui {
class RpWidget;
} // namespace Ui

namespace ChatHelpers {

class Show;
class TabbedPanel;

[[nodiscard]] base::unique_qptr<TabbedPanel> ShowGifPickerPanel(
	not_null<QWidget*> parent,
	not_null<Ui::RpWidget*> button,
	std::shared_ptr<Show> show,
	not_null<PeerData*> peer,
	Fn<void(not_null<DocumentData*>)> chosen);

} // namespace ChatHelpers

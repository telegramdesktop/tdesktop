/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_editing.h"
#include "base/unique_qptr.h"
#include "history/view/controls/history_view_video_cover_uploader.h"

namespace ChatHelpers {
class Show;
class TabbedPanel;
} // namespace ChatHelpers

namespace SendMenu {
struct Details;
struct Action;
} // namespace SendMenu

namespace Ui::Menu {
class Menu;
} // namespace Ui::Menu

namespace Ui {
class RpWidget;
class PopupMenu;
class DropdownMenu;
} // namespace Ui

class Image;
class HistoryItem;
class QPainter;

namespace HistoryView {

class Element;

class MediaEditManager final {
public:
	MediaEditManager();
	void setViewLookup(Fn<Element*(const HistoryItem*)> lookup);

	void start(
		not_null<HistoryItem*> item,
		std::optional<bool> spoilered = {},
		std::optional<bool> invertCaption = {});
	void apply(
		SendMenu::Action action,
		std::shared_ptr<ChatHelpers::Show> show = nullptr);
	void cancel();

	void showMenu(
		not_null<Ui::RpWidget*> parent,
		bool hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show = nullptr);

	void setupReplaceHover(
		not_null<Ui::RpWidget*> button,
		not_null<QWidget*> panelsParent,
		Fn<bool()> hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show);

	[[nodiscard]] Image *mediaPreview();
	static void PaintPreviewHover(
		QPainter &p,
		QRect rect,
		float64 opacity);
	void paintCoverUpload(QPainter &p, QRect to);

	[[nodiscard]] Api::MediaEdit mediaEdit();
	[[nodiscard]] bool hasReplacementGif() const;
	[[nodiscard]] bool spoilered() const;
	[[nodiscard]] bool invertCaption() const;
	[[nodiscard]] bool videoCoverUploading() const;

	[[nodiscard]] SendMenu::Details sendMenuDetails(
		bool hasCaptionText) const;

	[[nodiscard]] rpl::producer<> updateRequests() const;

	[[nodiscard]] explicit operator bool() const {
		return _item != nullptr;
	}

	[[nodiscard]] static bool CanBeSpoilered(not_null<HistoryItem*> item);
	[[nodiscard]] static bool CanEditVideoCover(not_null<HistoryItem*> item);

private:
	void fillMenu(
		not_null<Ui::Menu::Menu*> menu,
		bool hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show);
	void chooseGif(std::shared_ptr<ChatHelpers::Show> show);
	[[nodiscard]] Api::VideoCoverEdit videoCover();
	void editVideoCover(std::shared_ptr<ChatHelpers::Show> show);
	void removeVideoCover();
	void resetCover();

	base::unique_qptr<Ui::PopupMenu> _menu;
	base::unique_qptr<Ui::DropdownMenu> _hoverMenu;
	base::unique_qptr<ChatHelpers::TabbedPanel> _gifPanel;
	QPointer<Ui::RpWidget> _replaceButton;
	QPointer<QWidget> _panelsParent;
	rpl::lifetime _hoverLifetime;
	std::shared_ptr<Api::AlbumOrder> _albumOrder;
	Fn<Element*(const HistoryItem*)> _lookupView;
	HistoryItem *_item = nullptr;
	DocumentData *_replacementGif = nullptr;
	bool _spoilered = false;
	bool _invertCaption = false;
	bool _coverCleared = false;

	VideoCoverUploader _coverUploader;
	rpl::lifetime _previewLifetime;

	rpl::event_stream<> _updateRequests;

	rpl::lifetime _lifetime;

};

} // namespace HistoryView

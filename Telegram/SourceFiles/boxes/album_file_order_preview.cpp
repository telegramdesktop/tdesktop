/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/album_file_order_preview.h"

#include "api/api_album_order.h"
#include "base/algorithm.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "history/view/media/history_view_document.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/chat/message_bubble.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/wrap/vertical_layout_reorder.h"
#include "ui/painter.h"

#include "styles/style_chat.h"
#include "styles/style_layers.h"

namespace {

class FileGroup final : private HistoryView::DefaultElementDelegate {
public:
	FileGroup(
		not_null<Ui::VerticalLayout*> list,
		const Api::AlbumOrder &album,
		rpl::producer<std::shared_ptr<Ui::ChatTheme>> themes,
		Fn<void()> close);

	[[nodiscard]] int width() const;
	[[nodiscard]] int inset() const;
	[[nodiscard]] int rowHeight(int index) const;
	void paintRow(not_null<Ui::RpWidget*> row, int index) const;

	std::vector<int> order;

private:
	HistoryView::Context elementContext() override;
	bool elementAnimationsPaused() override;
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override;

	const not_null<Ui::VerticalLayout*> _list;
	Ui::ChatStyle _style;
	const std::unique_ptr<Ui::PathShiftGradient> _gradient;
	std::shared_ptr<Ui::ChatTheme> _theme;
	std::unique_ptr<HistoryView::Element> _view;
	std::vector<std::unique_ptr<HistoryView::Document>> _files;
	int _width = 0;
	int _inset = 0;
	rpl::lifetime _lifetime;

};

FileGroup::FileGroup(
	not_null<Ui::VerticalLayout*> list,
	const Api::AlbumOrder &album,
	rpl::producer<std::shared_ptr<Ui::ChatTheme>> themes,
	Fn<void()> close)
: order(album.order)
, _list(list)
, _style(album.attachments.front().document->session().colorIndicesValue())
, _gradient(HistoryView::MakePathShiftGradient(
	&_style,
	[=] { list->update(); })) {
	auto &data = album.attachments.front().document->owner();
	for (auto i = 0; i != int(album.slots.size()); ++i) {
		const auto item = data.message(album.slots[i]);
		if (!item) {
			_files.clear();
			_view = nullptr;
			crl::on_main(list, close);
			return;
		}
		if (!_view) {
			_view = item->createView(this);
			_view->initDimensions();
			_view->resizeGetHeight(st::boxWideWidth);
		}
		auto file = std::make_unique<HistoryView::Document>(
			_view.get(),
			item,
			album.attachments[i].document);
		file->hideCornerDownload();
		file->initDimensions();
		accumulate_max(_width, file->maxWidth());
		_files.push_back(std::move(file));
	}
	_width = std::min(_width, st::boxWideWidth - 2 * st::msgMargin.left());
	const auto &message = _style.messageStyle(_view->hasOutLayout(), false);
	_inset = message.tailRight.width();

	std::move(themes) | rpl::on_next([=](const auto &theme) {
		_theme = theme;
		_style.apply(_theme.get());
		list->update();
	}, _lifetime);
	_style.paletteChanged() | rpl::on_next([=] {
		list->update();
	}, _lifetime);
	data.viewRepaintRequest() | rpl::on_next([=](const auto &request) {
		if (request.view == _view.get()) {
			list->update();
		}
	}, _lifetime);
	data.session().downloaderTaskFinished() | rpl::on_next([=] {
		list->update();
	}, _lifetime);
	auto removed = data.itemRemoved() | rpl::filter(
		[ids = album.slots](not_null<const HistoryItem*> item) {
			return ranges::contains(ids, item->fullId());
		}) | rpl::to_empty;
	rpl::merge(
		std::move(removed),
		data.sessionDataAboutToBeCleared()
	) | rpl::take(1) | rpl::on_next([=] {
		_files.clear();
		_view = nullptr;
		close();
	}, _lifetime);
}

int FileGroup::inset() const {
	return _inset;
}

int FileGroup::width() const {
	return _width + 2 * _inset;
}

int FileGroup::rowHeight(int index) const {
	return _view ? _files[index]->sizeForGrouping(_width).height() : 0;
}

void FileGroup::paintRow(not_null<Ui::RpWidget*> row, int index) const {
	if (!_view) {
		return;
	}
	const auto rect = row->rect();
	auto upper = _list->widgetAt(0);
	auto lower = upper;
	for (auto i = 1; i != _list->count(); ++i) {
		const auto other = _list->widgetAt(i);
		if (other->y() < upper->y()) {
			upper = other;
		}
		if (other->geometry().bottom() >= lower->geometry().bottom()) {
			lower = other;
		}
	}
	const auto first = (row == upper);
	const auto last = (row == lower);
	using Corner = Ui::BubbleCornerRounding;
	const auto right = _view->hasRightLayout();
	const auto lowerLeft = right ? Corner::Large : Corner::Tail;
	const auto lowerRight = right ? Corner::Tail : Corner::Large;
	const auto rounding = Ui::BubbleRounding{
		.topLeft = first ? Corner::Large : Corner::None,
		.topRight = first ? Corner::Large : Corner::None,
		.bottomLeft = last ? lowerLeft : Corner::None,
		.bottomRight = last ? lowerRight : Corner::None,
	};
	const auto bubble = rect.adjusted(_inset, 0, -_inset, 0);
	const auto out = _view->hasOutLayout();
	const auto context = HistoryView::PaintContext{
		.st = &_style,
		.viewport = rect,
		.area = rect,
		.clip = rect,
		.now = crl::now(),
		.outbg = out,
		.paused = true,
	};
	auto p = Painter(row);
	const auto background = Ui::SimpleBubble{
		.st = &_style,
		.geometry = bubble,
		.pattern = _theme ? _theme->bubblesBackgroundPattern() : nullptr,
		.patternViewport = _list->rect().translated(-row->pos()),
		.outerWidth = rect.width(),
		.shadowed = false,
		.outbg = out,
		.rounding = rounding,
	};
	Ui::PaintBubble(p, background);
	const auto file = _files[index].get();
	const auto height = file->sizeForGrouping(_width).height();
	auto key = uint64();
	auto cache = QPixmap();
	file->drawGrouped(
		p,
		context,
		QRect(bubble.x(), 0, _width, height),
		RectPart::None,
		rounding,
		0.,
		&key,
		&cache);
	if (last) {
		_view->drawInfo(
			p,
			context,
			bubble.right() + 1,
			rect.height(),
			rect.width(),
			HistoryView::InfoDisplayType::Default);
	}
}

HistoryView::Context FileGroup::elementContext() {
	return HistoryView::Context::ContactPreview;
}

bool FileGroup::elementAnimationsPaused() {
	return true;
}

not_null<Ui::PathShiftGradient*> FileGroup::elementPathShiftGradient() {
	return _gradient.get();
}

} // namespace

AlbumOrderPreview MakeAlbumFileOrderPreview(
		not_null<Ui::RpWidget*> parent,
		std::shared_ptr<Api::AlbumOrder> album,
		rpl::producer<std::shared_ptr<Ui::ChatTheme>> themes,
		Fn<void()> close) {
	const auto list = Ui::CreateChild<Ui::VerticalLayout>(parent);
	const auto group = list->lifetime().make_state<FileGroup>(
		list,
		*album,
		std::move(themes),
		std::move(close));
	for (const auto index : group->order) {
		const auto row = list->add(object_ptr<Ui::RpWidget>(list));
		row->resize(group->width(), group->rowHeight(index));
		row->setCursor(Qt::OpenHandCursor);
		row->topValue() | rpl::on_next([=] {
			list->update();
		}, row->lifetime());
		row->paintRequest() | rpl::on_next([=] {
			group->paintRow(row, index);
		}, row->lifetime());
	}
	list->resizeToWidth(group->width());
	using Reorder = Ui::VerticalLayoutReorder;
	const auto reorder = list->lifetime().make_state<Reorder>(list);
	reorder->updates() | rpl::on_next([=](Reorder::Single entry) {
		if (entry.state == Reorder::State::Applied) {
			base::reorder(group->order, entry.oldPosition, entry.newPosition);
		}
	}, list->lifetime());
	reorder->start();
	return { list, group->inset(), [=] { album->order = group->order; } };
}

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/album_order_box.h"

#include "api/api_album_order.h"
#include "boxes/album_file_order_preview.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/chat/attach/attach_album_preview.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/chat/chat_theme.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/labels.h"
#include "ui/painter.h"
#include "window/themes/window_theme.h"
#include "window/section_widget.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"

namespace {

struct Thumbnail {
	std::shared_ptr<Data::PhotoMedia> photo;
	std::shared_ptr<Data::DocumentMedia> file;
	qint64 key = 0;

	QImage updated() {
		auto image = photo
			? photo->image(Data::PhotoSize::Thumbnail)
			: file->thumbnail();
		if (!image) {
			image = photo
				? photo->thumbnailInline()
				: file->thumbnailInline();
		}
		const auto result = image ? image->original() : QImage();
		if (result.isNull() || result.cacheKey() == key) {
			return {};
		}
		key = result.cacheKey();
		const auto side = st::sendMediaPreviewSize
			* style::DevicePixelRatio();
		return (std::max(result.width(), result.height()) > side)
			? result.scaled(
				side,
				side,
				Qt::KeepAspectRatio,
				Qt::SmoothTransformation)
			: result;
	}
};

QImage Placeholder(const QString &name) {
	const auto side = st::sendMediaPreviewSize;
	auto result = QImage(side, side, QImage::Format_ARGB32_Premultiplied);
	result.fill(st::windowBgOver->c);
	auto p = QPainter(&result);
	p.setPen(st::windowFg);
	p.drawText(result.rect(), style::al_center | Qt::TextWrapAnywhere, name);
	return result;
}

void SetupWallpaper(
		not_null<Ui::RpWidget*> panel,
		rpl::producer<std::shared_ptr<Ui::ChatTheme>> themes) {
	const auto preview = panel->lifetime().make_state<Ui::ChatTheme>();
	const auto watching = panel->lifetime().make_state<rpl::lifetime>();
	std::move(themes) | rpl::on_next([=](const auto &theme) {
		watching->destroy();
		const auto copy = [=] {
			auto background = theme->background();
			preview->setBackground(std::move(background));
			panel->update();
		};
		copy();
		theme->repaintBackgroundRequests() | rpl::on_next([=] {
			const auto &current = preview->background();
			const auto &next = theme->background();
			if (current != next
				|| current.colorForFill != next.colorForFill
				|| current.giftSymbolFrame.cacheKey()
					!= next.giftSymbolFrame.cacheKey()) {
				copy();
			}
		}, *watching);
	}, panel->lifetime());
	preview->repaintBackgroundRequests() | rpl::on_next([=] {
		panel->update();
	}, panel->lifetime());
	panel->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(panel);
		Window::SectionWidget::PaintBackground(
			p,
			preview,
			QSize(panel->width(), panel->window()->height()),
			clip);
	}, panel->lifetime());
}

AlbumOrderPreview MakeMosaic(
		not_null<Ui::RpWidget*> panel,
		std::shared_ptr<Api::AlbumOrder> album) {
	const auto order = album->order;
	auto &lifetime = panel->lifetime();
	const auto thumbs = lifetime.make_state<std::vector<Thumbnail>>();
	auto files = std::vector<Ui::PreparedFile>();
	for (const auto index : order) {
		const auto &part = album->attachments[index];
		const auto origin = album->slots[index];
		const auto photo = part.photo ? part.photo : part.cover;
		auto &thumb = thumbs->emplace_back();
		auto &file = files.emplace_back(QString());
		file.information = std::make_unique<Ui::PreparedFileInformation>();
		if (photo) {
			file.originalDimensions = QSize(photo->width(), photo->height());
			thumb.photo = photo->createMediaView();
			thumb.photo->wanted(Data::PhotoSize::Thumbnail, origin);
		} else {
			file.originalDimensions = part.document->dimensions;
			thumb.file = part.document->createMediaView();
			thumb.file->thumbnailWanted(origin);
		}
		if (part.document && part.document->isVideoFile()) {
			const auto &thumb = part.document->thumbnailLocation();
			file.originalDimensions = QSize(
				std::max(1, thumb.width()),
				std::max(1, thumb.height()));
		}
		file.type = part.photo
			? Ui::PreparedFile::Type::Photo
			: part.document->isVideoFile()
			? Ui::PreparedFile::Type::Video
			: Ui::PreparedFile::Type::File;
		file.displayName = part.document
			? part.document->filename()
			: QString();
		file.spoiler = part.spoiler;
		file.preview = thumb.updated();
		if (file.preview.isNull()) {
			file.preview = Placeholder(file.displayName.isEmpty()
				? QString::number(index + 1)
				: file.displayName);
		}
		file.shownDimensions = file.originalDimensions.isEmpty()
			? file.preview.size()
			: file.originalDimensions;
	}
	const auto mosaic = Ui::CreateChild<Ui::AlbumPreview>(
		panel,
		st::defaultComposeControls,
		gsl::make_span(files),
		Ui::Text::MarkedContext(),
		Ui::SendFilesWay());
	mosaic->setReorderOnly();
	const auto &first = album->attachments.front();
	auto &session = first.photo
		? first.photo->session()
		: first.document->session();
	session.downloaderTaskFinished() | rpl::on_next([=] {
		for (auto i = 0; i != int(thumbs->size()); ++i) {
			auto updated = (*thumbs)[i].updated();
			if (!updated.isNull()) {
				mosaic->setThumbnail(i, std::move(updated));
			}
		}
	}, mosaic->lifetime());
	return {
		.widget = mosaic,
		.contentInset = (st::boxWideWidth - st::sendMediaPreviewSize) / 2,
		.save = [=] {
			const auto permutation = mosaic->takeOrder();
			for (auto i = 0; i != int(order.size()); ++i) {
				album->order[i] = order[permutation[i]];
			}
		},
	};
}

} // namespace

void AlbumOrderBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Api::AlbumOrder> album,
		std::shared_ptr<ChatHelpers::Show> show,
		bool alignRight,
		std::optional<Ui::BubbleRounding> rounding) {
	box->setWidth(st::boxWideWidth);
	box->setTitle(tr::lng_gift_collection_reorder());
	const auto panel = box->addRow(
		object_ptr<Ui::RpWidget>(box),
		style::margins());
	const auto window = show->resolveWindow();
	const auto peer = show->session().data().peer(album->slots.front().peer);
	auto themes = window
		? Window::ChatThemeValueFromPeer(window, peer)
		: rpl::single(std::shared_ptr<Ui::ChatTheme>(
			Window::Theme::DefaultChatThemeOn(panel->lifetime())));
	SetupWallpaper(panel, rpl::duplicate(themes));
	const auto isFile = [](const Api::AlbumAttachment &part) {
		return part.document
			&& !part.document->isVideoFile()
			&& !part.document->isAnimation();
	};
	const auto preview = ranges::all_of(album->attachments, isFile)
		? MakeAlbumFileOrderPreview(
			panel,
			album,
			std::move(themes),
			rounding,
			[=] { box->closeBox(); })
		: MakeMosaic(panel, album);
	rpl::combine(
		panel->widthValue(),
		preview.widget->heightValue()
	) | rpl::on_next([=](int width, int height) {
		const auto inset = st::msgMargin.left();
		const auto margin = preview.contentInset;
		const auto left = alignRight
			? width - inset - preview.widget->width() + 2 * margin
			: inset;
		preview.widget->move(left - margin, st::historyPaddingBottom);
		panel->resize(width, height + 2 * st::historyPaddingBottom);
	}, panel->lifetime());
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_bot_media_previews_reorder_hint(),
			st::albumReorderHint),
		st::boxPadding,
		style::al_top);
	box->addButton(tr::lng_settings_save(), [=] {
		preview.save();
		box->closeBox();
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
}

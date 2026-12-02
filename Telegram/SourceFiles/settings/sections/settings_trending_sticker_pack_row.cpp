/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_trending_sticker_pack_row.h"

#include "apiwrap.h"
#include "boxes/sticker_set_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/stickers_lottie.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_session.h"
#include "history/view/media/history_view_sticker_player.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/image/image.h"
#include "ui/text/text.h"
#include "ui/widgets/buttons.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "window/window_session_controller.h"

#include "styles/style_basic.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

int PreviewCount(bool emoji) {
	return emoji ? 9 : 5;
}

[[nodiscard]] TextWithEntities HighlightTitle(QString title, QString query) {
	auto result = TextWithEntities{ std::move(title) };
	if (!query.isEmpty()) {
		auto offset = qsizetype(0);
		while ((offset = result.text.indexOf(
				query,
				offset,
				Qt::CaseInsensitive)) >= 0) {
			result.entities.emplace_back(
				EntityType::Colorized,
				offset,
				query.size());
			offset += query.size();
		}
	}
	return result;
}

class TrendingStickerPackRow final : public Ui::SettingsButton {
public:
	TrendingStickerPackRow(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		TrendingStickerPackRowArgs args);

	[[nodiscard]] QString accessibilityName() override;

protected:
	int resizeGetHeight(int width) override;
	void visibleTopBottomUpdated(int top, int bottom) override;
	void paintEvent(QPaintEvent *e) override;

private:
	struct Preview {
		std::shared_ptr<Data::DocumentMedia> media;
		std::unique_ptr<HistoryView::StickerPlayer> player;
		QImage premiumBackground;
	};

	void refreshPreviews();
	void paintPreview(QPainter &p, Preview &preview, QRect cell, bool paused);

	const not_null<Window::SessionController*> _controller;
	const uint64 _id;
	const bool _emoji;
	const QString _title;
	const QString _count;
	Ui::Text::String _name;
	Ui::RpWidget *_action = nullptr;
	StickerPremiumMark _premiumMark;
	std::vector<Preview> _previews;
	bool _previewActive = false;
	bool _requested = false;
	bool _read = false;

};

TrendingStickerPackRow::TrendingStickerPackRow(
	not_null<QWidget*> parent,
	not_null<Window::SessionController*> controller,
	TrendingStickerPackRowArgs args)
: SettingsButton(parent, nullptr, st::settingsButton)
, _controller(controller)
, _id(args.id)
, _emoji(args.emoji)
, _title(std::move(args.title))
, _count((_emoji ? tr::lng_custom_emoji_count : tr::lng_stickers_count)(
	tr::now,
	lt_count,
	args.count))
, _name(st::semiboldTextStyle, HighlightTitle(_title, std::move(args.query)))
, _premiumMark(&controller->session(), st::stickersPremiumLock)
, _previews(PreviewCount(_emoji)) {
	if (args.installed) {
		const auto more = Ui::CreateChild<Ui::IconButton>(
			this,
			st::stickerSetBoxMenu);
		more->setAccessibleName(tr::lng_profile_action_short_more(tr::now));
		more->setIsMenuButton(true);
		more->setClickedCallback([more, menu = args.menu] {
			menu(more, std::nullopt);
		});
		_action = more;
	} else {
		const auto add = Ui::CreateChild<Ui::RoundButton>(
			this,
			tr::lng_stickers_featured_add(),
			st::stickersTrendingAdd);
		add->setFullRadius(true);
		add->setClickedCallback(std::move(args.install));
		_action = add;
	}
	rpl::combine(widthValue(), _action->sizeValue()) | rpl::on_next([=] {
		_action->moveToRight(
			st::settingsTrendingStickerPackPadding,
			(st::stickersTrendingHeader - _action->height()) / 2);
	}, lifetime());
	addClickHandler([
		=,
		open = std::move(args.open),
		menu = std::move(args.menu)
	](Qt::MouseButton button) {
		if (button == Qt::RightButton) {
			menu(this, QCursor::pos());
		} else {
			open();
		}
	});
	setAcceptBoth(true);

	const auto session = &controller->session();
	const auto type = _emoji
		? Data::StickersType::Emoji
		: Data::StickersType::Stickers;
	session->data().stickers().updated(type)
		| rpl::on_next([=] {
			if (_previewActive) {
				refreshPreviews();
				update();
			}
		}, lifetime());
	rpl::merge(
		session->downloaderTaskFinished(),
		controller->gifPauseLevelChanged(),
		PowerSaving::Changes()
	) | rpl::on_next([=] {
		if (_previewActive) {
			update();
		}
	}, lifetime());
}

QString TrendingStickerPackRow::accessibilityName() {
	return _title + u", "_q + _count;
}

int PreviewHeight(int width, bool emoji) {
	const auto padding = st::settingsTrendingStickerPackPadding;
	return std::clamp(
		(width - 2 * padding) / PreviewCount(emoji),
		0,
		emoji
			? st::settingsTrendingEmojiPackMaxCell
			: st::settingsTrendingStickerPackMaxCell);
}

QRect PreviewCell(int width, int index, bool emoji) {
	const auto padding = st::settingsTrendingStickerPackPadding;
	const auto inner = width - 2 * padding;
	const auto left = padding + (index * inner) / PreviewCount(emoji);
	const auto right = padding + ((index + 1) * inner) / PreviewCount(emoji);
	return style::rtlrect(
		QRect(
			left,
			st::stickersTrendingHeader,
			right - left,
			PreviewHeight(width, emoji)),
		width);
}

int TrendingStickerPackRow::resizeGetHeight(int width) {
	return TrendingStickerPackRowHeight(width, _emoji);
}

void TrendingStickerPackRow::visibleTopBottomUpdated(int top, int bottom) {
	if (_previewActive
		&& bottom <= std::max(top, st::stickersTrendingHeader)) {
		_previewActive = false;
		_previews.clear();
		_previews.resize(PreviewCount(_emoji));
	}
}

void TrendingStickerPackRow::refreshPreviews() {
	auto &session = _controller->session();
	const auto &sets = session.data().stickers().sets();
	const auto i = sets.find(_id);
	if (i == end(sets)) {
		return;
	}

	const auto set = i->second.get();
	const auto &pack = set->stickers.empty() ? set->covers : set->stickers;
	const auto count = std::min(int(pack.size()), PreviewCount(_emoji));
	for (auto index = 0; index != count; ++index) {
		const auto document = pack[index];
		auto &preview = _previews[index];
		if (!preview.media || preview.media->owner() != document) {
			preview = {};
			preview.media = document->createMediaView();
			preview.media->checkStickerSmall();
		}
	}
	for (auto index = count; index != PreviewCount(_emoji); ++index) {
		_previews[index] = {};
	}
	auto &api = session.api();
	if (!_read && (set->flags & Data::StickersSetFlag::Unread)) {
		_read = true;
		api.readFeaturedSetDelayed(_id);
	}
	if (!_requested && count < std::min(set->count, PreviewCount(_emoji))) {
		_requested = true;
		api.scheduleStickerSetRequest(_id, set->accessHash);
		api.requestStickerSets();
	}
}

void TrendingStickerPackRow::paintPreview(
		QPainter &p,
		Preview &preview,
		QRect cell,
		bool paused) {
	const auto media = preview.media.get();
	const auto document = media->owner();
	const auto sticker = document->sticker();
	if (!sticker) {
		return;
	}
	const auto padding = st::settingsTrendingStickerPackCellPadding;
	const auto side = std::min(cell.width(), cell.height()) - 2 * padding;
	if (side <= 0) {
		return;
	}
	const auto box = QSize(side, side);
	const auto size = ChatHelpers::ComputeStickerSize(document, box);
	auto target = QRect(QPoint(), size);
	target.moveCenter(rect::center(cell));
	if (!preview.player && sticker->isAnimated() && media->loaded()) {
		if (sticker->isLottie()) {
			auto lottie = ChatHelpers::LottiePlayerFromDocument(
				media,
				ChatHelpers::StickerLottieSize::StickersPanel,
				box);
			preview.player = std::make_unique<HistoryView::LottiePlayer>(
				std::move(lottie));
		} else if (sticker->isWebm()) {
			preview.player = std::make_unique<HistoryView::WebmPlayer>(
				document->location(),
				media->bytes(),
				size);
		}
		if (preview.player) {
			preview.player->setRepaintCallback([=] { update(); });
		}
	}

	const auto colored = _emoji && document->emojiUsesTextColor();
	auto frame = QImage();
	if (preview.player && preview.player->ready()) {
		frame = preview.player->frame(
			size,
			colored ? st::windowFg->c : QColor(0, 0, 0, 0),
			false,
			crl::now(),
			paused).image;
		if (!paused) {
			preview.player->markFrameShown();
		}
	} else if (const auto image = media->getStickerSmall()) {
		frame = image->pixSingle(size, { .outer = size }).toImage();
		if (colored) {
			frame = style::colorizeImage(frame, st::windowFg);
		}
	}
	if (!frame.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		p.drawImage(target, frame);
	} else {
		p.setBrush(st::windowBgOver);
		ChatHelpers::PaintStickerThumbnailPath(p, media, target);
	}
	if (!_emoji && document->isPremiumSticker()) {
		_premiumMark.paint(
			p,
			frame,
			preview.premiumBackground,
			cell.topLeft(),
			cell.size(),
			width());
	}
}

void TrendingStickerPackRow::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	paintBg(p, e->rect(), isOver() || isDown());
	paintRipple(p, 0, 0);
	const auto padding = st::settingsTrendingStickerPackPadding;
	const auto available = std::max(
		width() - _action->width() - 3 * padding,
		0);
	p.setPen(st::stickersTrendingHeaderFg);
	_name.drawLeftElided(
		p,
		padding,
		st::stickersTrendingHeaderTop,
		available,
		width());
	p.setFont(st::stickersTrendingSubheaderFont);
	p.setPen(st::stickersTrendingSubheaderFg);
	Ui::DrawTextLeft(
		p,
		padding,
		st::stickersTrendingSubheaderTop,
		width(),
		st::stickersTrendingSubheaderFont->elided(_count, available));

	const auto top = st::stickersTrendingHeader;
	const auto height = PreviewHeight(width(), _emoji);
	if (e->rect().bottom() < top || !height) {
		return;
	}
	if (!_previewActive) {
		_previewActive = true;
		refreshPreviews();
	}
	const auto paused = PowerSaving::On(PowerSaving::kStickersPanel)
		|| _controller->isGifPausedAtLeastFor(Window::GifPauseReason::Layer);
	for (auto i = 0; i != PreviewCount(_emoji); ++i) {
		auto &preview = _previews[i];
		if (preview.media) {
			const auto cell = PreviewCell(width(), i, _emoji);
			if (e->rect().intersects(cell)) {
				paintPreview(p, preview, cell, paused);
			}
		}
	}
}

}

int TrendingStickerPackRowHeight(int width, bool emoji) {
	return st::stickersTrendingHeader
		+ PreviewHeight(width, emoji)
		+ st::stickersTrendingSkip;
}

void PaintTrendingStickerPackPlaceholder(
		QPainter &p,
		int width,
		int index,
		bool emoji) {
	const auto padding = st::settingsTrendingStickerPackPadding;
	const auto &add = st::stickersTrendingAdd;
	const auto text = tr::lng_stickers_featured_add(tr::now);
	const auto button = add.style.font->width(text) - add.width;
	const auto available = std::max(width - 3 * padding - button, 0);
	const auto bar = st::stickersTrendingSubheaderFont->height / 2;
	const auto draw = [&](QRect rect, int radius) {
		p.drawRoundedRect(style::rtlrect(rect, width), radius, radius);
	};
	const auto line = [&](int top, int height, int length) {
		draw(QRect(padding, top + (height - bar) / 2, length, bar), bar / 2);
	};
	line(
		st::stickersTrendingHeaderTop,
		st::semiboldTextStyle.font->height,
		available * (3 + index % 3) / 9);
	line(
		st::stickersTrendingSubheaderTop,
		st::stickersTrendingSubheaderFont->height,
		std::min(available, 3 * add.height));
	draw(
		QRect(
			width - padding - button,
			(st::stickersTrendingHeader - add.height) / 2,
			button,
			add.height),
		add.height / 2);
	for (auto i = 0; i != PreviewCount(emoji); ++i) {
		const auto cell = PreviewCell(width, i, emoji);
		const auto side = std::min(cell.width(), cell.height())
			- 2 * st::settingsTrendingStickerPackCellPadding;
		if (side > 0) {
			auto box = QRect(0, 0, side, side);
			box.moveCenter(rect::center(cell));
			p.drawRoundedRect(box, bar, bar);
		}
	}
}

object_ptr<Ui::RpWidget> CreateTrendingStickerPackRow(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		TrendingStickerPackRowArgs args) {
	return object_ptr<TrendingStickerPackRow>(
		parent,
		controller,
		std::move(args));
}

} // namespace Settings

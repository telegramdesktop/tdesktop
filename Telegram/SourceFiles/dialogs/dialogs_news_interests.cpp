/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_interests.h"

#include "apiwrap.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_session.h"
#include "dialogs/ui/dialogs_news_row.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/effects/ripple_animation.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "window/window_session_controller.h"

#include "styles/style_basic.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"

namespace Dialogs {
namespace {

constexpr auto kSaveShownDuration = crl::time(150);

[[nodiscard]] int PillTitleLeft(bool emoji) {
	const auto &padding = st::newsInterestsPillPadding;
	return emoji
		? (padding.left() + st::emojiSize + st::newsInterestsPillEmojiSkip)
		: padding.right();
}

} // namespace

class NewsInterestsSelector::Pill final : public Ui::RippleButton {
public:
	Pill(
		QWidget *parent,
		const Api::NewsInterestCategory &category,
		not_null<Main::Session*> session,
		Fn<bool()> paused);

	[[nodiscard]] int id() const;
	void setSelected(bool selected);

	QAccessible::Role accessibilityRole() override;
	Ui::AccessibilityState accessibilityState() const override;

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	const int _id = 0;
	const QString _title;
	const Fn<bool()> _paused;
	std::unique_ptr<Ui::Text::CustomEmoji> _custom;
	EmojiPtr _emoji = nullptr;
	int _titleWidth = 0;
	bool _selected = false;

};

NewsInterestsSelector::Pill::Pill(
	QWidget *parent,
	const Api::NewsInterestCategory &category,
	not_null<Main::Session*> session,
	Fn<bool()> paused)
: RippleButton(parent, st::newsInterestsPillRipple)
, _id(category.id)
, _title(category.title)
, _paused(std::move(paused))
, _custom(category.emojiId
	? session->data().customEmojiManager().create(
		category.emojiId,
		[=] { update(); })
	: nullptr)
, _emoji((!_custom && !category.emoji.isEmpty())
	? Ui::Emoji::Find(category.emoji)
	: nullptr)
, _titleWidth(st::newsInterestsPillFont->width(_title)) {
	setCursor(style::cur_pointer);
	setAccessibleName(_title);
	setNaturalWidth(PillTitleLeft(_custom || _emoji)
		+ _titleWidth
		+ st::newsInterestsPillPadding.right());
	resize(naturalWidth(), st::newsInterestsPillHeight);
}

int NewsInterestsSelector::Pill::id() const {
	return _id;
}

void NewsInterestsSelector::Pill::setSelected(bool selected) {
	if (_selected == selected) {
		return;
	}
	_selected = selected;
	accessibilityStateChanged({ .checked = true });
	update();
}

QAccessible::Role NewsInterestsSelector::Pill::accessibilityRole() {
	return QAccessible::CheckBox;
}

Ui::AccessibilityState NewsInterestsSelector::Pill::accessibilityState() const {
	return { .checkable = true, .checked = _selected };
}

void NewsInterestsSelector::Pill::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto &fg = _selected
		? st::newsInterestsPillFgActive
		: st::newsInterestsPillFg;
	const auto radius = height() / 2.;
	p.setPen(Qt::NoPen);
	p.setBrush(_selected
		? st::newsInterestsPillBgActive
		: st::newsInterestsPillBg);
	p.drawRoundedRect(rect(), radius, radius);

	const auto ripple = (_selected
		? st::newsInterestsPillRippleActive
		: st::newsInterestsPillRipple.color)->c;
	paintRipple(p, 0, 0, &ripple);

	const auto &padding = st::newsInterestsPillPadding;
	const auto size = st::emojiSize;
	const auto left = padding.left();
	const auto top = (height() - size) / 2;
	if (_custom) {
		const auto adjusted = Ui::Text::AdjustCustomEmojiSize(size);
		const auto skip = (size - adjusted) / 2;
		_custom->paint(p, {
			.textColor = fg->c,
			.now = crl::now(),
			.position = style::rtlrect(
				left + skip,
				top + skip,
				adjusted,
				adjusted,
				width()).topLeft(),
			.paused = _paused(),
		});
	} else if (_emoji) {
		Ui::Emoji::Draw(
			p,
			_emoji,
			Ui::Emoji::GetSizeNormal(),
			style::rtlrect(left, top, size, size, width()).x(),
			top);
	}

	const auto &font = st::newsInterestsPillFont;
	const auto titleLeft = PillTitleLeft(_custom || _emoji);
	const auto available = width() - titleLeft - padding.right();
	p.setPen(fg);
	p.setFont(font);
	p.drawTextLeft(
		titleLeft,
		(height() - font->height) / 2,
		width(),
		(_titleWidth > available) ? font->elided(_title, available) : _title);
}

QImage NewsInterestsSelector::Pill::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(size(), height() / 2);
}

NewsInterestsSelector::NewsInterestsSelector(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	ChatHelpers::PauseReason pauseReason,
	rpl::producer<base::flat_set<int>> selected,
	Fn<void(int)> toggle)
: RpWidget(parent)
, _controller(controller)
, _pauseReason(pauseReason)
, _toggle(std::move(toggle)) {
	std::move(
		selected
	) | rpl::on_next([=](base::flat_set<int> &&ids) {
		_selected = std::move(ids);
		applySelected();
	}, lifetime());

	_controller->session().api().newsInterests().changes(
	) | rpl::on_next([=] {
		refresh();
	}, lifetime());

	rpl::merge(
		_controller->gifPauseLevelChanged(),
		PowerSaving::Changes()
	) | rpl::on_next([=] {
		for (const auto &pill : _pills) {
			pill->update();
		}
	}, lifetime());

	refresh();
}

NewsInterestsSelector::~NewsInterestsSelector() = default;

rpl::producer<> NewsInterestsSelector::layoutChanges() const {
	return _layoutChanges.events();
}

void NewsInterestsSelector::refresh() {
	const auto &interests = _controller->session().api().newsInterests();
	const auto rebuilt = (_categories != interests.categories());
	if (rebuilt) {
		_categories = interests.categories();
		_pills.clear();
		_pills.reserve(_categories.size());
		const auto session = &_controller->session();
		const auto paused = [=] {
			return _controller->isGifPausedAtLeastFor(_pauseReason)
				|| PowerSaving::On(PowerSaving::kEmojiChat);
		};
		for (const auto &category : _categories) {
			auto pill = base::make_unique_q<Pill>(
				this,
				category,
				session,
				paused);
			const auto id = category.id;
			pill->setClickedCallback([=] {
				_toggle(id);
			});
			pill->show();
			_pills.push_back(std::move(pill));
		}
	}
	applySelected();
	if (rebuilt) {
		if (width() > 0) {
			resizeToWidth(width());
		}
		_layoutChanges.fire({});
	}
}

void NewsInterestsSelector::applySelected() {
	for (const auto &pill : _pills) {
		pill->setSelected(_selected.contains(pill->id()));
	}
}

int NewsInterestsSelector::resizeGetHeight(int newWidth) {
	const auto height = st::newsInterestsPillHeight;
	const auto skip = st::newsInterestsPillSkip;
	const auto pillWidth = [&](const base::unique_qptr<Pill> &pill) {
		return std::min(pill->naturalWidth(), newWidth);
	};
	auto y = 0;
	for (auto from = begin(_pills); from != end(_pills);) {
		auto till = from;
		auto taken = 0;
		for (; till != end(_pills); ++till) {
			const auto width = pillWidth(*till);
			if (taken > 0 && taken + width > newWidth) {
				break;
			}
			taken += width + skip;
		}
		auto x = (newWidth - (taken - skip)) / 2;
		for (; from != till; ++from) {
			const auto width = pillWidth(*from);
			(*from)->resize(width, height);
			(*from)->moveToLeft(x, y, newWidth);
			x += width + skip;
		}
		y += height + skip;
	}
	return _pills.empty() ? 0 : (y - skip);
}

NewsInterestsBlock::NewsInterestsBlock(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: RpWidget(parent)
, _selector(Ui::CreateChild<NewsInterestsSelector>(
	this,
	controller,
	Window::GifPauseReason::Any,
	_chosen.value(),
	[=](int id) {
		auto chosen = _chosen.current();
		if (!chosen.remove(id)) {
			chosen.emplace(id);
		}
		_chosen = std::move(chosen);
	})) {
	setAttribute(Qt::WA_OpaquePaintEvent);
	setCursor(style::cur_default);

	tr::lng_news_interests_heading(
	) | rpl::on_next([=](const QString &text) {
		_heading = text;
		update();
	}, lifetime());

	_selector->layoutChanges(
	) | rpl::on_next([=] {
		resizeToWidth(width());
		_layoutChanges.fire({});
	}, lifetime());

	const auto interests = &controller->session().api().newsInterests();
	interests->changes(
	) | rpl::on_next([=] {
		auto chosen = base::flat_set<int>();
		for (const auto &category : interests->categories()) {
			if (_chosen.current().contains(category.id)) {
				chosen.emplace(category.id);
			}
		}
		_chosen = std::move(chosen);
	}, lifetime());
}

void NewsInterestsBlock::setSeparator(bool separator) {
	if (_separator == separator) {
		return;
	}
	_separator = separator;
	update();
}

rpl::producer<> NewsInterestsBlock::layoutChanges() const {
	return _layoutChanges.events();
}

const base::flat_set<int> &NewsInterestsBlock::chosen() const {
	return _chosen.current();
}

rpl::producer<int> NewsInterestsBlock::chosenCountValue() const {
	return _chosen.value() | rpl::map([](const base::flat_set<int> &ids) {
		return int(ids.size());
	});
}

int NewsInterestsBlock::resizeGetHeight(int newWidth) {
	const auto &padding = st::newsRowPadding;
	const auto top = padding.top() + Ui::NewsRowHeaderHeight() + padding.top();
	_selector->resizeToWidth(
		std::max(newWidth - padding.left() - padding.right(), 0));
	_selector->moveToLeft(padding.left(), top, newWidth);
	return top + _selector->height() + padding.bottom();
}

void NewsInterestsBlock::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	p.fillRect(e->rect(), st::dialogsBg);

	const auto &padding = st::newsRowPadding;
	const auto &font = st::newsInterestsHeadingFont;
	const auto available = std::max(
		width() - padding.left() - padding.right(),
		0);
	const auto heading = font->elided(_heading, available);
	const auto headingWidth = font->width(heading);
	p.setPen(st::dialogsNameFg);
	p.setFont(font);
	p.drawTextLeft(
		padding.left() + (available - headingWidth) / 2,
		padding.top() + (Ui::NewsRowHeaderHeight() - font->height) / 2,
		width(),
		heading,
		headingWidth);
	if (_separator) {
		p.fillRect(
			style::rtlrect(
				padding.left(),
				height() - st::lineWidth,
				width() - padding.left(),
				st::lineWidth,
				width()),
			st::shadowFg);
	}
}

NewsInterestsSaveButton::NewsInterestsSaveButton(
	not_null<Ui::RpWidget*> parent,
	rpl::producer<int> count)
: RippleButton(parent, st::newsInterestsSaveRipple)
, _parent(parent) {
	hide();
	setCursor(style::cur_pointer);

	tr::lng_news_interests_save(
	) | rpl::on_next([=](const QString &text) {
		_text = text;
		_textWidth = st::newsInterestsSaveFont->width(_text);
		setAccessibleName(_text);
		updateSize();
		update();
	}, lifetime());

	std::move(
		count
	) | rpl::on_next([=](int count) {
		setCount(count);
	}, lifetime());

	_parent->sizeValue(
	) | rpl::on_next([=] {
		updateSize();
	}, lifetime());
}

void NewsInterestsSaveButton::setCount(int count) {
	const auto shown = (count > 0);
	if (shown) {
		_countText = QString::number(count);
		_countWidth = st::newsInterestsSaveBadgeFont->width(_countText);
		updateSize();
		update();
	}
	if (_shown == shown) {
		return;
	}
	_shown = shown;
	if (shown) {
		raise();
	}
	_shownAnimation.start(
		[=] { updatePosition(); },
		_shownAnimation.value(shown ? 0. : 1.),
		shown ? 1. : 0.,
		kSaveShownDuration);
	updatePosition();
}

int NewsInterestsSaveButton::badgeWidth() const {
	return std::max(
		_countWidth + 2 * st::newsInterestsSaveBadgePadding,
		st::newsInterestsSaveBadgeSize);
}

void NewsInterestsSaveButton::updateSize() {
	const auto &row = st::newsRowPadding;
	const auto natural = 2 * st::newsInterestsSavePadding
		+ _textWidth
		+ st::newsInterestsSaveBadgeSkip
		+ badgeWidth();
	const auto available = std::max(
		_parent->width() - row.left() - row.right(),
		0);
	resize(std::min(natural, available), st::newsInterestsSaveHeight);
	updatePosition();
}

void NewsInterestsSaveButton::updatePosition() {
	const auto progress = _shownAnimation.value(_shown ? 1. : 0.);
	const auto parentHeight = _parent->height();
	moveToLeft(
		(_parent->width() - width()) / 2,
		anim::interpolate(
			parentHeight,
			parentHeight - height() - st::newsInterestsSaveBottom,
			progress));
	const auto hidden = !_shown && !_shownAnimation.animating();
	if (hidden != isHidden()) {
		setVisible(!hidden);
	}
}

void NewsInterestsSaveButton::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto &bg = (isOver() || isDown())
		? st::newsInterestsSaveBgOver
		: st::newsInterestsSaveBg;
	const auto radius = height() / 2.;
	p.setPen(Qt::NoPen);
	p.setBrush(bg);
	p.drawRoundedRect(rect(), radius, radius);

	paintRipple(p, 0, 0);

	const auto padding = st::newsInterestsSavePadding;
	const auto badge = badgeWidth();
	const auto available = std::max(
		width() - 2 * padding - st::newsInterestsSaveBadgeSkip - badge,
		0);
	const auto &font = st::newsInterestsSaveFont;
	p.setPen(st::newsInterestsSaveFg);
	p.setFont(font);
	p.drawTextLeft(
		padding,
		(height() - font->height) / 2,
		width(),
		(_textWidth > available) ? font->elided(_text, available) : _text);

	const auto size = st::newsInterestsSaveBadgeSize;
	const auto badgeRect = style::rtlrect(
		width() - padding - badge,
		(height() - size) / 2,
		badge,
		size,
		width());
	const auto badgeRadius = size / 2.;
	p.setPen(Qt::NoPen);
	p.setBrush(st::newsInterestsSaveFg);
	p.drawRoundedRect(badgeRect, badgeRadius, badgeRadius);

	p.setPen(bg);
	p.setFont(st::newsInterestsSaveBadgeFont);
	p.drawText(badgeRect, style::al_center, _countText);
}

QImage NewsInterestsSaveButton::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(size(), height() / 2);
}

void NewsInterestsBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	using Status = Api::NewsInterestsStatus;

	box->setWidth(st::boxWideWidth);
	box->setTitle(tr::lng_news_interests());

	auto &interests = controller->session().api().newsInterests();
	interests.reload();

	const auto failedState = box->lifetime().make_state<rpl::variable<bool>>();
	auto text = failedState->value() | rpl::map([](bool failed) {
		return failed
			? tr::lng_news_interests_load_error()
			: tr::lng_contacts_loading();
	}) | rpl::flatten_latest();
	const auto label = box->addRow(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			box,
			object_ptr<Ui::FlatLabel>(box, std::move(text), st::boxLabel),
			st::boxPadding),
		style::margins());
	auto selected = rpl::single(rpl::empty) | rpl::then(
		interests.changes()
	) | rpl::map([=] {
		return controller->session().api().newsInterests().selected();
	});
	const auto toggle = [=](int id) {
		controller->session().api().newsInterests().toggle(id);
	};
	const auto pills = box->addRow(
		object_ptr<Ui::SlideWrap<NewsInterestsSelector>>(
			box,
			object_ptr<NewsInterestsSelector>(
				box,
				controller,
				Window::GifPauseReason::Layer,
				std::move(selected),
				toggle),
			st::boxPadding),
		style::margins());

	rpl::combine(
		interests.statusValue(),
		rpl::single(rpl::empty) | rpl::then(interests.changes())
	) | rpl::on_next([=](Status status, rpl::empty_value) {
		const auto empty = controller->session().api().newsInterests(
		).categories().empty();
		const auto failed = (status == Status::Failed)
			|| (status == Status::Loaded && empty);
		const auto shown = !failed && !empty;
		pills->toggle(shown, anim::type::instant);
		label->toggle(!shown, anim::type::instant);
		*failedState = failed;
	}, box->lifetime());

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	box->boxClosing() | rpl::on_next([=] {
		controller->session().api().newsInterests().flush();
	}, box->lifetime());
}

} // namespace Dialogs

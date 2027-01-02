/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_interests.h"

#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "dialogs/ui/dialogs_news_row.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/choose_language_box.h"
#include "ui/effects/ripple_animation.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "window/window_session_controller.h"

#include "styles/style_basic.h"
#include "styles/style_credits.h"
#include "styles/style_dialogs.h"

namespace Dialogs {

class NewsPill final : public Ui::RippleButton {
public:
	NewsPill(
		QWidget *parent,
		const Api::NewsInterestCategory &category,
		not_null<Main::Session*> session,
		Fn<bool()> paused);
	NewsPill(QWidget *parent, const QString &title, bool dropdown);
	NewsPill(
		QWidget *parent,
		const Data::ChatFilterTitle &title,
		not_null<Main::Session*> session,
		Fn<bool()> paused);

	void setSelected(bool selected);

	QAccessible::Role accessibilityRole() override;
	Ui::AccessibilityState accessibilityState() const override;

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	void init();

	const QString _title;
	const Fn<bool()> _paused;
	std::unique_ptr<Ui::Text::CustomEmoji> _custom;
	EmojiPtr _emoji = nullptr;
	Ui::Text::String _marked;
	int _titleWidth = 0;
	bool _dropdown = false;
	bool _selected = false;

};

namespace {

constexpr auto kSaveShownDuration = crl::time(150);

constexpr auto kCommonLanguages = std::array{
	QLocale::English,
	QLocale::Russian,
	QLocale::Spanish,
	QLocale::Persian,
	QLocale::Arabic,
	QLocale::French,
	QLocale::German,
	QLocale::Chinese,
};

[[nodiscard]] int PillTitleLeft(bool emoji) {
	const auto &padding = st::newsInterestsPillPadding;
	return emoji
		? (padding.left() + st::emojiSize + st::newsInterestsPillEmojiSkip)
		: padding.right();
}

[[nodiscard]] int PillDropdownWidth() {
	const auto &dropdown = st::giftBoxResaleTabsDropdown;
	return dropdown.padding.left()
		+ dropdown.icon.width()
		+ dropdown.padding.right();
}

[[nodiscard]] int LayoutPills(
		const std::vector<base::unique_qptr<NewsPill>> &pills,
		int newWidth) {
	const auto height = st::newsInterestsPillHeight;
	const auto skip = st::newsInterestsPillSkip;
	const auto pillWidth = [&](const base::unique_qptr<NewsPill> &pill) {
		return std::min(pill->naturalWidth(), newWidth);
	};
	auto y = 0;
	for (auto from = begin(pills); from != end(pills);) {
		auto till = from;
		auto taken = 0;
		for (; till != end(pills); ++till) {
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
	return pills.empty() ? 0 : (y - skip);
}

[[nodiscard]] not_null<Ui::RpWidget*> CreateArchiveButtons(
		not_null<Ui::RpWidget*> parent,
		Fn<void(bool include)> answer) {
	const auto result = Ui::CreateChild<Ui::RpWidget>(parent.get());
	const auto yes = Ui::CreateChild<Ui::RoundButton>(
		result,
		tr::lng_box_yes(),
		st::newsSourcesYes);
	const auto no = Ui::CreateChild<Ui::RoundButton>(
		result,
		tr::lng_box_no(),
		st::newsSourcesNo);
	yes->setClickedCallback([=] { answer(true); });
	no->setClickedCallback([=] { answer(false); });
	result->resize(0, yes->height());
	result->widthValue(
	) | rpl::on_next([=](int width) {
		const auto skip = st::newsSourcesButtonSkip;
		const auto left = (width - yes->width() - skip - no->width()) / 2;
		yes->moveToLeft(left, 0, width);
		no->moveToLeft(left + yes->width() + skip, 0, width);
	}, result->lifetime());
	return result;
}

} // namespace

QString NewsLanguageName(const QString &code) {
	const auto id = Api::NewsLanguageId(code);
	return (id && Api::NewsLanguageCode(*id) == code)
		? Ui::LanguageName(*id)
		: code;
}

bool NewsFolderShown(
		const Data::ChatFilter &filter,
		const base::flat_set<int> &saved) {
	const auto id = filter.id();
	return id && (filter.chosenChatsOnly() || saved.contains(id));
}

NewsPill::NewsPill(
	QWidget *parent,
	const Api::NewsInterestCategory &category,
	not_null<Main::Session*> session,
	Fn<bool()> paused)
: RippleButton(parent, st::newsInterestsPillRipple)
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
	init();
}

NewsPill::NewsPill(QWidget *parent, const QString &title, bool dropdown)
: RippleButton(parent, st::newsInterestsPillRipple)
, _title(title)
, _titleWidth(st::newsInterestsPillFont->width(_title))
, _dropdown(dropdown) {
	init();
}

NewsPill::NewsPill(
	QWidget *parent,
	const Data::ChatFilterTitle &title,
	not_null<Main::Session*> session,
	Fn<bool()> paused)
: RippleButton(parent, st::newsInterestsPillRipple)
, _title(title.text.text)
, _paused(std::move(paused)) {
	_marked.setMarkedText(
		st::semiboldTextStyle,
		title.text,
		kMarkupTextOptions,
		Core::TextContext({
			.session = session,
			.repaint = [=] { update(); },
			.customEmojiLoopLimit = title.isStatic ? -1 : 0,
		}));
	_titleWidth = _marked.maxWidth();
	init();
}

void NewsPill::init() {
	setCursor(style::cur_pointer);
	setAccessibleName(_title);
	setNaturalWidth(PillTitleLeft(_custom || _emoji)
		+ _titleWidth
		+ (_dropdown ? PillDropdownWidth() : 0)
		+ st::newsInterestsPillPadding.right());
	resize(naturalWidth(), st::newsInterestsPillHeight);
}

void NewsPill::setSelected(bool selected) {
	if (_selected == selected) {
		return;
	}
	_selected = selected;
	accessibilityStateChanged({ .checked = true });
	update();
}

QAccessible::Role NewsPill::accessibilityRole() {
	return _dropdown
		? RippleButton::accessibilityRole()
		: QAccessible::CheckBox;
}

Ui::AccessibilityState NewsPill::accessibilityState() const {
	return _dropdown
		? RippleButton::accessibilityState()
		: Ui::AccessibilityState{ .checkable = true, .checked = _selected };
}

void NewsPill::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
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
	const auto available = width()
		- titleLeft
		- (_dropdown ? PillDropdownWidth() : 0)
		- padding.right();
	const auto titleTop = (height() - font->height) / 2;
	p.setPen(fg);
	if (!_marked.isEmpty()) {
		auto palette = st::defaultTextPalette;
		if (_selected) {
			palette.spoilerFg = fg;
		}
		_marked.draw(p, {
			.position = QPoint(titleLeft, titleTop),
			.outerWidth = width(),
			.availableWidth = available,
			.palette = &palette,
			.spoiler = Ui::Text::DefaultSpoilerCache(),
			.now = crl::now(),
			.pausedEmoji = _paused(),
			.pausedSpoiler = true,
			.elisionLines = 1,
		});
	} else {
		p.setFont(font);
		Ui::DrawTextLeft(
			p,
			titleLeft,
			titleTop,
			width(),
			((_titleWidth > available)
				? font->elided(_title, available)
				: _title));
	}
	if (_dropdown) {
		const auto &dropdown = st::giftBoxResaleTabsDropdown;
		const auto arrowLeft = titleLeft
			+ std::min(_titleWidth, available)
			+ dropdown.padding.left();
		dropdown.icon.paint(
			p,
			arrowLeft,
			(height() - dropdown.icon.height()) / 2,
			width());
	}
}

QImage NewsPill::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(size(), height() / 2);
}

NewsInterestsSelector::NewsInterestsSelector(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	ChatHelpers::PauseReason pauseReason,
	not_null<rpl::variable<base::flat_set<int>>*> selected)
: RpWidget(parent)
, _controller(controller)
, _pauseReason(pauseReason)
, _selected(selected) {
	_selected->changes(
	) | rpl::on_next([=] {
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
			auto pill = base::make_unique_q<NewsPill>(
				this,
				category,
				session,
				paused);
			const auto id = category.id;
			pill->setClickedCallback([=] {
				auto selected = _selected->current();
				if (!selected.remove(id)) {
					selected.emplace(id);
				}
				*_selected = std::move(selected);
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
	const auto &selected = _selected->current();
	for (auto i = 0, count = int(_pills.size()); i != count; ++i) {
		_pills[i]->setSelected(selected.contains(_categories[i].id));
	}
}

int NewsInterestsSelector::resizeGetHeight(int newWidth) {
	return LayoutPills(_pills, newWidth);
}

NewsLanguagesSelector::NewsLanguagesSelector(
	QWidget *parent,
	not_null<rpl::variable<base::flat_set<QString>>*> selected,
	Fn<void()> more)
: RpWidget(parent)
, _selected(selected) {
	auto pill = base::make_unique_q<NewsPill>(
		this,
		tr::lng_profile_action_short_more(tr::now),
		true);
	pill->setClickedCallback(std::move(more));
	pill->show();
	_pills.push_back(std::move(pill));

	for (const auto language : kCommonLanguages) {
		addPill(Api::NewsLanguageCode(LanguageId{ language }));
	}
	setupSelection();
}

NewsLanguagesSelector::NewsLanguagesSelector(
	QWidget *parent,
	not_null<rpl::variable<base::flat_set<QString>>*> selected,
	const std::vector<QString> &codes)
: RpWidget(parent)
, _selected(selected) {
	for (const auto &code : codes) {
		addPill(code);
	}
	setupSelection();
}

NewsLanguagesSelector::~NewsLanguagesSelector() = default;

void NewsLanguagesSelector::setupSelection() {
	_selected->value(
	) | rpl::on_next([=](const base::flat_set<QString> &codes) {
		const auto was = _codes.size();
		for (const auto &code : codes) {
			if (!ranges::contains(_codes, code)) {
				addPill(code);
			}
		}
		for (auto i = 0, count = int(_codes.size()); i != count; ++i) {
			_pills[i]->setSelected(codes.contains(_codes[i]));
		}
		if (_codes.size() != was && width() > 0) {
			resizeToWidth(width());
		}
	}, lifetime());
}

void NewsLanguagesSelector::addPill(const QString &code) {
	auto pill = base::make_unique_q<NewsPill>(
		this,
		NewsLanguageName(code),
		false);
	pill->setClickedCallback([=] {
		auto selected = _selected->current();
		if (!selected.remove(code)) {
			selected.emplace(code);
		}
		*_selected = std::move(selected);
	});
	pill->show();
	_pills.insert(begin(_pills) + _codes.size(), std::move(pill));
	_codes.push_back(code);
}

int NewsLanguagesSelector::resizeGetHeight(int newWidth) {
	return LayoutPills(_pills, newWidth);
}

NewsFoldersSelector::NewsFoldersSelector(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	ChatHelpers::PauseReason pauseReason,
	not_null<rpl::variable<base::flat_set<int>>*> selected)
: RpWidget(parent)
, _controller(controller)
, _pauseReason(pauseReason)
, _selected(selected) {
	_selected->changes(
	) | rpl::on_next([=] {
		applySelected();
	}, lifetime());

	rpl::merge(
		_controller->gifPauseLevelChanged(),
		PowerSaving::Changes()
	) | rpl::on_next([=] {
		for (const auto &pill : _pills) {
			pill->update();
		}
	}, lifetime());
}

NewsFoldersSelector::~NewsFoldersSelector() = default;

void NewsFoldersSelector::refresh(const base::flat_set<int> &saved) {
	const auto session = &_controller->session();
	const auto paused = [=] {
		return _controller->isGifPausedAtLeastFor(_pauseReason)
			|| PowerSaving::On(PowerSaving::kEmojiChat);
	};
	_pills.clear();
	_ids.clear();
	for (const auto &filter : session->data().chatsFilters().list()) {
		if (!NewsFolderShown(filter, saved)) {
			continue;
		}
		const auto id = filter.id();
		auto pill = base::make_unique_q<NewsPill>(
			this,
			filter.title(),
			session,
			paused);
		pill->setClickedCallback([=] {
			auto selected = _selected->current();
			if (!selected.remove(id)) {
				selected.emplace(id);
			}
			*_selected = std::move(selected);
		});
		pill->show();
		_pills.push_back(std::move(pill));
		_ids.push_back(id);
	}
	applySelected();
	if (width() > 0) {
		resizeToWidth(width());
	}
}

const std::vector<int> &NewsFoldersSelector::ids() const {
	return _ids;
}

void NewsFoldersSelector::applySelected() {
	const auto &selected = _selected->current();
	for (auto i = 0, count = int(_ids.size()); i != count; ++i) {
		_pills[i]->setSelected(selected.contains(_ids[i]));
	}
}

int NewsFoldersSelector::resizeGetHeight(int newWidth) {
	return LayoutPills(_pills, newWidth);
}

NewsSettingsBlock::NewsSettingsBlock(QWidget *parent)
: RpWidget(parent) {
	setAttribute(Qt::WA_OpaquePaintEvent);
	setCursor(style::cur_default);
}

void NewsSettingsBlock::setSeparator(bool separator) {
	if (_separator == separator) {
		return;
	}
	_separator = separator;
	update();
}

rpl::producer<> NewsSettingsBlock::layoutChanges() const {
	return _layoutChanges.events();
}

void NewsSettingsBlock::setHeading(rpl::producer<QString> text) {
	_headingLifetime = std::move(
		text
	) | rpl::on_next([=](const QString &value) {
		if (_label) {
			_label->setText(value);
		} else {
			_heading = value;
		}
		refreshLayout();
	});
}

void NewsSettingsBlock::setWrappedHeading(rpl::producer<QString> text) {
	if (!_label) {
		_label = Ui::CreateChild<Ui::FlatLabel>(
			this,
			st::newsTranslateOfferHeading);
		_label->setAttribute(Qt::WA_TransparentForMouseEvents);
		_label->show();
	}
	setHeading(std::move(text));
}

void NewsSettingsBlock::refreshLayout() {
	if (width() > 0) {
		resizeToWidth(width());
	}
	update();
	_layoutChanges.fire({});
}

int NewsSettingsBlock::resizeGetHeight(int newWidth) {
	const auto &padding = st::newsRowPadding;
	const auto available = std::max(
		newWidth - padding.left() - padding.right(),
		0);
	auto lines = st::newsInterestsHeadingFont->height;
	if (_label) {
		_label->resizeToWidth(available);
		lines = _label->height();
	}
	const auto band = std::max(Ui::NewsRowHeaderHeight(), lines);
	_headingTop = padding.top() + (band - lines) / 2;
	if (_label) {
		_label->moveToLeft(padding.left(), _headingTop, newWidth);
	}
	const auto top = padding.top() + band + padding.top();
	return top
		+ resizeContent(padding.left(), top, available, newWidth)
		+ padding.bottom();
}

void NewsSettingsBlock::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::dialogsBg);

	const auto &padding = st::newsRowPadding;
	if (!_label) {
		const auto &font = st::newsInterestsHeadingFont;
		const auto available = std::max(
			width() - padding.left() - padding.right(),
			0);
		const auto heading = font->elided(_heading, available);
		const auto headingWidth = font->width(heading);
		p.setPen(st::dialogsNameFg);
		p.setFont(font);
		Ui::DrawTextLeft(
			p,
			padding.left() + (available - headingWidth) / 2,
			_headingTop,
			width(),
			heading,
			headingWidth);
	}
	if (_separator) {
		Ui::PaintNewsSeparator(p, padding.left(), height(), width());
	}
}

NewsInterestsBlock::NewsInterestsBlock(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: NewsSettingsBlock(parent)
, _selector(Ui::CreateChild<NewsInterestsSelector>(
	this,
	controller,
	Window::GifPauseReason::Any,
	&_chosen)) {
	setHeading(tr::lng_news_interests_heading());

	_selector->layoutChanges(
	) | rpl::on_next([=] {
		refreshLayout();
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

const base::flat_set<int> &NewsInterestsBlock::chosen() const {
	return _chosen.current();
}

rpl::producer<int> NewsInterestsBlock::chosenCountValue() const {
	return _chosen.value() | rpl::map([](const base::flat_set<int> &ids) {
		return int(ids.size());
	});
}

int NewsInterestsBlock::resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) {
	_selector->resizeToWidth(available);
	_selector->moveToLeft(left, top, outerWidth);
	return _selector->height();
}

NewsTranslationBlock::NewsTranslationBlock(QWidget *parent)
: NewsSettingsBlock(parent)
, _target(Core::App().settings().translateTo().twoLetterCode())
, _accept(Ui::CreateChild<Ui::RoundButton>(
	this,
	tr::lng_context_translate(),
	st::newsTranslateOfferAccept))
, _notNow(Ui::CreateChild<Ui::RoundButton>(
	this,
	tr::lng_export_suggest_cancel(),
	st::newsTranslateOfferNotNow)) {
	_accept->setClickedCallback([=] {
		crl::on_main(this, [=] {
			_translateRequests.fire({});
		});
	});
	_notNow->setClickedCallback([=] {
		crl::on_main(this, [=] {
			_notNowRequests.fire({});
		});
	});

	rpl::merge(
		_accept->naturalWidthValue(),
		_notNow->naturalWidthValue()
	) | rpl::on_next([=] {
		refreshLayout();
	}, lifetime());

	setWrappedHeading(tr::lng_news_translate_offer(
		lt_language,
		rpl::single(NewsLanguageName(_target))));
}

const QString &NewsTranslationBlock::target() const {
	return _target;
}

rpl::producer<> NewsTranslationBlock::translateRequests() const {
	return _translateRequests.events();
}

rpl::producer<> NewsTranslationBlock::notNowRequests() const {
	return _notNowRequests.events();
}

void NewsTranslationBlock::showLanguages(const std::vector<QString> &codes) {
	_accept->hide();
	_notNow->hide();
	_languages = Ui::CreateChild<NewsLanguagesSelector>(
		this,
		&_chosen,
		codes);
	_languages->show();
	setWrappedHeading(tr::lng_news_settings_translate_skip());
}

bool NewsTranslationBlock::languagesShown() const {
	return (_languages != nullptr);
}

const base::flat_set<QString> &NewsTranslationBlock::chosen() const {
	return _chosen.current();
}

int NewsTranslationBlock::resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) {
	if (_languages) {
		_languages->resizeToWidth(available);
		_languages->moveToLeft(left, top, outerWidth);
		return _languages->height();
	}
	const auto skip = st::newsInterestsPillSkip;
	const auto both = std::max(available - skip, 0);
	auto first = _accept->naturalWidth();
	auto second = _notNow->naturalWidth();
	if (first + second > both) {
		first = std::min(first, std::max(both / 2, both - second));
		second = std::min(second, both - first);
	}
	_accept->resizeToWidth(first);
	_notNow->resizeToWidth(second);
	const auto x = left + (available - first - skip - second) / 2;
	_accept->moveToLeft(x, top, outerWidth);
	_notNow->moveToLeft(x + first + skip, top, outerWidth);
	return _accept->height();
}

NewsSourcesBlock::NewsSourcesBlock(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	int archived,
	Fn<void(bool include)> answer)
: NewsSettingsBlock(parent) {
	if (archived > 0) {
		_content = CreateArchiveButtons(this, std::move(answer));
		setHeading(tr::lng_news_sources_archive(
			lt_count,
			rpl::single(archived) | tr::to_count()));
		return;
	}
	const auto selector = Ui::CreateChild<NewsFoldersSelector>(
		this,
		controller,
		Window::GifPauseReason::Any,
		&_chosen);
	selector->refresh({});
	_content = selector;
	setHeading(tr::lng_news_sources_folders());

	controller->session().data().chatsFilters().changed(
	) | rpl::on_next([=] {
		selector->refresh({});
		auto chosen = base::flat_set<int>();
		for (const auto id : selector->ids()) {
			if (_chosen.current().contains(id)) {
				chosen.emplace(id);
			}
		}
		_chosen = std::move(chosen);
		refreshLayout();
	}, lifetime());
}

const base::flat_set<int> &NewsSourcesBlock::chosen() const {
	return _chosen.current();
}

rpl::producer<int> NewsSourcesBlock::chosenCountValue() const {
	return _chosen.value() | rpl::map([](const base::flat_set<int> &ids) {
		return int(ids.size());
	});
}

int NewsSourcesBlock::resizeContent(
		int left,
		int top,
		int available,
		int outerWidth) {
	_content->resizeToWidth(available);
	_content->moveToLeft(left, top, outerWidth);
	return _content->height();
}

NewsInterestsSaveButton::NewsInterestsSaveButton(
	not_null<Ui::RpWidget*> parent,
	rpl::producer<std::optional<int>> state)
: RippleButton(parent, st::newsInterestsSaveRipple)
, _parent(parent) {
	hide();
	setCursor(style::cur_pointer);

	rpl::combine(
		std::move(state),
		tr::lng_news_interests_save(),
		tr::lng_settings_save()
	) | rpl::on_next([=](
			std::optional<int> value,
			const QString &interests,
			const QString &save) {
		setState(value, (value.value_or(0) > 0) ? interests : save);
	}, lifetime());

	_parent->sizeValue(
	) | rpl::on_next([=] {
		updateSize();
	}, lifetime());
}

void NewsInterestsSaveButton::setState(
		std::optional<int> state,
		const QString &text) {
	const auto shown = state.has_value();
	if (shown) {
		const auto count = *state;
		_text = text;
		_textWidth = st::newsInterestsSaveFont->width(_text);
		_countText = (count > 0) ? QString::number(count) : QString();
		_countWidth = st::newsInterestsSaveBadgeFont->width(_countText);
		setAccessibleName(_text);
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
	return _countText.isEmpty()
		? 0
		: std::max(
			_countWidth + 2 * st::newsInterestsSaveBadgePadding,
			st::newsInterestsSaveBadgeSize);
}

void NewsInterestsSaveButton::updateSize() {
	const auto &row = st::newsRowPadding;
	const auto badge = badgeWidth();
	const auto natural = 2 * st::newsInterestsSavePadding
		+ _textWidth
		+ (badge ? st::newsInterestsSaveBadgeSkip : 0)
		+ badge;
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
	auto p = QPainter(this);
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
	const auto skip = badge ? st::newsInterestsSaveBadgeSkip : 0;
	const auto available = std::max(width() - 2 * padding - skip - badge, 0);
	const auto &font = st::newsInterestsSaveFont;
	p.setPen(st::newsInterestsSaveFg);
	p.setFont(font);
	Ui::DrawTextLeft(
		p,
		padding,
		(height() - font->height) / 2,
		width(),
		(_textWidth > available) ? font->elided(_text, available) : _text);
	if (!badge) {
		return;
	}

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

} // namespace Dialogs

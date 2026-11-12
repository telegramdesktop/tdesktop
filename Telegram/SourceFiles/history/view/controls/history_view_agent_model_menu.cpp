/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_agent_model_menu.h"

#include "api/api_agent_providers.h"
#include "apiwrap.h"
#include "base/timer.h"
#include "base/weak_qptr.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_session.h"
#include "history/view/controls/history_view_agent_model.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/effects/animations.h"
#include "ui/effects/radial_animation.h"
#include "ui/platform/ui_platform_utility.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/text/text_options.h"
#include "ui/widgets/menu/menu_item_base.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/multi_select.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_media_player.h"
#include "styles/style_widgets.h"

#include <QtGui/QAccessible>
#include <QtGui/QCursor>
#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>

namespace HistoryView::Controls {
namespace {

constexpr auto kSearchRequestDelay = crl::time(900);

struct Placement {
	int left = 0;
	int bottom = 0;
	int available = 0;
};

[[nodiscard]] int SeparatorHeight() {
	const auto &st = st::historyAgentModelMenu.menu.separator;
	return st.padding.top() + st.width + st.padding.bottom();
}

void PaintSeparator(QPainter &p, int top, int width) {
	const auto &st = st::historyAgentModelMenu.menu.separator;
	p.fillRect(
		st.padding.left(),
		top + st.padding.top(),
		width - st.padding.left() - st.padding.right(),
		st.width,
		st.fg);
}

[[nodiscard]] int RowHeight() {
	const auto &padding = st::historyAgentModelMenuRowPadding;
	return padding.top()
		+ st::historyAgentModelMenu.menu.itemStyle.font->height
		+ st::historyAgentModelMenuDescription.font->height
		+ padding.bottom();
}

[[nodiscard]] int LabelLineHeight(const style::FlatLabel &st) {
	return std::max(st.style.lineHeight, st.style.font->height);
}

[[nodiscard]] int EffortLineHeight() {
	return std::max(
		LabelLineHeight(st::defaultFlatLabel),
		LabelLineHeight(st::historyAgentModelMenuEffortValue));
}

[[nodiscard]] int EffortIndex(Api::AgentEffort effort) {
	const auto shown = (effort == Api::AgentEffort::Unknown)
		? Api::AgentEffort::Medium
		: effort;
	return int(ranges::find(Api::kAgentEfforts, shown)
		- begin(Api::kAgentEfforts));
}

[[nodiscard]] QString ModelName(const Api::AgentModel &model) {
	return model.name.isEmpty() ? model.id : model.name;
}

[[nodiscard]] bool Matches(
		const Api::AgentModel &model,
		const QString &query) {
	return model.name.contains(query, Qt::CaseInsensitive)
		|| model.id.contains(query, Qt::CaseInsensitive);
}

[[nodiscard]] QString FailureText(Api::AgentError reason) {
	using Error = Api::AgentError;
	struct Phrase {
		Error reason = Error::Other;
		tr::phrase<> phrase;
	};
	static constexpr auto kPhrases = std::array{
		Phrase{ Error::ModelInvalid, tr::lng_agent_model_invalid },
		Phrase{ Error::EffortInvalid, tr::lng_agent_effort_invalid },
		Phrase{ Error::ProviderInvalid, tr::lng_agent_provider_invalid },
		Phrase{ Error::KeyMissing, tr::lng_agent_key_missing },
	};
	for (const auto &entry : kPhrases) {
		if (entry.reason == reason) {
			return entry.phrase(tr::now);
		}
	}
	return QString();
}

[[nodiscard]] rpl::producer<QString> SearchPlaceholder(
		rpl::producer<int> count) {
	return std::move(count) | rpl::map([](int count) {
		return (count > 0)
			? tr::lng_agent_models_search_count(
				lt_count,
				rpl::single(count) | tr::to_count())
			: tr::lng_agent_models_search();
	}) | rpl::flatten_latest();
}

[[nodiscard]] std::optional<Placement> ComputePlacement(
		not_null<QWidget*> anchor,
		int gap,
		int width) {
	const auto window = anchor->window();
	const auto rect = QRect(anchor->mapToGlobal(QPoint()), anchor->size());
	auto bounds = QRect(window->mapToGlobal(QPoint()), window->size());
	const auto found = QGuiApplication::screenAt(rect.center());
	if (const auto screen = found ? found : window->screen()) {
		bounds = bounds.intersected(screen->availableGeometry());
	}
	const auto left = bounds.x() + gap;
	const auto right = bounds.x() + bounds.width() - gap;
	if (right - left < width) {
		return std::nullopt;
	}
	const auto bottom = std::min(
		rect.y(),
		bounds.y() + bounds.height()) - gap;
	const auto wanted = style::RightToLeft()
		? (rect.x() + rect.width() - width)
		: rect.x();
	return Placement{
		.left = std::clamp(wanted, left, right - width),
		.bottom = bottom,
		.available = bottom - (bounds.y() + gap),
	};
}

class ModelsList final : public Ui::RpWidget {
public:
	ModelsList(QWidget *parent, not_null<Main::Session*> session);

	void setRows(const std::vector<Api::AgentModel> &models);
	void setActive(const QString &id);
	void setLoading(bool loading);
	void setChosenCallback(Fn<void(QString)> callback);

	QAccessible::Role accessibilityRole() override;
	QAccessible::Role accessibilityChildRole() const override;
	int accessibilityChildCount() const override;
	QString accessibilityChildName(int index) const override;
	QString accessibilityChildDescription(int index) const override;
	QAccessible::State accessibilityChildState(int index) const override;
	QRect accessibilityChildRect(int index) const override;

protected:
	int resizeGetHeight(int newWidth) override;
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Entry {
		Api::AgentModel model;
		Ui::Text::String name;
		Ui::Text::String description;
		std::unique_ptr<Ui::Text::CustomEmoji> icon;
		int index = -1;
		bool painted = false;
	};

	void refreshEntry(not_null<Entry*> entry, const Api::AgentModel &model);
	[[nodiscard]] bool validIndex(int index) const;
	[[nodiscard]] bool rowVisible(int index) const;
	[[nodiscard]] int indexOf(const QString &id) const;
	[[nodiscard]] int rowAt(QPoint point) const;
	void updateSelected(QPoint point);
	void setSelected(int index);
	void repaintRow(int index);
	void repaintEntry(not_null<const Entry*> entry);
	void repaintLoading();
	void unloadNotSeenIcons();
	void paintRow(QPainter &p, Entry &entry, int top, bool selected);

	const not_null<Main::Session*> _session;
	const int _rowHeight = 0;
	base::flat_map<QString, std::unique_ptr<Entry>> _entries;
	std::vector<not_null<Entry*>> _rows;
	std::vector<not_null<Entry*>> _painted;
	QString _activeId;
	QString _pressedId;
	Fn<void(QString)> _chosen;
	Ui::InfiniteRadialAnimation _loadingAnimation;
	int _selected = -1;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	bool _loading = false;
	bool _mouseInside = false;

};

class EffortSection final : public Ui::RpWidget {
public:
	explicit EffortSection(QWidget *parent);

	void setEffort(Api::AgentEffort effort);
	void setSettledCallback(Fn<void(Api::AgentEffort)> callback);

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	void preview(Api::AgentEffort effort);
	void settle(Api::AgentEffort effort);
	void applyEffort();
	void refreshLabels(int width);
	void refreshDividers();

	const not_null<Ui::FlatLabel*> _title;
	const not_null<Ui::FlatLabel*> _value;
	const not_null<Ui::MediaSlider*> _slider;
	Fn<void(Api::AgentEffort)> _settled;
	Api::AgentEffort _effort = Api::AgentEffort::Unknown;
	std::optional<Api::AgentEffort> _preview;

};

class MenuContent final : public Ui::Menu::ItemBase {
public:
	MenuContent(
		not_null<Ui::Menu::Menu*> parent,
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<ChatHelpers::Show> show,
		int height);
	~MenuContent();

	[[nodiscard]] bool isEnabled() const override;
	[[nodiscard]] bool fits() const;
	void start();

private:
	struct Paging {
		QString offset;
		rpl::lifetime request;
		bool started = false;
		bool loading = false;
		bool failed = false;
		bool complete = false;
	};

	int contentHeight() const override;
	void paintEvent(QPaintEvent *e) override;

	static void HandleFailure(
		not_null<Api::AgentProviders*> agent,
		const std::shared_ptr<ChatHelpers::Show> &show,
		base::weak_qptr<MenuContent> weak,
		Api::AgentError reason,
		const MTP::Error &error,
		bool fallback);

	template <typename Callback>
	void quietly(Callback &&callback);

	void setupSearch();
	void setupList();
	void setupClosing();
	void setupFocus();
	void applySettings(const Api::AgentSettings &settings);
	void queryChanged(const QString &query);
	void startQuery();
	void resetQuery();
	[[nodiscard]] Paging *activePaging();
	void requestPage(not_null<Paging*> paging);
	void pageReceived(not_null<Paging*> paging, Api::AgentModelsPage &&page);
	void pageFailed(
		not_null<Paging*> paging,
		const Api::AgentFailure &failure);
	void merge(
		std::vector<Api::AgentModel> &&models,
		std::vector<QString> &order,
		base::flat_set<QString> &ids);
	void schedulePreload();
	void checkPreload(bool gesture);
	void choose(const QString &id);
	void settleEffort(Api::AgentEffort effort);
	void effortFinished(uint64 request);
	void syncEffort();
	[[nodiscard]] Api::AgentEffort currentEffort() const;
	[[nodiscard]] Api::AgentProviders::Fail mutationFail(
		Fn<void()> finished);
	void refreshRows();
	void refreshLoading();
	void updateGeometries();
	[[nodiscard]] int searchBlockHeight() const;
	void focusSearch();
	void stop();
	void close();

	const not_null<Ui::PopupMenu*> _menu;
	const std::shared_ptr<ChatHelpers::Show> _show;
	const not_null<Api::AgentProviders*> _agent;
	const QString _provider;
	const int _height = 0;
	rpl::variable<int> _knownCount;
	base::flat_map<QString, Api::AgentModel> _known;
	std::vector<QString> _order;
	std::vector<QString> _catalog;
	base::flat_set<QString> _catalogIds;
	std::vector<QString> _hits;
	base::flat_set<QString> _hitIds;
	QString _query;
	Paging _catalogPaging;
	Paging _queryPaging;
	base::Timer _queryTimer;
	std::optional<Api::AgentEffort> _pendingEffort;
	uint64 _effortRequest = 0;
	int _catalogScrollTop = 0;
	bool _quiet = false;
	bool _closed = false;
	rpl::lifetime _settingsLifetime;
	const not_null<Ui::MultiSelect*> _search;
	const not_null<Ui::ScrollArea*> _scroll;
	const not_null<ModelsList*> _list;
	const not_null<EffortSection*> _effort;

};

ModelsList::ModelsList(QWidget *parent, not_null<Main::Session*> session)
: RpWidget(parent)
, _session(session)
, _rowHeight(RowHeight())
, _loadingAnimation(
	[=] { repaintLoading(); },
	st::historyAgentModelMenuLoading) {
	setMouseTracking(true);
	setAttribute(Qt::WA_OpaquePaintEvent);
}

void ModelsList::setRows(const std::vector<Api::AgentModel> &models) {
	auto changed = (models.size() != _rows.size());
	auto rows = std::vector<not_null<Entry*>>();
	rows.reserve(models.size());
	for (const auto &model : models) {
		auto &entry = _entries[model.id];
		if (!entry) {
			entry = std::make_unique<Entry>();
			refreshEntry(entry.get(), model);
		} else if (entry->model != model) {
			refreshEntry(entry.get(), model);
			changed = true;
		}
		const auto raw = not_null<Entry*>(entry.get());
		if (!changed && _rows[rows.size()] != raw) {
			changed = true;
		}
		rows.push_back(raw);
	}
	if (!changed) {
		return;
	}
	for (const auto &entry : _rows) {
		entry->index = -1;
	}
	_rows = std::move(rows);
	for (auto index = 0, count = int(_rows.size()); index != count; ++index) {
		_rows[index]->index = index;
	}
	unloadNotSeenIcons();
	_pressedId = QString();
	_selected = -1;
	resizeToWidth(width());
	if (_mouseInside) {
		updateSelected(mapFromGlobal(QCursor::pos()));
	}
	update();
	auto event = QAccessibleEvent(this, QAccessible::ObjectReorder);
	QAccessible::updateAccessibility(&event);
}

void ModelsList::setActive(const QString &id) {
	if (_activeId == id) {
		return;
	}
	const auto was = indexOf(_activeId);
	_activeId = id;
	const auto now = indexOf(_activeId);
	for (const auto index : { was, now }) {
		if (index >= 0) {
			repaintRow(index);
			accessibilityChildSelectionChanged(index);
		}
	}
}

void ModelsList::setLoading(bool loading) {
	if (_loading == loading) {
		return;
	}
	_loading = loading;
	if (_loading) {
		_loadingAnimation.start();
	} else {
		_loadingAnimation.stop(anim::type::instant);
	}
	resizeToWidth(width());
	repaintLoading();
}

void ModelsList::setChosenCallback(Fn<void(QString)> callback) {
	_chosen = std::move(callback);
}

QAccessible::Role ModelsList::accessibilityRole() {
	return QAccessible::Role::List;
}

QAccessible::Role ModelsList::accessibilityChildRole() const {
	return QAccessible::Role::ListItem;
}

int ModelsList::accessibilityChildCount() const {
	return int(_rows.size());
}

QString ModelsList::accessibilityChildName(int index) const {
	return validIndex(index) ? _rows[index]->name.toString() : QString();
}

QString ModelsList::accessibilityChildDescription(int index) const {
	return validIndex(index)
		? _rows[index]->model.description
		: QString();
}

QAccessible::State ModelsList::accessibilityChildState(int index) const {
	auto result = QAccessible::State();
	if (validIndex(index)) {
		result.selectable = true;
		result.selected = (_rows[index]->model.id == _activeId);
	}
	return result;
}

QRect ModelsList::accessibilityChildRect(int index) const {
	return validIndex(index)
		? QRect(0, index * _rowHeight, width(), _rowHeight)
		: QRect();
}

int ModelsList::resizeGetHeight(int newWidth) {
	return (int(_rows.size()) + (_loading ? 1 : 0)) * _rowHeight;
}

void ModelsList::visibleTopBottomUpdated(int visibleTop, int visibleBottom) {
	_visibleTop = visibleTop;
	_visibleBottom = visibleBottom;
	unloadNotSeenIcons();
	if (_mouseInside) {
		updateSelected(mapFromGlobal(QCursor::pos()));
	}
}

void ModelsList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::historyAgentModelMenu.menu.itemBg);
	const auto count = int(_rows.size());
	const auto from = std::max(clip.y() / _rowHeight, 0);
	const auto till = std::min(
		(clip.y() + clip.height() + _rowHeight - 1) / _rowHeight,
		count);
	for (auto index = from; index < till; ++index) {
		paintRow(p, *_rows[index], index * _rowHeight, index == _selected);
	}
	if (_loading) {
		const auto top = count * _rowHeight;
		const auto size = st::historyAgentModelMenuLoading.size;
		_loadingAnimation.draw(
			p,
			QPoint(
				(width() - size.width()) / 2,
				top + (_rowHeight - size.height()) / 2),
			width());
	}
}

void ModelsList::paintRow(
		QPainter &p,
		Entry &entry,
		int top,
		bool selected) {
	const auto &st = st::historyAgentModelMenu.menu;
	const auto &padding = st::historyAgentModelMenuRowPadding;
	const auto outer = width();
	if (selected) {
		p.fillRect(0, top, outer, _rowHeight, st.itemBgOver);
	}
	auto left = padding.left();
	if (const auto icon = entry.icon.get()) {
		const auto size = Ui::Text::AdjustCustomEmojiSize(st::emojiSize);
		const auto position = style::rtlrect(
			st::historyAgentModelMenuIconLeft,
			top + (_rowHeight - size) / 2,
			size,
			size,
			outer).topLeft();
		if (!entry.painted) {
			entry.painted = true;
			_painted.push_back(&entry);
		}
		icon->paint(p, {
			.textColor = (selected ? st.itemFgOver : st.itemFg)->c,
			.now = crl::now(),
			.position = position,
		});
		left = st::historyAgentModelMenuIconTextLeft;
	}
	const auto available = outer - left - padding.right();
	const auto nameHeight = st.itemStyle.font->height;
	const auto nameTop = entry.description.isEmpty()
		? (top + (_rowHeight - nameHeight) / 2)
		: (top + padding.top());
	p.setPen(selected ? st.itemFgOver : st.itemFg);
	entry.name.draw(p, {
		.position = QPoint(left, nameTop),
		.outerWidth = outer,
		.availableWidth = available,
		.elisionLines = 1,
	});
	if (!entry.description.isEmpty()) {
		p.setPen(selected ? st.itemFgShortcutOver : st.itemFgShortcut);
		entry.description.draw(p, {
			.position = QPoint(left, nameTop + nameHeight),
			.outerWidth = outer,
			.availableWidth = available,
			.elisionLines = 1,
		});
	}
	if (entry.model.id == _activeId) {
		const auto &check = st::mediaPlayerMenuCheck;
		check.paint(
			p,
			outer - st::historyAgentModelMenuCheckSkip - check.width(),
			top + (_rowHeight - check.height()) / 2,
			outer);
	}
}

void ModelsList::mouseMoveEvent(QMouseEvent *e) {
	_mouseInside = true;
	updateSelected(e->pos());
}

void ModelsList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_mouseInside = true;
	updateSelected(e->pos());
	_pressedId = (_selected >= 0) ? _rows[_selected]->model.id : QString();
}

void ModelsList::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pressed = base::take(_pressedId);
	updateSelected(e->pos());
	if (pressed.isEmpty()
		|| _selected < 0
		|| _rows[_selected]->model.id != pressed
		|| !_chosen) {
		return;
	}
	_chosen(pressed);
}

void ModelsList::leaveEventHook(QEvent *e) {
	_mouseInside = false;
	setSelected(-1);
}

void ModelsList::refreshEntry(
		not_null<Entry*> entry,
		const Api::AgentModel &model) {
	const auto iconId = model.iconEmojiId;
	if (entry->model.iconEmojiId != iconId || (iconId && !entry->icon)) {
		entry->painted = false;
		entry->icon = iconId
			? _session->data().customEmojiManager().create(
				iconId,
				[=] { repaintEntry(entry); },
				Data::CustomEmojiSizeTag::Normal)
			: nullptr;
	}
	entry->model = model;
	entry->name.setText(
		st::historyAgentModelMenu.menu.itemStyle,
		ModelName(model),
		Ui::NameTextOptions());
	entry->description.setText(
		st::historyAgentModelMenuDescription,
		model.description,
		Ui::NameTextOptions());
}

bool ModelsList::validIndex(int index) const {
	return (index >= 0) && (index < int(_rows.size()));
}

bool ModelsList::rowVisible(int index) const {
	if (!validIndex(index)) {
		return false;
	}
	const auto top = index * _rowHeight;
	return (top < _visibleBottom) && (top + _rowHeight > _visibleTop);
}

int ModelsList::indexOf(const QString &id) const {
	if (id.isEmpty()) {
		return -1;
	}
	const auto i = ranges::find(_rows, id, [](not_null<Entry*> entry) {
		return entry->model.id;
	});
	return (i != end(_rows)) ? int(i - begin(_rows)) : -1;
}

int ModelsList::rowAt(QPoint point) const {
	if (!rect().contains(point)
		|| point.y() < _visibleTop
		|| point.y() >= _visibleBottom) {
		return -1;
	}
	const auto index = point.y() / _rowHeight;
	return validIndex(index) ? index : -1;
}

void ModelsList::updateSelected(QPoint point) {
	setSelected(rowAt(point));
}

void ModelsList::setSelected(int index) {
	if (_selected == index) {
		return;
	}
	repaintRow(_selected);
	_selected = index;
	repaintRow(_selected);
	setCursor((_selected >= 0) ? style::cur_pointer : style::cur_default);
}

void ModelsList::repaintRow(int index) {
	if (index >= 0) {
		update(0, index * _rowHeight, width(), _rowHeight);
	}
}

void ModelsList::repaintEntry(not_null<const Entry*> entry) {
	if (rowVisible(entry->index)) {
		repaintRow(entry->index);
	}
}

void ModelsList::repaintLoading() {
	if (!anim::Disabled()) {
		update(0, int(_rows.size()) * _rowHeight, width(), _rowHeight);
	}
}

void ModelsList::unloadNotSeenIcons() {
	for (auto i = begin(_painted); i != end(_painted);) {
		const auto entry = *i;
		if (entry->painted && rowVisible(entry->index)) {
			++i;
			continue;
		}
		entry->painted = false;
		if (const auto icon = entry->icon.get()) {
			icon->unload();
		}
		i = _painted.erase(i);
	}
}

EffortSection::EffortSection(QWidget *parent)
: RpWidget(parent)
, _title(Ui::CreateChild<Ui::FlatLabel>(this, st::defaultFlatLabel))
, _value(Ui::CreateChild<Ui::FlatLabel>(
	this,
	st::historyAgentModelMenuEffortValue))
, _slider(Ui::CreateChild<Ui::MediaSlider>(
	this,
	st::historyAgentModelMenuEffortSlider)) {
	_title->setAttribute(Qt::WA_TransparentForMouseEvents);
	_value->setAttribute(Qt::WA_TransparentForMouseEvents);
	_slider->setPseudoDiscrete(
		int(Api::kAgentEfforts.size()),
		[](int index) { return Api::kAgentEfforts[index]; },
		Api::kAgentEfforts[EffortIndex(_effort)],
		[=](Api::AgentEffort effort) { preview(effort); },
		[=](Api::AgentEffort effort) { settle(effort); });
	Lang::Updated() | rpl::on_next([=] {
		refreshLabels(width());
	}, lifetime());
}

void EffortSection::setEffort(Api::AgentEffort effort) {
	_effort = effort;
	if (!_slider->isChanging()) {
		applyEffort();
	}
}

void EffortSection::setSettledCallback(
		Fn<void(Api::AgentEffort)> callback) {
	_settled = std::move(callback);
}

int EffortSection::resizeGetHeight(int newWidth) {
	const auto &padding = st::historyAgentModelMenuEffortPadding;
	const auto seek = st::historyAgentModelMenuEffortSlider.seekSize;
	const auto top = SeparatorHeight()
		+ padding.top()
		+ EffortLineHeight()
		+ st::historyAgentModelMenuEffortSkip;
	refreshLabels(newWidth);
	_slider->setGeometry(
		padding.left(),
		top,
		std::max(newWidth - padding.left() - padding.right(), 0),
		seek.height());
	refreshDividers();
	return top + seek.height() + padding.bottom();
}

void EffortSection::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	PaintSeparator(p, 0, width());
}

void EffortSection::preview(Api::AgentEffort effort) {
	if (_preview == effort) {
		return;
	}
	_preview = effort;
	refreshLabels(width());
}

void EffortSection::settle(Api::AgentEffort effort) {
	_preview.reset();
	_effort = effort;
	refreshLabels(width());
	if (!_settled) {
		return;
	}
	const auto weak = base::make_weak(this);
	_settled(effort);
	if (weak && _effort != effort) {
		Ui::PostponeCall(this, [=] {
			applyEffort();
		});
	}
}

void EffortSection::applyEffort() {
	const auto sections = int(Api::kAgentEfforts.size()) - 1;
	_slider->setValue(EffortIndex(_effort) / float64(sections));
	refreshLabels(width());
}

void EffortSection::refreshLabels(int width) {
	const auto &padding = st::historyAgentModelMenuEffortPadding;
	const auto &titleFont = st::defaultFlatLabel.style.font;
	const auto &valueFont = st::historyAgentModelMenuEffortValue.style.font;
	const auto available = std::max(
		width
			- padding.left()
			- padding.right()
			- st::historyAgentModelMenuEffortSkip,
		0);
	const auto value = AgentEffortText(_preview.value_or(_effort));
	const auto valueWidth = std::min(valueFont->width(value), available / 2);
	const auto titleWidth = available - valueWidth;
	_title->setText(titleFont->elided(
		tr::lng_agent_effort_title(tr::now),
		titleWidth));
	_value->setText(valueFont->elided(value, valueWidth));
	_title->resizeToWidth(_title->textMaxWidth());
	_value->resizeToWidth(_value->textMaxWidth());
	const auto top = SeparatorHeight() + padding.top();
	_title->moveToLeft(padding.left(), top, width);
	_value->moveToRight(padding.right(), top, width);
}

void EffortSection::refreshDividers() {
	_slider->clearDividers();
	const auto width = _slider->width();
	const auto seek = st::historyAgentModelMenuEffortSlider.seekSize.width();
	if (width <= seek) {
		return;
	}
	const auto size = st::historyAgentModelMenuEffortStop;
	const auto count = int(Api::kAgentEfforts.size());
	for (auto index = 0; index != count; ++index) {
		const auto center = base::SafeRound(
			(seek / 2) + index * (width - seek) / float64(count - 1));
		_slider->addDivider(center / width, QSize(size, size));
	}
	_slider->update();
}

template <typename Callback>
void MenuContent::quietly(Callback &&callback) {
	const auto was = std::exchange(_quiet, true);
	callback();
	_quiet = was;
}

MenuContent::MenuContent(
	not_null<Ui::Menu::Menu*> parent,
	not_null<Ui::PopupMenu*> menu,
	std::shared_ptr<ChatHelpers::Show> show,
	int height)
: ItemBase(parent, st::historyAgentModelMenu.menu)
, _menu(menu)
, _show(std::move(show))
, _agent(&_show->session().api().agentProviders())
, _provider(_agent->settings().activeProvider)
, _height(height)
, _queryTimer([=] { startQuery(); })
, _search(Ui::CreateChild<Ui::MultiSelect>(
	this,
	st::historyAgentModelMenuSearch,
	SearchPlaceholder(_knownCount.value())))
, _scroll(Ui::CreateChild<Ui::ScrollArea>(
	this,
	st::defaultMultiSelect.scroll))
, _list(_scroll->setOwnedWidget(
	object_ptr<ModelsList>(_scroll.get(), &_show->session())).data())
, _effort(Ui::CreateChild<EffortSection>(this)) {
	setPointerCursor(false);
	setMinWidth(st::historyAgentModelMenu.menu.widthMin);
	resize(minWidth(), contentHeight());
	setupSearch();
	setupList();
	setupClosing();
	_effort->setSettledCallback([=](Api::AgentEffort effort) {
		settleEffort(effort);
	});
	_agent->settingsValue(
	) | rpl::on_next([=](const Api::AgentSettings &settings) {
		applySettings(settings);
	}, _settingsLifetime);
	refreshRows();
	sizeValue() | rpl::on_next([=] {
		updateGeometries();
	}, lifetime());
	fitToMenuWidth();
	setupFocus();
}

MenuContent::~MenuContent() {
	stop();
}

void MenuContent::start() {
	if (!_closed && !_catalogPaging.started) {
		requestPage(&_catalogPaging);
	}
}

bool MenuContent::isEnabled() const {
	return false;
}

bool MenuContent::fits() const {
	return _height >= searchBlockHeight() + RowHeight() + _effort->height();
}

int MenuContent::contentHeight() const {
	return _height;
}

void MenuContent::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::historyAgentModelMenu.menu.itemBg);
	PaintSeparator(p, _search->height(), width());
}

void MenuContent::HandleFailure(
		not_null<Api::AgentProviders*> agent,
		const std::shared_ptr<ChatHelpers::Show> &show,
		base::weak_qptr<MenuContent> weak,
		Api::AgentError reason,
		const MTP::Error &error,
		bool fallback) {
	if (reason == Api::AgentError::NoAccess) {
		return;
	}
	if (show) {
		const auto text = FailureText(reason);
		if (text.isEmpty()) {
			if (fallback) {
				MTP::ShowErrorFallback(show, error);
			}
		} else if (!MTP::IgnoreError(error)) {
			show->showToast(text);
		}
	}
	if (reason == Api::AgentError::KeyMissing) {
		if (const auto strong = weak.get()) {
			strong->close();
		}
		agent->reloadSettings();
	}
}

void MenuContent::setupSearch() {
	_search->setQueryChangedCallback([=](const QString &query) {
		queryChanged(query);
	});
	_search->setSubmittedCallback([=](Qt::KeyboardModifiers) {
		startQuery();
	});
	_search->setCancelledCallback([=] {
		close();
	});
}

void MenuContent::setupList() {
	rpl::combine(
		_scroll->scrollTopValue(),
		_scroll->heightValue(),
		_list->heightValue()
	) | rpl::on_next([=](int top, int height, int) {
		_list->setVisibleTopBottom(top, top + height);
	}, _list->lifetime());
	_list->setChosenCallback([=](QString id) {
		choose(id);
	});
	_scroll->scrollTopChanges() | rpl::on_next([=] {
		if (!_quiet) {
			checkPreload(true);
		}
	}, lifetime());
	_scroll->setCustomWheelProcess([=](not_null<QWheelEvent*>) {
		checkPreload(true);
		return false;
	});
}

void MenuContent::setupClosing() {
	using Phase = Ui::PopupMenu::AnimatePhase;
	_menu->animatePhaseValue(
	) | rpl::filter([](Phase phase) {
		return (phase == Phase::StartHide);
	}) | rpl::on_next([=] {
		stop();
	}, lifetime());
	_menu->shownValue(
	) | rpl::skip(1) | rpl::filter([](bool shown) {
		return !shown;
	}) | rpl::on_next([=] {
		stop();
	}, lifetime());
}

void MenuContent::setupFocus() {
	using Phase = Ui::PopupMenu::AnimatePhase;
	_menu->animatePhaseValue(
	) | rpl::filter([](Phase phase) {
		return (phase == Phase::Shown);
	}) | rpl::on_next([=] {
		focusSearch();
	}, lifetime());
	if (!_menu->useTransparency()) {
		_menu->shownValue(
		) | rpl::filter([](bool shown) {
			return shown;
		}) | rpl::take(1) | rpl::on_next([=] {
			Ui::PostponeCall(this, [=] {
				focusSearch();
			});
		}, lifetime());
	}
}

void MenuContent::applySettings(const Api::AgentSettings &settings) {
	if (settings.noAccess || settings.activeProvider != _provider) {
		close();
		return;
	}
	_list->setActive(settings.model);
	syncEffort();
	_effort->setVisible(settings.effortSupported);
	updateGeometries();
}

void MenuContent::queryChanged(const QString &query) {
	if (_closed || _query == query) {
		return;
	}
	if (_query.isEmpty()) {
		_catalogScrollTop = _scroll->scrollTop();
	}
	_query = query;
	resetQuery();
	refreshRows();
	quietly([&] {
		_scroll->scrollToY(_query.isEmpty() ? _catalogScrollTop : 0);
	});
	if (!_query.isEmpty() && !_catalogPaging.complete) {
		_queryTimer.callOnce(kSearchRequestDelay);
	}
}

void MenuContent::startQuery() {
	_queryTimer.cancel();
	if (_closed
		|| _query.isEmpty()
		|| _catalogPaging.complete
		|| _queryPaging.started) {
		return;
	}
	requestPage(&_queryPaging);
}

void MenuContent::resetQuery() {
	_queryTimer.cancel();
	_queryPaging.request.destroy();
	_queryPaging = Paging();
	_hits.clear();
	_hitIds.clear();
}

MenuContent::Paging *MenuContent::activePaging() {
	const auto paging = _query.isEmpty() ? &_catalogPaging : &_queryPaging;
	return paging->started ? paging : nullptr;
}

void MenuContent::requestPage(not_null<Paging*> paging) {
	const auto query = (paging.get() == &_queryPaging) ? _query : QString();
	paging->request.destroy();
	paging->started = true;
	paging->loading = true;
	paging->failed = false;
	refreshLoading();
	_agent->modelsPage({
		.provider = _provider,
		.query = query,
		.offset = paging->offset,
	}) | rpl::on_next_error([=](Api::AgentModelsPage &&page) {
		pageReceived(paging, std::move(page));
	}, [=](Api::AgentFailure &&failure) {
		pageFailed(paging, failure);
	}, paging->request);
}

void MenuContent::pageReceived(
		not_null<Paging*> paging,
		Api::AgentModelsPage &&page) {
	paging->loading = false;
	paging->offset = std::move(page.nextOffset);
	paging->complete = paging->offset.isEmpty();
	const auto catalog = (paging.get() == &_catalogPaging);
	if (catalog) {
		merge(std::move(page.models), _catalog, _catalogIds);
		if (paging->complete) {
			resetQuery();
		}
	} else {
		merge(std::move(page.models), _hits, _hitIds);
	}
	refreshRows();
	if (catalog && paging->complete) {
		_knownCount = int(_catalog.size());
	}
}

void MenuContent::pageFailed(
		not_null<Paging*> paging,
		const Api::AgentFailure &failure) {
	paging->loading = false;
	paging->failed = true;
	refreshLoading();
	HandleFailure(
		_agent,
		_show,
		base::make_weak(this),
		failure.reason,
		failure.error,
		false);
}

void MenuContent::merge(
		std::vector<Api::AgentModel> &&models,
		std::vector<QString> &order,
		base::flat_set<QString> &ids) {
	for (auto &model : models) {
		const auto id = model.id;
		if (id.isEmpty() || !ids.emplace(id).second) {
			continue;
		}
		order.push_back(id);
		if (_known.try_emplace(id, std::move(model)).second) {
			_order.push_back(id);
		}
	}
}

void MenuContent::schedulePreload() {
	if (!_closed) {
		Ui::PostponeCall(this, [=] {
			checkPreload(false);
		});
	}
}

void MenuContent::checkPreload(bool gesture) {
	const auto paging = activePaging();
	if (_closed
		|| !paging
		|| paging->loading
		|| paging->complete
		|| (paging->failed && !gesture)) {
		return;
	}
	const auto visible = _scroll->height();
	if (_scroll->scrollTop() + 2 * visible < _list->height()) {
		return;
	}
	requestPage(paging);
}

void MenuContent::choose(const QString &id) {
	if (_closed) {
		return;
	}
	const auto weak = base::make_weak(this);
	_agent->setModel(id, nullptr, mutationFail(nullptr));
	if (weak) {
		close();
	}
}

void MenuContent::settleEffort(Api::AgentEffort effort) {
	if (_closed
		|| effort == Api::AgentEffort::Unknown
		|| effort == currentEffort()) {
		return;
	}
	_pendingEffort = effort;
	const auto request = ++_effortRequest;
	const auto weak = base::make_weak(this);
	const auto finished = [=] {
		if (const auto strong = weak.get()) {
			strong->effortFinished(request);
		}
	};
	_agent->setEffort(effort, finished, mutationFail(finished));
}

void MenuContent::effortFinished(uint64 request) {
	if (_effortRequest == request) {
		_pendingEffort.reset();
		syncEffort();
	}
}

void MenuContent::syncEffort() {
	_effort->setEffort(currentEffort());
}

Api::AgentEffort MenuContent::currentEffort() const {
	return _pendingEffort.value_or(_agent->settings().effort);
}

Api::AgentProviders::Fail MenuContent::mutationFail(Fn<void()> finished) {
	const auto agent = _agent;
	const auto show = std::weak_ptr<ChatHelpers::Show>(_show);
	const auto weak = base::make_weak(this);
	return [=](Api::AgentError reason, const MTP::Error &error) {
		HandleFailure(agent, show.lock(), weak, reason, error, true);
		if (finished) {
			finished();
		}
	};
}

void MenuContent::refreshRows() {
	const auto model = [&](const QString &id) -> const Api::AgentModel & {
		return _known.find(id)->second;
	};
	const auto matches = [&](const QString &id) {
		return Matches(model(id), _query);
	};
	auto rows = std::vector<Api::AgentModel>();
	if (_query.isEmpty()) {
		rows.reserve(_catalog.size());
		for (const auto &id : _catalog) {
			rows.push_back(model(id));
		}
	} else {
		for (const auto &id : _catalog) {
			if (matches(id)) {
				rows.push_back(model(id));
			}
		}
		for (const auto &id : _order) {
			if (!_catalogIds.contains(id) && matches(id)) {
				rows.push_back(model(id));
			}
		}
		for (const auto &id : _hits) {
			if (!matches(id)) {
				rows.push_back(model(id));
			}
		}
	}
	quietly([&] {
		_list->setRows(rows);
	});
	refreshLoading();
	schedulePreload();
}

void MenuContent::refreshLoading() {
	const auto paging = activePaging();
	const auto loading = paging && paging->loading;
	quietly([&] {
		_list->setLoading(loading);
	});
}

void MenuContent::updateGeometries() {
	const auto width = this->width();
	if (width <= 0) {
		return;
	}
	quietly([&] {
		_search->resizeToWidth(width);
		_search->moveToLeft(0, 0, width);
		_effort->resizeToWidth(width);
		const auto top = searchBlockHeight();
		const auto bottom = _effort->isHidden()
			? height()
			: (height() - _effort->height());
		_effort->moveToLeft(0, bottom, width);
		_scroll->setGeometryToLeft(
			0,
			top,
			width,
			std::max(bottom - top, 0));
		_list->resizeToWidth(width);
	});
	schedulePreload();
}

int MenuContent::searchBlockHeight() const {
	return _search->height() + SeparatorHeight();
}

void MenuContent::focusSearch() {
	_search->setInnerFocus();
}

void MenuContent::stop() {
	_closed = true;
	_queryTimer.cancel();
	_queryPaging.request.destroy();
	_catalogPaging.request.destroy();
	_settingsLifetime.destroy();
}

void MenuContent::close() {
	stop();
	_menu->hideMenu();
}

} // namespace

base::unique_qptr<Ui::PopupMenu> MakeAgentModelMenu(
		not_null<Ui::RpWidget*> pill,
		std::shared_ptr<ChatHelpers::Show> show,
		int skip) {
	const auto &settings = show->session().api().agentProviders().settings();
	if (!settings.loaded
		|| settings.noAccess
		|| settings.activeProvider.isEmpty()) {
		return nullptr;
	}
	const auto &st = st::historyAgentModelMenu;
	const auto placement = ComputePlacement(
		pill,
		std::max(skip, 0),
		st.menu.widthMin);
	if (!placement) {
		return nullptr;
	}
	const auto height = std::min(
		st::historyAgentModelMenuMaxHeight,
		placement->available)
		- st.scrollPadding.top()
		- st.scrollPadding.bottom();
	auto result = base::make_unique_q<Ui::PopupMenu>(pill.get(), st);
	const auto menu = result.get();
	auto content = base::make_unique_q<MenuContent>(
		menu->menu(),
		menu,
		std::move(show),
		std::max(height, 0));
	if (!content->fits()) {
		return nullptr;
	}
	const auto raw = content.get();
	menu->addAction(std::move(content));
	Ui::Platform::FixPopupMenuNativeEmojiPopup(menu);
	menu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomLeft);
	const auto target = QPoint(placement->left, placement->bottom);
	if (!menu->prepareGeometryFor(target)) {
		return nullptr;
	}
	const auto inner = menu->inner().translated(menu->pos());
	menu->move(menu->pos()
		+ target
		- QPoint(inner.x(), inner.y() + inner.height()));
	raw->start();
	return result;
}

} // namespace HistoryView::Controls

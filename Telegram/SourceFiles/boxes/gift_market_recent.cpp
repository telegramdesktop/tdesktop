/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/gift_market_recent.h"

#include "base/event_filter.h"
#include "base/unique_qptr.h"
#include "boxes/gift_market_filter_box.h"
#include "core/ui_integration.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/serialize_common.h"
#include "storage/storage_account.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"

#include "styles/style_credits.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"
#include "styles/style_window.h"

#include <QtWidgets/QTextEdit>

namespace Ui {
namespace {

constexpr auto kRecentPref = "gift_market_recent"_cs;
constexpr auto kMaxSearches = 10;
constexpr auto kMaxSearchLength = 128; // a longer query is pasted text
constexpr auto kTopCollections = 3;
constexpr auto kMaxChips = 10;
constexpr auto kMaxLines = 3;

struct History {
	std::vector<QString> searches;
	base::flat_map<uint64, uint32> picks;
};

struct Candidate {
	uint64 id = 0;
	QString text;
	TextWithEntities icon;
};

class RecentPanel final : public RpWidget {
public:
	RecentPanel(QWidget *parent, GiftMarketRecentArgs &&args);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	struct Chip {
		uint64 id = 0;
		QString text;
		base::unique_qptr<RoundButton> button;
	};

	void setupInput();
	void arm();
	void dismiss();
	void commitPending();
	void rebuild();
	void refresh();
	void addChip(const Candidate &candidate);
	void chooseSearch(QString text);
	void chooseCollection(uint64 id);
	void showMenu(uint64 id, QString text);

	const not_null<Main::Session*> _session;
	const not_null<RpWidget*> _row;
	const not_null<InputField*> _field;
	const Fn<void(QString)> _search;
	const Fn<void(uint64)> _collection;
	const not_null<FlatLabel*> _title;
	std::vector<GiftMarketFilterRow> _rows;
	std::vector<Chip> _chips;
	base::unique_qptr<PopupMenu> _menu;
	bool _engaged = false;
	bool _pending = false;

};

[[nodiscard]] History ReadHistory(not_null<Main::Session*> session) {
	const auto serialized = session->local().readPref<QByteArray>(
		kRecentPref);
	if (serialized.isEmpty()) {
		return {};
	}
	auto stream = Serialize::ByteArrayReader(serialized);
	auto searches = quint32();
	stream >> searches;
	if (!stream.ok() || searches > quint32(kMaxSearches)) {
		return {};
	}
	auto result = History();
	result.searches.reserve(searches);
	for (auto i = quint32(); i != searches; ++i) {
		auto search = QString();
		stream >> search;
		if (!stream.ok()) {
			return {};
		}
		result.searches.push_back(std::move(search));
	}
	auto picks = quint32();
	stream >> picks;
	if (!stream.ok()) {
		return {};
	}
	for (auto i = quint32(); i != picks; ++i) {
		auto id = quint64();
		auto count = quint32();
		stream >> id >> count;
		if (!stream.ok()) {
			return {};
		}
		result.picks.emplace(id, count);
	}
	return result;
}

void WriteHistory(
		not_null<Main::Session*> session,
		const History &history) {
	auto &local = session->local();
	if (history.searches.empty() && history.picks.empty()) {
		local.clearPref(kRecentPref);
		return;
	}
	auto stream = Serialize::ByteArrayWriter();
	stream << quint32(history.searches.size());
	for (const auto &search : history.searches) {
		stream << search;
	}
	stream << quint32(history.picks.size());
	for (const auto &[id, count] : history.picks) {
		stream << quint64(id) << quint32(count);
	}
	local.writePref<QByteArray>(kRecentPref, std::move(stream).result());
}

[[nodiscard]] uint64 CollectionByName(
		const std::vector<GiftMarketFilterRow> &rows,
		const QString &name) {
	for (const auto &row : rows) {
		if (!row.name.compare(name, Qt::CaseInsensitive)) {
			return row.id;
		}
	}
	return 0;
}

void EraseSearch(History &history, const QString &text) {
	history.searches.erase(
		ranges::remove_if(history.searches, [&](const QString &search) {
			return !search.compare(text, Qt::CaseInsensitive);
		}),
		end(history.searches));
}

void RecordSearch(
		not_null<Main::Session*> session,
		const QString &query,
		const std::vector<GiftMarketFilterRow> &rows) {
	const auto text = query.trimmed();
	if (text.isEmpty() || text.size() > kMaxSearchLength) {
		return;
	}
	auto history = ReadHistory(session);
	EraseSearch(history, text);
	if (const auto id = CollectionByName(rows, text)) {
		++history.picks[id];
	} else {
		history.searches.insert(begin(history.searches), text);
		if (int(history.searches.size()) > kMaxSearches) {
			history.searches.resize(kMaxSearches);
		}
	}
	WriteHistory(session, history);
}

void RemoveSearch(not_null<Main::Session*> session, const QString &text) {
	auto history = ReadHistory(session);
	EraseSearch(history, text);
	WriteHistory(session, history);
}

void RemoveCollection(not_null<Main::Session*> session, uint64 id) {
	auto history = ReadHistory(session);
	history.picks.remove(id);
	WriteHistory(session, history);
}

void BumpCollections(
		not_null<Main::Session*> session,
		const std::vector<uint64> &ids) {
	if (ids.empty()) {
		return;
	}
	auto history = ReadHistory(session);
	for (const auto id : ids) {
		++history.picks[id];
	}
	WriteHistory(session, history);
}

[[nodiscard]] bool MatchesPrefix(
		const QString &text,
		const QString &prefix) {
	if (prefix.isEmpty()) {
		return true;
	}
	for (auto i = 0, size = int(text.size()); i != size; ++i) {
		if ((!i || text[i - 1].isSpace())
			&& QStringView(text).mid(i).startsWith(
				prefix,
				Qt::CaseInsensitive)) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::vector<Candidate> Candidates(
		const History &history,
		const std::vector<GiftMarketFilterRow> &rows) {
	auto picks = std::vector<std::pair<uint32, uint64>>();
	for (const auto &[id, count] : history.picks) {
		if (count && ranges::contains(rows, id, &GiftMarketFilterRow::id)) {
			picks.emplace_back(count, id);
		}
	}
	ranges::sort(picks, std::greater<>());
	if (int(picks.size()) > kTopCollections) {
		picks.resize(kTopCollections);
	}
	auto result = std::vector<Candidate>();
	result.reserve(picks.size() + history.searches.size());
	for (const auto &pick : picks) {
		const auto i = ranges::find(
			rows,
			pick.second,
			&GiftMarketFilterRow::id);
		result.push_back({ .id = i->id, .text = i->name, .icon = i->icon });
	}
	for (const auto &search : history.searches) {
		if (!CollectionByName(rows, search)) {
			result.push_back({ .text = search });
		}
	}
	return result;
}

RecentPanel::RecentPanel(QWidget *parent, GiftMarketRecentArgs &&args)
: RpWidget(parent)
, _session(args.session)
, _row(args.row)
, _field(args.field)
, _search(std::move(args.search))
, _collection(std::move(args.collection))
, _title(CreateChild<FlatLabel>(
	this,
	tr::lng_recent_title(),
	st::windowFilterChatsSectionSubtitle)) {
	hide();

	std::move(
		args.collections
	) | rpl::on_next([=](std::vector<GiftMarketFilterRow> rows) {
		_rows = std::move(rows);
		_chips.clear();
		if (_engaged) {
			rebuild();
			refresh();
		}
	}, lifetime());

	_row->geometryValue(
	) | rpl::on_next([=] {
		refresh();
	}, lifetime());

	setupInput();
}

void RecentPanel::setupInput() {
	const auto pressed = [](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseButtonPress)
			&& (static_cast<QMouseEvent*>(e.get())->button()
				== Qt::LeftButton);
	};
	rpl::merge(
		_row->events() | rpl::filter(pressed),
		_field->events() | rpl::filter(pressed)
	) | rpl::on_next([=] {
		arm();
	}, lifetime());
	base::install_event_filter(
		_field->rawTextEdit()->viewport(),
		[=](not_null<QEvent*> e) {
			if (pressed(e)) {
				arm();
			}
			return base::EventFilterResult::Continue;
		},
		lifetime());
	base::install_event_filter(
		parentWidget(),
		[=](not_null<QEvent*> e) {
			if (pressed(e)
				&& _field->getLastText().isEmpty()
				&& !_row->geometry().contains(
					static_cast<QMouseEvent*>(e.get())->pos())) {
				dismiss();
			}
			return base::EventFilterResult::Continue;
		},
		lifetime());

	_field->changes(
	) | rpl::on_next([=] {
		if (_field->hasFocus()) {
			_pending = true;
			arm();
		}
	}, lifetime());

	_field->focusedChanges(
	) | rpl::on_next([=](bool focused) {
		if (focused) {
			refresh();
		} else {
			dismiss();
			commitPending();
		}
	}, lifetime());

	_field->submits(
	) | rpl::on_next([=] {
		_pending = false;
		RecordSearch(_session, _field->getLastText(), _rows);
		dismiss();
	}, lifetime());
}

void RecentPanel::arm() {
	if (!_engaged) {
		_engaged = true;
		rebuild();
	}
	refresh();
}

void RecentPanel::dismiss() {
	_engaged = false;
	hide();
}

void RecentPanel::commitPending() {
	if (base::take(_pending)) {
		RecordSearch(_session, _field->getLastText(), _rows);
	}
}

void RecentPanel::rebuild() {
	const auto candidates = Candidates(ReadHistory(_session), _rows);
	const auto same = std::equal(
		begin(candidates),
		end(candidates),
		begin(_chips),
		end(_chips),
		[](const Candidate &candidate, const Chip &chip) {
			return (candidate.id == chip.id)
				&& (candidate.text == chip.text);
		});
	if (same) {
		return;
	}
	_chips.clear();
	for (const auto &candidate : candidates) {
		addChip(candidate);
	}
}

void RecentPanel::refresh() {
	if (!_engaged || !_field->hasFocus()) {
		hide();
		return;
	}
	const auto &st = st::giftMarketRecentChip;
	const auto width = _row->width();
	const auto inset = st::giftBoxResaleTabsMargin.left();
	const auto skip = st::giftBoxResaleTabSkip;
	const auto top = st::windowFilterChatsSectionSubtitleHeight;
	const auto right = width - inset;
	const auto query = _field->getLastText().trimmed();
	auto x = inset;
	auto lines = 0;
	auto count = 0;
	auto full = false;
	for (const auto &chip : _chips) {
		const auto button = chip.button.get();
		if (full || !MatchesPrefix(chip.text, query)) {
			button->hide();
			continue;
		}
		const auto chipWidth = button->width();
		const auto wrap = !count || (x + chipWidth > right);
		const auto line = wrap ? (lines + 1) : lines;
		const auto left = wrap ? inset : x;
		if (line > kMaxLines || left + chipWidth > right) {
			full = true;
			button->hide();
			continue;
		}
		button->moveToLeft(
			left,
			top + (line - 1) * (st.height + skip),
			width);
		button->show();
		lines = line;
		x = left + chipWidth + skip;
		full = (++count == kMaxChips);
	}
	if (!count) {
		hide();
		return;
	}
	const auto padding = -st.width / 2;
	_title->moveToLeft(
		inset + padding,
		st::windowFilterChatsSectionSubtitlePadding.top(),
		width);
	setGeometry(
		_row->x(),
		_row->y() + _row->height(),
		width,
		top + lines * st.height + (lines - 1) * skip + inset);
	raise();
	show();
}

void RecentPanel::addChip(const Candidate &candidate) {
	const auto &st = st::giftMarketRecentChip;
	auto button = base::make_unique_q<RoundButton>(
		this,
		rpl::single(QString()),
		st);
	const auto raw = button.get();
	const auto id = candidate.id;
	const auto text = candidate.text;
	auto label = tr::marked();
	if (id) {
		raw->setContext(Core::TextContext({
			.session = _session,
			.repaint = [=] { raw->update(); },
			.customEmojiLoopLimit = -1,
		}));
		label.append(candidate.icon).append(' ');
	}
	label.append(st.style.font->elided(text, st::giftMarketRecentNameMax));
	raw->setText(rpl::single(std::move(label)));
	raw->setClickedCallback([=] {
		if (id) {
			chooseCollection(id);
		} else {
			chooseSearch(text);
		}
	});
	base::install_event_filter(raw, [=](not_null<QEvent*> e) {
		if (e->type() != QEvent::ContextMenu) {
			return base::EventFilterResult::Continue;
		}
		showMenu(id, text);
		return base::EventFilterResult::Cancel;
	});
	_chips.push_back({ .id = id, .text = text, .button = std::move(button) });
}

void RecentPanel::chooseSearch(QString text) {
	_field->setText(text);
	_field->setCursorPosition(text.size());
	_pending = false;
	RecordSearch(_session, text, _rows);
	dismiss();
	_search(text);
}

void RecentPanel::chooseCollection(uint64 id) {
	_pending = false;
	dismiss();
	BumpCollections(_session, { id });
	_collection(id);
}

void RecentPanel::showMenu(uint64 id, QString text) {
	const auto session = _session;
	_menu = base::make_unique_q<PopupMenu>(_row, st::popupMenuWithIcons);
	_menu->addAction(tr::lng_recent_remove(tr::now), [=] {
		if (id) {
			RemoveCollection(session, id);
		} else {
			RemoveSearch(session, text);
		}
	}, &st::menuIconDelete);
	_menu->popup(QCursor::pos());
}

void RecentPanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::windowBg);
	p.fillRect(
		0,
		height() - st::lineWidth,
		width(),
		st::lineWidth,
		st::shadowFg);
}

} // namespace

void SetupGiftMarketRecent(GiftMarketRecentArgs &&args) {
	const auto row = args.row;
	row->lifetime().make_state<base::unique_qptr<RecentPanel>>(
		std::in_place,
		row->parentWidget(),
		std::move(args));
}

void RememberGiftMarketCollections(
		not_null<Main::Session*> session,
		const std::vector<uint64> &was,
		const std::vector<uint64> &now) {
	auto added = std::vector<uint64>();
	for (const auto id : now) {
		if (!ranges::contains(was, id)) {
			added.push_back(id);
		}
	}
	BumpCollections(session, added);
}

} // namespace Ui

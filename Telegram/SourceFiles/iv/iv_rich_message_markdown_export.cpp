/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/iv_rich_message_markdown_export.h"

#include "history/history_item_text.h"
#include "iv/editor/iv_editor_page_table_grid.h"
#include "iv/markdown/iv_markdown_prepare_links.h"
#include "iv/markdown/iv_markdown_prepare_serialize.h"
#include "lang/lang_keys.h"
#include "ui/text/text_utilities.h"
#include "ui/basic_click_handlers.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QUrl>

namespace Iv {
namespace {

using Block = RichPage::Block;
using BlockKind = RichPage::BlockKind;
using TableLimits = Markdown::MarkdownPrepareTableRenderLimits;

constexpr auto kMaxListNumber = 999'999'999; // GFM reads up to nine digits.

enum class MarkKind : uchar {
	Link,
	Strike,
	Bold,
	Italic,
	Code,
	Formula,
};

struct Mark {
	int from = 0;
	int till = 0;
	MarkKind kind = MarkKind::Link;
	QString data;
};

struct Line {
	QString text;
	std::vector<Mark> marks;
	bool cell = false;
};

struct Siblings {
	const Block *previous = nullptr;
	bool alternate = false;
	bool listItem = false;
};

Siblings AppendBlocks(
	QString *to,
	const std::vector<Block> &blocks,
	const TableLimits &tableLimits,
	Siblings siblings = {});

void AppendWritten(
		QString *to,
		const QString &written,
		const QString &separator = u"\n\n"_q) {
	if (!to->isEmpty() && !written.isEmpty()) {
		*to += separator;
	}
	*to += written;
}

[[nodiscard]] bool IsStyle(MarkKind kind) {
	return (kind == MarkKind::Strike)
		|| (kind == MarkKind::Bold)
		|| (kind == MarkKind::Italic);
}

[[nodiscard]] bool IsAsciiPunctuation(QChar ch) {
	return (ch.unicode() < 128) && (ch.isPunct() || ch.isSymbol());
}

[[nodiscard]] bool IsOuter(QChar ch) {
	return ch.isPunct() || ch.isSymbol() || ch.isSurrogate();
}

[[nodiscard]] bool IsWordAt(const QString &text, int index) {
	if (index < 0 || index >= text.size()) {
		return false;
	}
	const auto ch = text[index];
	return !ch.isSpace() && !ch.isPunct() && !IsAsciiPunctuation(ch);
}

[[nodiscard]] bool NeedsEscape(
		QStringView text,
		int index,
		int lastAt,
		int lastSemicolon,
		bool inLink) {
	const auto previous = (index > 0) ? text[index - 1] : QChar();
	const auto next = (index + 1 < text.size()) ? text[index + 1] : QChar();
	const auto spaced = previous.isSpace() && next.isSpace();
	switch (text[index].unicode()) {
	case '`':
	case '[':
	case ']':
	case '\\':
	case '$':
		return true;
	case '*':
	case '~':
		return !spaced;
	case '_':
		return !spaced
			&& !(previous.isLetterOrNumber() && next.isLetterOrNumber());
	case '<':
		return next.isLetter()
			|| next == QChar('/')
			|| next == QChar('!')
			|| next == QChar('?')
			|| (index < lastAt);
	case '&':
		return (index < lastSemicolon);
	case ':':
		return !inLink && text.mid(index).startsWith(u"://"_q);
	case '.':
		return !inLink
			&& text.left(index).endsWith(u"www"_q, Qt::CaseInsensitive);
	}
	return false;
}

[[nodiscard]] QString Escaped(QStringView text, bool inLink = false) {
	const auto lastAt = int(text.lastIndexOf(QChar('@')));
	const auto lastSemicolon = int(text.lastIndexOf(QChar(';')));
	auto result = QString();
	result.reserve(text.size());
	for (auto i = 0; i != int(text.size()); ++i) {
		if (NeedsEscape(text, i, lastAt, lastSemicolon, inLink)) {
			result += QChar('\\');
		}
		result += text[i];
	}
	return result;
}

[[nodiscard]] QString EscapedDestination(const QString &url) {
	auto result = QString();
	result.reserve(url.size());
	for (const auto ch : url) {
		if (ch == QChar('\\') || ch == QChar('(') || ch == QChar(')')) {
			result += QChar('\\');
			result += ch;
		} else if (ch == QChar('&')) {
			result += u"&amp;"_q;
		} else if (ch == QChar('<')) {
			result += u"%3C"_q;
		} else if (ch == QChar('>')) {
			result += u"%3E"_q;
		} else if (ch == QChar('|')) {
			result += u"%7C"_q;
		} else if (ch.isSpace()) {
			result += QString::fromLatin1(QUrl::toPercentEncoding(ch));
		} else {
			result += ch;
		}
	}
	return result;
}

[[nodiscard]] QString EscapeLineStart(const QString &line) {
	static const auto Opening = QRegularExpression(
		u"^(#{1,6}(\\s|$)|>|[-+*](\\s|$)|[|:\\s]*[-=][-=|:\\s]*$)"_q);
	static const auto Number = QRegularExpression(
		u"^[0-9]{1,9}(?=[.)](\\s|$))"_q);
	if (Opening.match(line).hasMatch()) {
		return QChar('\\') + line;
	}
	const auto number = int(Number.match(line).capturedLength());
	return number
		? (line.left(number) + QChar('\\') + line.mid(number))
		: line;
}

[[nodiscard]] QString Backticks(const QString &inside, int atLeast) {
	auto longest = 0;
	auto run = 0;
	for (const auto ch : inside) {
		run = (ch == QChar('`')) ? (run + 1) : 0;
		longest = std::max(longest, run);
	}
	return QString(std::max(longest + 1, atLeast), QChar('`'));
}

[[nodiscard]] QString CodeSpan(const QString &text) {
	const auto tick = QChar('`');
	const auto space = QChar(' ');
	const auto padded = text.startsWith(tick)
		|| text.endsWith(tick)
		|| (text.startsWith(space)
			&& text.endsWith(space)
			&& !text.trimmed().isEmpty());
	const auto fence = Backticks(text, 1);
	const auto padding = padded ? QString(space) : QString();
	return fence + padding + text + padding + fence;
}

[[nodiscard]] QString CodeFence(const QString &text, const QString &language) {
	const auto fence = Backticks(text, 3);
	auto result = fence;
	if (!language.contains(QChar('`'))) {
		result += language;
	}
	result += QChar('\n') + text;
	if (!result.endsWith(QChar('\n'))) {
		result += QChar('\n');
	}
	return result + fence;
}

[[nodiscard]] QString LinkTarget(
		const EntityInText &entity,
		const QString &covered) {
	auto target = QString();
	if (entity.type() == EntityType::CustomUrl) {
		const auto decoded = DecodeRichPageLinkUrl(entity.data());
		target = decoded ? decoded->url : entity.data();
	} else if (covered.contains(QChar(QChar::ObjectReplacementCharacter))) {
		return QString();
	} else if (entity.type() == EntityType::Email) {
		target = u"mailto:"_q + covered;
	} else if (entity.type() == EntityType::Phone) {
		target = u"tel:"_q + covered;
	} else {
		target = UrlClickHandler::EncodeForOpening(covered);
	}
	target = target.trimmed();
	const auto link = Markdown::ClassifiedLink(0, target, nullptr);
	const auto accepted = !link.target.isEmpty()
		&& (link.kind == Markdown::PreparedLinkKind::External
			|| link.kind == Markdown::PreparedLinkKind::Anchor);
	return accepted ? target : QString();
}

[[nodiscard]] std::optional<QString> FormulaTex(const QString &data) {
	using Formula = Markdown::InlineTextObjectFormulaData;
	const auto object = Markdown::ParseInlineTextObjectEntity(data);
	const auto formula = object
		? std::get_if<Formula>(&object->data)
		: nullptr;
	return formula
		? std::make_optional(formula->trimmedTex)
		: std::nullopt;
}

[[nodiscard]] std::vector<Mark> CollectMarks(const TextWithEntities &line) {
	auto marks = std::vector<Mark>();
	for (const auto &entity : line.entities) {
		const auto add = [&](MarkKind kind, const QString &data = QString()) {
			marks.push_back({
				.from = entity.offset(),
				.till = entity.offset() + entity.length(),
				.kind = kind,
				.data = data,
			});
		};
		const auto covered = line.text.mid(entity.offset(), entity.length());
		switch (entity.type()) {
		case EntityType::Bold:
		case EntityType::Semibold:
			add(MarkKind::Bold);
			break;
		case EntityType::Italic:
			add(MarkKind::Italic);
			break;
		case EntityType::StrikeOut:
			add(MarkKind::Strike);
			break;
		case EntityType::Code:
		case EntityType::Pre:
			if (!covered.contains(QChar(QChar::ObjectReplacementCharacter))) {
				add(MarkKind::Code);
			}
			break;
		case EntityType::CustomUrl:
		case EntityType::Url:
		case EntityType::Email:
		case EntityType::Phone: {
			const auto target = LinkTarget(entity, covered);
			if (!target.isEmpty()) {
				add(MarkKind::Link, target);
			}
		} break;
		case EntityType::CustomEmoji:
			if (auto tex = FormulaTex(entity.data())) {
				add(MarkKind::Formula, tex->replace(QChar('\n'), QChar(' ')));
			}
			break;
		default:
			break;
		}
	}
	ranges::sort(marks, ranges::less(), [](const Mark &mark) {
		return std::make_tuple(mark.kind, mark.from, -mark.till);
	});
	auto result = std::vector<Mark>();
	for (auto &mark : marks) {
		const auto merges = IsStyle(mark.kind) || (mark.kind == MarkKind::Code);
		const auto separate = result.empty()
			|| (mark.kind != result.back().kind)
			|| (mark.from > result.back().till)
			|| (!merges && mark.from == result.back().till);
		if (separate) {
			result.push_back(std::move(mark));
		} else if (merges) {
			result.back().till = std::max(result.back().till, mark.till);
		}
	}
	ranges::sort(result, ranges::less(), [](const Mark &mark) {
		return std::make_tuple(mark.from, -mark.till, mark.kind);
	});
	return result;
}

[[nodiscard]] QChar TrailingDelimiter(const QString &written) {
	const auto last = written.isEmpty() ? QChar() : written.back();
	if (last != QChar('*') && last != QChar('_') && last != QChar('~')) {
		return QChar();
	}
	const auto till = int(written.size()) - 1;
	auto from = till;
	while (from > 0 && written[from - 1] == QChar('\\')) {
		--from;
	}
	return ((till - from) % 2) ? QChar() : last;
}

[[nodiscard]] bool CanTrimStyle(
		const Line &line,
		int index,
		int position,
		int neighbour) {
	const auto ch = line.text[position];
	if (!ch.isSpace()
		&& !(IsOuter(ch) && IsWordAt(line.text, neighbour))) {
		return false;
	}
	for (auto i = index + 1; i != int(line.marks.size()); ++i) {
		const auto &nested = line.marks[i];
		if (nested.from > position) {
			break;
		} else if (!IsStyle(nested.kind)
			&& (nested.till > position)
			&& (nested.till <= line.marks[index].till)) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool NestedStarsClose(const QString &inner) {
	static const auto Stars = QRegularExpression(u"(?<!\\\\)\\*+"_q);
	const auto weight = [&](int index) {
		return (index < 0 || index >= inner.size() || inner[index].isSpace())
			? 0
			: IsWordAt(inner, index)
			? 2
			: 1;
	};
	auto runs = Stars.globalMatch(inner);
	auto opened = false;
	while (inner.startsWith(QChar('*')) && runs.hasNext()) {
		const auto run = runs.next();
		const auto before = weight(run.capturedStart() - 1);
		const auto after = weight(run.capturedEnd());
		if (before && before == after && !opened) {
			return true;
		}
		opened = (before < after);
	}
	return false;
}

[[nodiscard]] QString WriteStyle(
		MarkKind kind,
		const QString &inner,
		QChar previous,
		bool wordBefore,
		bool wordAfter) {
	const auto ch = (kind == MarkKind::Strike)
		? QChar('~')
		: (previous == QChar('*') || NestedStarsClose(inner))
		? QChar('_') // GFM ends the outer stars early in `***a**b**c***`.
		: QChar('*');
	auto core = QStringView(inner);
	while (core.startsWith(ch)) {
		core = core.mid(1);
	}
	while (core.endsWith(ch)) {
		core.chop(1);
	}
	if (core.isEmpty()
		|| core.front().isSpace()
		|| core.back().isSpace()
		|| (ch == previous)
		|| (wordAfter && ch == QChar('_'))
		|| (wordBefore && IsAsciiPunctuation(core.front()))
		|| (wordAfter && IsAsciiPunctuation(core.back()))) {
		return QString();
	}
	const auto delimiter = QString((kind == MarkKind::Italic) ? 1 : 2, ch);
	return delimiter + inner + delimiter;
}

[[nodiscard]] QString WriteLiteral(
		const Line &line,
		const Mark &mark,
		bool inLink) {
	const auto formula = (mark.kind == MarkKind::Formula);
	const auto source = formula
		? mark.data
		: line.text.mid(mark.from, mark.till - mark.from);
	if (source.isEmpty()) {
		return QString();
	} else if (line.cell && source.contains(u"\\|"_q)) {
		return Escaped(source, inLink);
	}
	return (formula && !source.contains(QChar('$')))
		? Markdown::InlineFormulaCopySource(source)
		: CodeSpan(source);
}

[[nodiscard]] QString WriteMarked(
		const Line &line,
		int from,
		int till,
		int index,
		bool inLink) {
	const auto &text = line.text;
	auto result = QString();
	auto pos = from;
	for (auto i = index; i != int(line.marks.size()); ++i) {
		const auto &mark = line.marks[i];
		if (mark.from >= till || pos >= till) {
			break;
		}
		const auto link = (mark.kind == MarkKind::Link);
		const auto style = IsStyle(mark.kind);
		const auto literal = !link && !style;
		auto start = std::max(mark.from, pos);
		auto end = std::min(mark.till, till);
		while (style
			&& (start < end)
			&& CanTrimStyle(line, i, start, start - 1)) {
			++start;
		}
		while (style
			&& (start < end)
			&& CanTrimStyle(line, i, end - 1, end)) {
			--end;
		}
		if (start >= end
			|| (literal && (mark.from < pos || mark.till > till))) {
			continue;
		}
		const auto before = Escaped(
			QStringView(text).mid(pos, start - pos),
			inLink);
		auto written = literal
			? WriteLiteral(line, mark, inLink)
			: WriteMarked(line, start, end, i + 1, inLink || link);
		if (link) {
			written = u"["_q
				+ written
				+ u"]("_q
				+ EscapedDestination(mark.data)
				+ u")"_q;
		} else if (style) {
			written = WriteStyle(
				mark.kind,
				written,
				TrailingDelimiter(before.isEmpty() ? result : before),
				IsWordAt(text, start - 1),
				IsWordAt(text, end));
			if (written.isEmpty()) {
				continue;
			}
		}
		result += before;
		if (result.endsWith(QChar('!')) && written.startsWith(QChar('['))) {
			result.insert(result.size() - 1, QChar('\\'));
		}
		result += written;
		pos = end;
	}
	return result + Escaped(QStringView(text).mid(pos, till - pos), inLink);
}

[[nodiscard]] QString WriteLine(const TextWithEntities &text, bool cell) {
	const auto line = Line{
		.text = text.text,
		.marks = CollectMarks(text),
		.cell = cell,
	};
	auto from = int(line.text.size());
	auto till = 0;
	const auto include = [&](int start, int end) {
		from = std::min(from, start);
		till = std::max(till, end);
	};
	for (auto i = 0; i != int(line.text.size()); ++i) {
		if (!line.text[i].isSpace()) {
			include(i, i + 1);
		}
	}
	for (const auto &mark : line.marks) {
		if (mark.kind == MarkKind::Code) {
			include(mark.from, mark.till);
		}
	}
	return (from < till)
		? WriteMarked(line, from, till, 0, false)
		: QString();
}

[[nodiscard]] QStringList WriteLines(TextWithEntities text, bool cell) {
	Markdown::ExpandInlineButtons(&text);
	Markdown::SortEntities(&text);
	auto result = QStringList();
	auto reached = EntitiesInText();
	auto index = 0;
	const auto count = int(text.entities.size());
	const auto size = int(text.text.size());
	for (auto from = 0; from <= size;) {
		const auto newline = int(text.text.indexOf(QChar('\n'), from));
		const auto next = (newline < 0) ? size : newline;
		const auto till = (next > from && text.text[next - 1] == QChar('\r'))
			? (next - 1)
			: next;
		while (index != count && text.entities.at(index).offset() < till) {
			reached.push_back(text.entities.at(index++));
		}
		auto line = tr::marked(text.text.mid(from, till - from));
		for (const auto &entity : reached) {
			const auto start = std::max(entity.offset(), from);
			const auto end = std::min(entity.offset() + entity.length(), till);
			if (start < end) {
				line.entities.push_back(EntityInText(
					entity.type(),
					start - from,
					end - start,
					entity.data()));
			}
		}
		reached.erase(
			ranges::remove_if(reached, [&](const EntityInText &entity) {
				return (entity.offset() + entity.length() <= next);
			}),
			reached.end());
		result.push_back(WriteLine(line, cell));
		from = next + 1;
	}
	return result;
}

[[nodiscard]] QString WriteParagraphs(const TextWithEntities &text) {
	auto result = QString();
	auto separator = QString();
	for (const auto &line : WriteLines(text, false)) {
		if (line.isEmpty()) {
			separator = u"\n\n"_q;
		} else {
			AppendWritten(&result, EscapeLineStart(line), separator);
			separator = u"\\\n"_q;
		}
	}
	return result;
}

[[nodiscard]] QString WriteCell(const TextWithEntities &text) {
	return WriteLines(text, true).join(u"<br>"_q).replace(
		QChar('|'),
		u"\\|"_q);
}

[[nodiscard]] QString WriteHeading(const Block &block) {
	static const auto Closing = QRegularExpression(u"(?<!\\S)#+$"_q);
	auto title = QString();
	for (const auto &line : WriteLines(block.text.text, false)) {
		AppendWritten(&title, line, u" "_q);
	}
	if (title.isEmpty()) {
		return QString();
	}
	const auto closing = title.indexOf(Closing);
	if (closing >= 0) {
		title.insert(closing, QChar('\\'));
	}
	const auto level = std::clamp(block.headingLevel, 1, 6);
	return QString(level, QChar('#')) + QChar(' ') + title;
}

[[nodiscard]] QString Prefixed(
		const QString &text,
		const QString &first,
		const QString &rest) {
	auto lines = text.split(QChar('\n'));
	for (auto i = 0; i != int(lines.size()); ++i) {
		lines[i].prepend(!i
			? first
			: lines[i].isEmpty()
			? rest.trimmed()
			: rest);
	}
	return lines.join(QChar('\n'));
}

[[nodiscard]] QString WriteCode(const Block &block) {
	auto text = block.text.text;
	Markdown::ExpandInlineTextObjects(&text, false);
	return CodeFence(text.text, Markdown::FirstInfoToken(block.language));
}

[[nodiscard]] QString WriteQuote(
		const Block &block,
		const TableLimits &tableLimits) {
	auto result = WriteParagraphs(block.text.text);
	AppendBlocks(&result, block.blocks, tableLimits);
	AppendWritten(&result, WriteParagraphs(block.caption.text));
	return result.isEmpty() ? result : Prefixed(result, u"> "_q, u"> "_q);
}

[[nodiscard]] bool StartsWithParagraph(const RichPage::ListItem &item) {
	if (!WriteParagraphs(item.text.text).isEmpty()) {
		return true;
	}
	for (const auto &block : item.blocks) {
		if (block.kind != BlockKind::Paragraph) {
			return false;
		} else if (!WriteParagraphs(block.text.text).isEmpty()) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] QString WriteListItem(
		const RichPage::ListItem &item,
		const QString &marker,
		const TableLimits &tableLimits) {
	auto body = WriteParagraphs(item.text.text);
	AppendBlocks(&body, item.blocks, tableLimits, { .listItem = true });
	if (item.taskState != RichPage::TaskState::None) {
		const auto checked = (item.taskState == RichPage::TaskState::Checked);
		const auto box = checked ? u"[x] "_q : u"[ ] "_q;
		const auto separate = !body.isEmpty() && !StartsWithParagraph(item);
		body = box + (separate ? u"\n"_q : QString()) + body;
	}
	return body.isEmpty()
		? marker
		: Prefixed(
			body,
			marker + QChar(' '),
			QString(marker.size() + 1, QChar(' ')));
}

[[nodiscard]] QString WriteList(
		const Block &block,
		bool alternate,
		const TableLimits &tableLimits) {
	const auto ordered = (block.listKind == RichPage::ListKind::Ordered);
	const auto reversed = block.orderedList.reversed;
	auto number = block.orderedList.start.value_or(
		reversed ? int(block.listItems.size()) : 1);
	auto result = QString();
	for (const auto &item : block.listItems) {
		number = std::clamp(
			item.number.value.value_or(number),
			0,
			kMaxListNumber);
		const auto marker = ordered
			? (QString::number(number) + QChar(alternate ? ')' : '.'))
			: QString(QChar(alternate ? '*' : '-'));
		AppendWritten(
			&result,
			WriteListItem(item, marker, tableLimits),
			u"\n"_q);
		number += reversed ? -1 : 1;
	}
	return result;
}

[[nodiscard]] QString WriteTable(
		const Block &block,
		const TableLimits &tableLimits) {
	auto result = WriteParagraphs(block.text.text);
	const auto grid = Editor::BuildTableGrid(block, tableLimits);
	if (!grid.columnCount) {
		return result;
	}
	using Row = std::vector<QString>;
	auto rows = std::vector<Row>(grid.rowCount, Row(grid.columnCount));
	auto separators = Row(grid.columnCount, u"---"_q);
	auto header = false;
	auto data = false;
	for (const auto &reference : grid.cells) {
		const auto &row = block.tableRows[reference.rowIndex];
		const auto &cell = row.cells[reference.cellIndex];
		const auto written = WriteCell(cell.text.text);
		if (!reference.rowFrom) {
			header = header || cell.header;
			data = data || (!cell.header && !written.isEmpty());
		}
		rows[reference.rowFrom][reference.columnFrom] = written;
		separators[reference.columnFrom]
			= (cell.alignment == RichPage::TableAlignment::Center)
			? u":---:"_q
			: (cell.alignment == RichPage::TableAlignment::Right)
			? u"---:"_q
			: u"---"_q;
	}
	if (!header || data) {
		rows.insert(begin(rows), Row(grid.columnCount));
	}
	rows.insert(begin(rows) + 1, std::move(separators));
	auto table = QString();
	for (const auto &row : rows) {
		auto line = u"|"_q;
		for (const auto &cell : row) {
			line += QChar(' ') + cell + u" |"_q;
		}
		AppendWritten(&table, line, u"\n"_q);
	}
	AppendWritten(&result, table);
	return result;
}

[[nodiscard]] QString WriteMath(const QString &formula) {
	auto lines = QStringList();
	auto opening = false;
	for (const auto &line : formula.split(QChar('\n'))) {
		const auto trimmed = line.trimmed();
		if (!trimmed.isEmpty()) {
			opening = opening || (EscapeLineStart(trimmed) != trimmed);
			lines.push_back(trimmed);
		}
	}
	if (lines.isEmpty()) {
		return QString();
	} else if (formula.contains(QChar('$'))) {
		return CodeFence(formula, u"math"_q);
	}
	return opening
		? (u"$$"_q + lines.join(QChar(' ')) + u"$$"_q)
		: (u"$$\n"_q + lines.join(QChar('\n')) + u"\n$$"_q);
}

[[nodiscard]] QString WriteMedia(const Block &block) {
	auto result = u"[ "_q
		+ Escaped(HistoryRichMediaCopyLabel(block))
		+ u" ]"_q;
	AppendWritten(&result, WriteParagraphs(block.caption.text));
	return result;
}

[[nodiscard]] QString WriteSummary(Block block) {
	auto page = RichPage();
	page.blocks.push_back(std::move(block));
	return WriteParagraphs(FlattenRichPageSummary(page, false));
}

[[nodiscard]] QString WriteEmbedPost(
		const Block &block,
		const TableLimits &tableLimits) {
	auto byline = Block{ .kind = BlockKind::AuthorDate };
	byline.text.text = tr::marked(block.author);
	byline.date = block.date;
	auto result = WriteSummary(std::move(byline));
	if (block.blocks.empty()) {
		AppendWritten(&result, WriteParagraphs(tr::marked(block.url)));
	} else {
		AppendBlocks(&result, block.blocks, tableLimits);
	}
	AppendWritten(&result, WriteParagraphs(block.caption.text));
	return result;
}

[[nodiscard]] QString WriteRelatedArticles(Block block) {
	for (auto &article : block.relatedArticles) {
		if (article.title.isEmpty()
			&& article.description.isEmpty()
			&& article.author.isEmpty()
			&& !article.publishedDate) {
			article.title = article.url;
		}
	}
	return WriteSummary(std::move(block));
}

[[nodiscard]] QString WriteBlock(
		const Block &block,
		bool alternate,
		const TableLimits &tableLimits) {
	switch (block.kind) {
	case BlockKind::Paragraph:
	case BlockKind::Footer:
	case BlockKind::Thinking:
	case BlockKind::Details:
		return WriteParagraphs(block.text.text);
	case BlockKind::Heading:
		return WriteHeading(block);
	case BlockKind::Divider:
		return u"___"_q;
	case BlockKind::Code:
		return WriteCode(block);
	case BlockKind::Quote:
		return WriteQuote(block, tableLimits);
	case BlockKind::List:
		return WriteList(block, alternate, tableLimits);
	case BlockKind::Table:
		return WriteTable(block, tableLimits);
	case BlockKind::Math:
		return WriteMath(block.formula);
	case BlockKind::Photo:
	case BlockKind::Video:
	case BlockKind::Audio:
	case BlockKind::File:
	case BlockKind::GroupedMedia:
	case BlockKind::Map:
		return WriteMedia(block);
	case BlockKind::AuthorDate:
	case BlockKind::ButtonRow:
		return WriteSummary(block);
	case BlockKind::Embed: {
		const auto caption = WriteParagraphs(block.caption.text);
		return caption.isEmpty()
			? WriteParagraphs(tr::marked(block.url))
			: caption;
	}
	case BlockKind::EmbedPost:
		return WriteEmbedPost(block, tableLimits);
	case BlockKind::Channel:
		return WriteParagraphs(tr::marked(block.channelTitle));
	case BlockKind::RelatedArticles:
		return WriteRelatedArticles(block);
	case BlockKind::Anchor:
	case BlockKind::Unsupported:
		break;
	}
	return QString();
}

[[nodiscard]] bool InterruptsParagraph(const QString &list) {
	const auto markers = std::array{ u"- "_q, u"* "_q, u"1. "_q, u"1) "_q };
	return ranges::any_of(markers, [&](const QString &marker) {
		return list.startsWith(marker);
	});
}

Siblings AppendBlocks(
		QString *to,
		const std::vector<Block> &blocks,
		const TableLimits &tableLimits,
		Siblings siblings) {
	for (const auto &block : blocks) {
		const auto list = (block.kind == BlockKind::List);
		const auto previous = siblings.previous;
		const auto alternate = list
			&& previous
			&& (previous->kind == BlockKind::List)
			&& (previous->listKind == block.listKind)
			&& !siblings.alternate;
		const auto written = WriteBlock(block, alternate, tableLimits);
		if (!written.isEmpty()) {
			const auto tight = siblings.listItem
				&& list
				&& (!previous || previous->kind == BlockKind::Paragraph)
				&& InterruptsParagraph(written);
			AppendWritten(to, written, tight ? u"\n"_q : u"\n\n"_q);
			siblings.previous = &block;
			siblings.alternate = alternate;
		}
		if (block.kind == BlockKind::Details) {
			siblings = AppendBlocks(to, block.blocks, tableLimits, siblings);
		}
	}
	return siblings;
}

} // namespace

QString RichBlocksMarkdown(
		const RichPageBlocksSlice &slice,
		const TableLimits &tableLimits) {
	auto result = QString();
	AppendBlocks(&result, slice.blocks, tableLimits);
	return result;
}

} // namespace Iv

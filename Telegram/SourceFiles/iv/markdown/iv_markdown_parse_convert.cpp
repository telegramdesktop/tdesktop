/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/markdown/iv_markdown_parse_convert.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace Iv::Markdown {
namespace {

constexpr auto kParseMemoryLimit = std::size_t(120) * 1024 * 1024;

void AddWarning(ParserState *state, QString warning) {
	if (state && state->warnings && !warning.isEmpty()) {
		state->warnings->push_back(std::move(warning));
	}
}

[[nodiscard]] const TMarkdownNode &Node(const ParsedTree &tree, int index) {
	return tree.nodes[index];
}

// cmark's getters gave empty strings for these fields, never null ones.
[[nodiscard]] QString StringOf(
		const ParsedTree &tree,
		TMarkdownString value) {
	static const auto kEmpty = char();
	const auto data = value.length
		? reinterpret_cast<const char*>(tree.strings + value.offset)
		: &kEmpty;
	return QString::fromUtf8(data, value.length);
}

[[nodiscard]] bool IsTaskListItem(const TMarkdownNode &node) {
	return (node.type == TMARKDOWN_NODE_ITEM)
		&& (node.extension == TMARKDOWN_EXT_TASKLIST);
}

[[nodiscard]] QString NodeTypeName(const TMarkdownNode &node) {
	switch (node.type) {
	case TMARKDOWN_NODE_NONE: return u"none"_q;
	case TMARKDOWN_NODE_DOCUMENT: return u"document"_q;
	case TMARKDOWN_NODE_BLOCK_QUOTE: return u"block_quote"_q;
	case TMARKDOWN_NODE_LIST: return u"list"_q;
	case TMARKDOWN_NODE_ITEM: return u"item"_q;
	case TMARKDOWN_NODE_CODE_BLOCK: return u"code_block"_q;
	case TMARKDOWN_NODE_HTML_BLOCK: return u"html_block"_q;
	case TMARKDOWN_NODE_CUSTOM_BLOCK: return u"custom_block"_q;
	case TMARKDOWN_NODE_PARAGRAPH: return u"paragraph"_q;
	case TMARKDOWN_NODE_HEADING: return u"heading"_q;
	case TMARKDOWN_NODE_THEMATIC_BREAK: return u"thematic_break"_q;
	case TMARKDOWN_NODE_FOOTNOTE_DEFINITION: return u"footnote_definition"_q;
	case TMARKDOWN_NODE_TABLE: return u"table"_q;
	case TMARKDOWN_NODE_TABLE_ROW:
		return node.table_header ? u"table_header"_q : u"table_row"_q;
	case TMARKDOWN_NODE_TABLE_CELL: return u"table_cell"_q;
	case TMARKDOWN_NODE_TEXT: return u"text"_q;
	case TMARKDOWN_NODE_SOFTBREAK: return u"softbreak"_q;
	case TMARKDOWN_NODE_LINEBREAK: return u"linebreak"_q;
	case TMARKDOWN_NODE_CODE: return u"code"_q;
	case TMARKDOWN_NODE_HTML_INLINE: return u"html_inline"_q;
	case TMARKDOWN_NODE_CUSTOM_INLINE: return u"custom_inline"_q;
	case TMARKDOWN_NODE_EMPH: return u"emph"_q;
	case TMARKDOWN_NODE_STRONG: return u"strong"_q;
	case TMARKDOWN_NODE_LINK: return u"link"_q;
	case TMARKDOWN_NODE_IMAGE: return u"image"_q;
	case TMARKDOWN_NODE_FOOTNOTE_REFERENCE: return u"footnote_reference"_q;
	case TMARKDOWN_NODE_STRIKETHROUGH: return u"strikethrough"_q;
	}
	return u"unknown"_q;
}

[[nodiscard]] SourceRange NodeRange(
		const TMarkdownNode &node,
		const std::vector<int> &lineStarts,
		int sourceSize) {
	return RangeFromLineColumns(
		lineStarts,
		sourceSize,
		node.start_line,
		node.start_column,
		node.end_line,
		node.end_column);
}

[[nodiscard]] QString SourceSlice(
		const QByteArray &source,
		const SourceRange &range) {
	if (!range.available) {
		return QString();
	}
	const auto sourceSize = static_cast<int>(source.size());
	const auto start = std::clamp(range.startOffset, 0, sourceSize);
	const auto end = std::clamp(range.endOffset, start, sourceSize);
	const auto slice = source.mid(start, end - start);
	return QString::fromUtf8(slice.constData(), slice.size());
}

template <std::size_t Size>
[[nodiscard]] bool IsAnyKind(
		const QString &kind,
		const std::array<QString, Size> &values) {
	for (const auto &value : values) {
		if (kind == value) {
			return true;
		}
	}
	return false;
}

void MarkMaskRange(std::vector<bool> *mask, const SourceRange &range) {
	if (!mask || !range.available) {
		return;
	}
	const auto size = static_cast<int>(mask->size());
	const auto start = std::clamp(range.startOffset, 0, size);
	const auto end = std::clamp(range.endOffset, start, size);
	for (auto i = start; i != end; ++i) {
		(*mask)[i] = true;
	}
}

[[nodiscard]] bool IsMathMaskedNode(const TMarkdownNode &node) {
	switch (node.type) {
	case TMARKDOWN_NODE_CODE:
	case TMARKDOWN_NODE_CODE_BLOCK:
	case TMARKDOWN_NODE_HTML_INLINE:
	case TMARKDOWN_NODE_HTML_BLOCK:
		return true;
	}
	return false;
}

[[nodiscard]] bool IsBlockForMathParent(const QString &kind) {
	static const auto kBlockKinds = std::array{
		u"paragraph"_q,
		u"heading"_q,
		u"list"_q,
		u"item"_q,
		u"block_quote"_q,
		u"code_block"_q,
		u"html_block"_q,
		u"thematic_break"_q,
		u"table"_q,
		u"table_header"_q,
		u"table_row"_q,
		u"table_cell"_q,
		u"footnote_definition"_q,
	};
	return IsAnyKind(kind, kBlockKinds);
}

void RecordCapabilities(
		const TMarkdownNode &node,
		const QString &kind,
		ParserState *state) {
	if (!state || !state->stats) {
		return;
	}
	static const auto kTableKinds = std::array{
		u"table"_q,
		u"table_header"_q,
		u"table_row"_q,
		u"table_cell"_q,
	};
	if (IsAnyKind(kind, kTableKinds)) {
		state->stats->tablesSeen = true;
	}
	if (IsTaskListItem(node)) {
		state->stats->taskListsSeen = true;
	}
	if (kind == u"strikethrough"_q) {
		state->stats->strikethroughSeen = true;
	} else if (kind == u"footnote_reference"_q
		|| kind == u"footnote_definition"_q) {
		state->stats->footnotesSeen = true;
	}
}

[[nodiscard]] bool FailScanMetadata(ParserState *state, QString error) {
	if (state) {
		state->error = std::move(error);
		state->failed = true;
	}
	return false;
}

[[nodiscard]] NodeKind NodeKindFor(const TMarkdownNode &node) {
	switch (node.type) {
	case TMARKDOWN_NODE_DOCUMENT: return NodeKind::Document;
	case TMARKDOWN_NODE_BLOCK_QUOTE: return NodeKind::Blockquote;
	case TMARKDOWN_NODE_LIST: return NodeKind::List;
	case TMARKDOWN_NODE_ITEM: return NodeKind::ListItem;
	case TMARKDOWN_NODE_CODE_BLOCK: return NodeKind::CodeBlock;
	case TMARKDOWN_NODE_HTML_BLOCK: return NodeKind::HtmlBlock;
	case TMARKDOWN_NODE_PARAGRAPH: return NodeKind::Paragraph;
	case TMARKDOWN_NODE_HEADING: return NodeKind::Heading;
	case TMARKDOWN_NODE_THEMATIC_BREAK: return NodeKind::ThematicBreak;
	case TMARKDOWN_NODE_FOOTNOTE_DEFINITION:
		return NodeKind::FootnoteDefinition;
	case TMARKDOWN_NODE_TABLE: return NodeKind::Table;
	case TMARKDOWN_NODE_TABLE_ROW: return NodeKind::TableRow;
	case TMARKDOWN_NODE_TABLE_CELL: return NodeKind::TableCell;
	case TMARKDOWN_NODE_TEXT: return NodeKind::Text;
	case TMARKDOWN_NODE_SOFTBREAK: return NodeKind::SoftBreak;
	case TMARKDOWN_NODE_LINEBREAK: return NodeKind::LineBreak;
	case TMARKDOWN_NODE_CODE: return NodeKind::InlineCode;
	case TMARKDOWN_NODE_HTML_INLINE: return NodeKind::HtmlInline;
	case TMARKDOWN_NODE_EMPH: return NodeKind::Emphasis;
	case TMARKDOWN_NODE_STRONG: return NodeKind::Strong;
	case TMARKDOWN_NODE_LINK: return NodeKind::Link;
	case TMARKDOWN_NODE_FOOTNOTE_REFERENCE:
		return NodeKind::FootnoteReference;
	case TMARKDOWN_NODE_STRIKETHROUGH: return NodeKind::Strike;
	}
	return NodeKind::Unsupported;
}

[[nodiscard]] ListKind ListKindFor(const TMarkdownNode &node) {
	return (node.list_type == TMARKDOWN_ORDERED_LIST)
		? ListKind::Ordered
		: ListKind::Bullet;
}

[[nodiscard]] ListDelimiter ListDelimiterFor(const TMarkdownNode &node) {
	switch (node.list_delimiter) {
	case TMARKDOWN_PERIOD_DELIM: return ListDelimiter::Period;
	case TMARKDOWN_PAREN_DELIM: return ListDelimiter::Parenthesis;
	}
	return ListDelimiter::None;
}

[[nodiscard]] TaskState TaskStateFor(const TMarkdownNode &node) {
	if (!IsTaskListItem(node)) {
		return TaskState::None;
	}
	return node.task_checked ? TaskState::Checked : TaskState::Unchecked;
}

[[nodiscard]] TableAlignment TableAlignmentFor(uint8_t value) {
	switch (value) {
	case 'l': return TableAlignment::Left;
	case 'c': return TableAlignment::Center;
	case 'r': return TableAlignment::Right;
	default: return TableAlignment::None;
	}
}

[[nodiscard]] std::vector<TableAlignment> TableAlignmentsFor(
		const ParsedTree &tree,
		const TMarkdownNode &node) {
	auto result = std::vector<TableAlignment>();
	const auto columns = node.alignments.length;
	result.reserve(columns);
	for (auto i = uint32_t(0); i != columns; ++i) {
		result.push_back(TableAlignmentFor(
			tree.strings[node.alignments.offset + i]));
	}
	return result;
}

[[nodiscard]] int TableCellColumn(const ParsedTree &tree, int index) {
	auto result = 0;
	for (auto previous = Node(tree, index).prev; previous >= 0;) {
		const auto &node = Node(tree, previous);
		if (NodeKindFor(node) == NodeKind::TableCell) {
			++result;
		}
		previous = node.prev;
	}
	return result;
}

[[nodiscard]] QString ExtractFootnoteLabel(
		QString raw,
		bool definition) {
	raw = raw.trimmed();
	if (!raw.startsWith(u"[^"_q)) {
		return QString();
	}
	const auto closing = raw.indexOf(u']');
	if (closing <= 2) {
		return QString();
	}
	if (definition && (closing + 1 >= raw.size() || raw[closing + 1] != u':')) {
		return QString();
	}
	return raw.mid(2, closing - 2).trimmed();
}

[[nodiscard]] bool ParseDetailsOpenAttribute(QString raw) {
	raw = raw.trimmed().toLower();
	if (raw.isEmpty()) {
		return false;
	}
	return (raw == u"open"_q)
		|| (raw == u"open=\"\""_q)
		|| (raw == u"open=''"_q)
		|| (raw == u"open=\"open\""_q)
		|| (raw == u"open='open'"_q);
}

[[nodiscard]] ParsedDetailsBlock ParseDetailsBlock(QString raw) {
	auto result = ParsedDetailsBlock();
	raw = raw.trimmed();
	if (!raw.startsWith(u"<details"_q, Qt::CaseInsensitive)
		|| !raw.endsWith(u"</details>"_q, Qt::CaseInsensitive)) {
		return result;
	}
	const auto openingEnd = raw.indexOf(QChar('>'));
	if (openingEnd < 0) {
		return result;
	}
	const auto openingAttributes = raw.mid(8, openingEnd - 8);
	if (!openingAttributes.trimmed().isEmpty()
		&& !ParseDetailsOpenAttribute(openingAttributes)) {
		return result;
	}
	result.open = ParseDetailsOpenAttribute(openingAttributes);
	auto inner = raw.mid(
		openingEnd + 1,
		raw.size() - openingEnd - 11);
	if (inner.contains(u"<details"_q, Qt::CaseInsensitive)) {
		return result;
	}
	inner = inner.trimmed();
	if (!inner.startsWith(u"<summary>"_q, Qt::CaseInsensitive)) {
		return result;
	}
	const auto summaryClosing = inner.indexOf(
		u"</summary>"_q,
		0,
		Qt::CaseInsensitive);
	if (summaryClosing < 0) {
		return result;
	}
	result.summary = inner.mid(9, summaryClosing - 9).trimmed();
	result.body = inner.mid(summaryClosing + 10).trimmed();
	result.ok = !result.summary.isEmpty();
	return result;
}

[[nodiscard]] QString PlainText(const MarkdownNode &node) {
	auto result = node.text;
	for (const auto &child : node.children) {
		result.append(PlainText(child));
	}
	return result;
}

[[nodiscard]] bool LinkLooksAutolink(const MarkdownNode &node) {
	const auto text = PlainText(node);
	if (text.isEmpty() || node.url.isEmpty()) {
		return false;
	}
	if (text == node.url) {
		return true;
	}
	const auto mailto = u"mailto:"_q;
	return node.url.startsWith(mailto, Qt::CaseInsensitive)
		&& text == node.url.mid(mailto.size());
}

void FillNodeAttributes(
		const ParsedTree &tree,
		int index,
		ParserState *state,
		MarkdownNode *out) {
	const auto &node = Node(tree, index);
	switch (out->kind) {
	case NodeKind::Text:
	case NodeKind::InlineCode:
		out->text = StringOf(tree, node.literal);
		break;
	case NodeKind::CodeBlock:
		out->text = StringOf(tree, node.literal);
		out->info = StringOf(tree, node.info);
		break;
	case NodeKind::HtmlBlock: {
		out->raw = StringOf(tree, node.literal);
		const auto trimmed = out->raw.trimmed();
		if (trimmed.startsWith(u"<!--"_q) && trimmed.endsWith(u"-->"_q)) {
			out->htmlBlockKind = HtmlBlockKind::Comment;
		} else if (trimmed.startsWith(u"<details"_q, Qt::CaseInsensitive)) {
			const auto details = ParseDetailsBlock(out->raw);
			if (details.ok) {
				out->htmlBlockKind = HtmlBlockKind::Details;
				out->detailsSummary = details.summary;
				out->detailsBody = details.body;
				out->detailsOpen = details.open;
			} else {
				out->htmlBlockKind = HtmlBlockKind::Unsupported;
				AddWarning(
					state,
					u"Malformed details block at %1:%2"_q.arg(
						out->range.startLine
					).arg(
						out->range.startColumn));
			}
		} else if (!trimmed.isEmpty()) {
			out->htmlBlockKind = HtmlBlockKind::Unsupported;
			AddWarning(
				state,
				u"Unsupported HTML block at %1:%2"_q.arg(
					out->range.startLine
				).arg(
					out->range.startColumn));
		}
	} break;
	case NodeKind::HtmlInline:
		out->raw = StringOf(tree, node.literal);
		break;
	case NodeKind::SoftBreak:
	case NodeKind::LineBreak:
		out->text = u"\n"_q;
		break;
	case NodeKind::Heading:
		out->headingLevel = node.heading_level;
		break;
	case NodeKind::List:
		out->listKind = ListKindFor(node);
		out->listDelimiter = ListDelimiterFor(node);
		out->listStart = node.list_start;
		out->tight = (node.list_tight != 0);
		break;
	case NodeKind::ListItem:
		out->taskState = TaskStateFor(node);
		break;
	case NodeKind::Table:
		out->tableAlignments = TableAlignmentsFor(tree, node);
		break;
	case NodeKind::TableRow:
		out->tableHeader = (node.table_header != 0);
		break;
	case NodeKind::TableCell:
		out->tableColumn = TableCellColumn(tree, index);
		break;
	case NodeKind::Link:
		out->url = StringOf(tree, node.url);
		out->title = StringOf(tree, node.title);
		break;
	case NodeKind::FootnoteReference:
		out->raw = SourceSlice(state->normalizedSource, out->range);
		if (node.footnote_definition >= 0) {
			out->footnoteLabel = StringOf(
				tree,
				Node(tree, node.footnote_definition).literal);
		}
		if (out->footnoteLabel.isEmpty()) {
			out->footnoteLabel = ExtractFootnoteLabel(out->raw, false);
		}
		break;
	case NodeKind::FootnoteDefinition:
		out->raw = SourceSlice(state->normalizedSource, out->range);
		out->footnoteLabel = StringOf(tree, node.literal);
		if (out->footnoteLabel.isEmpty()) {
			out->footnoteLabel = ExtractFootnoteLabel(out->raw, true);
		}
		break;
	default:
		break;
	}
}

} // namespace

void DocumentDeleter::operator()(TMarkdownDocument *document) const {
	tmarkdown_free(document);
}

BudgetedParseResult RunBudgetedParse(
		const QByteArray &source,
		uint32_t parserOptions) {
	auto document = DocumentPointer(tmarkdown_parse(
		reinterpret_cast<const uint8_t*>(source.constData()),
		std::size_t(source.size()),
		parserOptions,
		TMARKDOWN_EXT_ALL,
		kParseMemoryLimit));
	auto result = BudgetedParseResult();
	const auto status = tmarkdown_status(document.get());
	result.overMemoryLimit = (status == TMARKDOWN_MEMORY_LIMIT);
	if (status != TMARKDOWN_OK) {
		return result;
	}
	auto count = std::size_t();
	const auto nodes = tmarkdown_nodes(document.get(), &count);
	if (!nodes
		|| !count
		|| count > std::size_t(std::numeric_limits<int>::max())) {
		return result;
	}
	result.tree.nodes = nodes;
	result.tree.count = int(count);
	result.tree.strings = tmarkdown_strings(document.get(), nullptr);
	result.tree.document = std::move(document);
	return result;
}

bool CollectScanMetadata(
		const ParsedTree &tree,
		int index,
		ParserState *state,
		int depth) {
	const auto &limits = ParseLimitsForIv();
	if (index < 0 || index >= tree.count || !state || state->failed) {
		return false;
	}
	if (state->stats) {
		state->stats->maxDepth = std::max(state->stats->maxDepth, depth);
	}
	if (depth > limits.maxNesting) {
		return FailScanMetadata(state, u"cmark-nesting-too-deep"_q);
	}
	if (state->stats) {
		++state->stats->cmarkNodeCount;
		if (state->stats->cmarkNodeCount > limits.maxCmarkNodes) {
			return FailScanMetadata(state, u"too-many-cmark-nodes"_q);
		}
	}
	const auto &node = Node(tree, index);
	const auto kind = NodeTypeName(node);
	RecordCapabilities(node, kind, state);
	const auto range = NodeRange(
		node,
		state->lineStarts,
		static_cast<int>(state->normalizedSource.size()));
	if (IsBlockForMathParent(kind) && state->scanBlocks) {
		state->scanBlocks->push_back(MathScanBlock{ range, kind });
	}
	if (IsMathMaskedNode(node)) {
		MarkMaskRange(state->mask, range);
	}
	for (auto child = node.first_child; child >= 0;) {
		const auto next = Node(tree, child).next;
		if (!CollectScanMetadata(tree, child, state, depth + 1)) {
			return false;
		}
		child = next;
	}
	return true;
}

QString NormalizeParsedFragmentId(QString fragment) {
	fragment = QString::fromUtf8(
		QByteArray::fromPercentEncoding(fragment.toUtf8()));
	fragment = fragment.trimmed().toLower();
	while (fragment.startsWith(u"#"_q)) {
		fragment.remove(0, 1);
	}
	return fragment;
}

bool ConvertNode(
		const ParsedTree &tree,
		int index,
		ParserState *state,
		int depth,
		MarkdownNode *out) {
	const auto &limits = ParseLimitsForIv();
	if (index < 0 || index >= tree.count || !state || !out || state->failed) {
		return false;
	}
	if (depth > limits.maxNesting) {
		return FailScanMetadata(state, u"cmark-nesting-too-deep"_q);
	}
	const auto &node = Node(tree, index);
	out->kind = NodeKindFor(node);
	out->range = NodeRange(
		node,
		state->lineStarts,
		static_cast<int>(state->normalizedSource.size()));
	if (out->kind == NodeKind::Unsupported) {
		out->unsupportedKind = NodeTypeName(node);
		out->raw = SourceSlice(state->normalizedSource, out->range);
	}
	FillNodeAttributes(tree, index, state, out);
	for (auto child = node.first_child; child >= 0;) {
		const auto next = Node(tree, child).next;
		auto converted = MarkdownNode();
		if (!ConvertNode(tree, child, state, depth + 1, &converted)) {
			return false;
		}
		out->children.push_back(std::move(converted));
		child = next;
	}
	if (out->kind == NodeKind::Link) {
		out->autolink = LinkLooksAutolink(*out);
		if (out->autolink && state->stats) {
			state->stats->autolinksSeen = true;
		}
	}
	if (state->stats) {
		++state->stats->convertedNodeCount;
	}
	return true;
}

} // namespace Iv::Markdown

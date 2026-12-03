/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "iv/markdown/iv_markdown_math.h"
#include "iv/markdown/iv_markdown_parse.h"

#include <tmarkdown.h>

#include <memory>
#include <vector>

namespace Iv::Markdown {

struct DocumentDeleter {
	void operator()(TMarkdownDocument *document) const;
};

using DocumentPointer = std::unique_ptr<TMarkdownDocument, DocumentDeleter>;

struct ParsedTree {
	DocumentPointer document;
	const TMarkdownNode *nodes = nullptr;
	int count = 0;
	const uint8_t *strings = nullptr;
};

struct ParserState {
	const QByteArray &normalizedSource;
	const std::vector<int> &lineStarts;
	std::vector<bool> *mask = nullptr;
	std::vector<MathScanBlock> *scanBlocks = nullptr;
	ParseStats *stats = nullptr;
	QStringList *warnings = nullptr;
	QString error;
	bool failed = false;
};

struct ParsedDetailsBlock {
	QString summary;
	QString body;
	bool open = false;
	bool ok = false;
};

struct BudgetedParseResult {
	ParsedTree tree;
	bool overMemoryLimit = false;
};

// tmarkdown drops a parse past the limit, so hostile input can't hold GBs.
[[nodiscard]] BudgetedParseResult RunBudgetedParse(
	const QByteArray &source,
	uint32_t parserOptions);

[[nodiscard]] bool CollectScanMetadata(
	const ParsedTree &tree,
	int node,
	ParserState *state,
	int depth);
[[nodiscard]] QString NormalizeParsedFragmentId(QString fragment);
[[nodiscard]] bool ConvertNode(
	const ParsedTree &tree,
	int node,
	ParserState *state,
	int depth,
	MarkdownNode *out);

} // namespace Iv::Markdown

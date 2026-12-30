/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "history/history_item_reply_markup.h"
#include "ui/text/text_entity.h"

#include <QtCore/QByteArray>

#include <memory>
#include <optional>
#include <vector>

class DocumentData;
class PhotoData;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Iv {

class RichQuoteModel;

// Copies and moves never carry a model to a page it was not built for.
class RichQuoteModelSlot final {
public:
	RichQuoteModelSlot() noexcept;
	RichQuoteModelSlot(const RichQuoteModelSlot &other) noexcept;
	RichQuoteModelSlot(RichQuoteModelSlot &&other) noexcept;
	RichQuoteModelSlot &operator=(const RichQuoteModelSlot &other) noexcept;
	RichQuoteModelSlot &operator=(RichQuoteModelSlot &&other) noexcept;
	~RichQuoteModelSlot();

	[[nodiscard]] const RichQuoteModel *get() const {
		return _model.get();
	}
	void set(std::unique_ptr<const RichQuoteModel> model);

	friend inline bool operator==(
			const RichQuoteModelSlot &,
			const RichQuoteModelSlot &) {
		return true;
	}

private:
	std::unique_ptr<const RichQuoteModel> _model;

};

struct RichPage {
	static constexpr auto kCollageMaxItems = 10;

	struct RichText {
		TextWithEntities text;
		QString anchorId;
		std::vector<QString> anchorIds;

		friend inline bool operator==(
			const RichText &,
			const RichText &) = default;
	};
	enum class BlockKind : uchar {
		Unsupported,
		Heading,
		Paragraph,
		Footer,
		Thinking,
		AuthorDate,
		Code,
		Divider,
		Anchor,
		ButtonRow,
		List,
		Quote,
		Photo,
		Video,
		Embed,
		EmbedPost,
		GroupedMedia,
		Channel,
		Audio,
		File,
		Math,
		Table,
		Details,
		RelatedArticles,
		Map,
	};
	enum class ListKind : uchar {
		Bullet,
		Ordered,
	};
	enum class TaskState : uchar {
		None,
		Unchecked,
		Checked,
	};
	struct OrderedListData {
		bool reversed = false;
		std::optional<int> start;
		std::optional<QString> type;

		friend inline bool operator==(
			const OrderedListData &,
			const OrderedListData &) = default;
	};
	struct OrderedListItemData {
		std::optional<QString> num;
		std::optional<int> value;
		std::optional<QString> type;

		[[nodiscard]] bool isEmpty() const {
			return !num.has_value() || num->isEmpty();
		}
		[[nodiscard]] bool hasRawText() const {
			return num.has_value() && !num->isEmpty();
		}
		[[nodiscard]] QString rawText() const {
			return num.value_or(QString());
		}
		operator QString() const {
			return rawText();
		}

		friend inline bool operator==(
			const OrderedListItemData &,
			const OrderedListItemData &) = default;
	};
	enum class GroupedMediaIntent : uchar {
		Collage,
		Slideshow,
	};
	enum class TableAlignment : uchar {
		Left,
		Center,
		Right,
	};
	enum class TableVerticalAlignment : uchar {
		Top,
		Middle,
		Bottom,
	};
	struct Block;
	struct ListItem {
		TaskState taskState = TaskState::None;
		OrderedListItemData number;
		QString anchorId;
		RichText text;
		std::vector<Block> blocks;

		friend inline bool operator==(
			const ListItem &,
			const ListItem &) = default;
	};
	struct GroupedMediaItem {
		BlockKind kind = BlockKind::Unsupported;
		PhotoData *photo = nullptr;
		DocumentData *document = nullptr;
		uint64 photoId = 0;
		uint64 documentId = 0;
		int width = 0;
		int height = 0;
		bool autoplay = false;
		bool loop = false;
		bool spoiler = false;

		friend inline bool operator==(
			const GroupedMediaItem &,
			const GroupedMediaItem &) = default;
	};
	struct TableCell {
		RichText text;
		int colspan = 1;
		int rowspan = 1;
		bool header = false;
		TableAlignment alignment = TableAlignment::Left;
		TableVerticalAlignment verticalAlignment
			= TableVerticalAlignment::Top;

		friend inline bool operator==(
			const TableCell &,
			const TableCell &) = default;
	};
	struct TableRow {
		std::vector<TableCell> cells;

		friend inline bool operator==(
			const TableRow &,
			const TableRow &) = default;
	};
	struct RelatedArticle {
		QString url;
		uint64 webpageId = 0;
		PhotoData *photo = nullptr;
		uint64 photoId = 0;
		QString title;
		QString description;
		QString author;
		TimeId publishedDate = 0;

		friend inline bool operator==(
			const RelatedArticle &,
			const RelatedArticle &) = default;
	};
	enum class ButtonAlignment : uchar {
		Stretch,
		Left,
		Center,
		Right,
	};
	struct Button {
		RichText text;
		HistoryMessageMarkupButton button = HistoryMessageMarkupButton(
			HistoryMessageMarkupButton::Type::Disabled,
			QString(),
			{});

		friend inline bool operator==(
			const Button &,
			const Button &) = default;
	};
	struct Block {
		BlockKind kind = BlockKind::Unsupported;
		QString anchorId;
		RichText text;
		RichText caption;
		QString language;
		QString formula;
		QString url;
		QByteArray html;
		QString author;
		QString username;
		QString channelTitle;
		QString audioTitle;
		QString audioPerformer;
		QString fileName;
		TimeId date = 0;
		int audioDuration = 0;
		int headingLevel = 0;
		int width = 0;
		int height = 0;
		int zoom = 0;
		uint64 photoId = 0;
		uint64 documentId = 0;
		uint64 channelId = 0;
		bool fullWidth = false;
		bool fixedHeight = false;
		bool allowScrolling = false;
		bool autoplay = false;
		bool loop = false;
		bool spoiler = false;
		bool open = false;
		bool bordered = false;
		bool striped = false;
		bool compact = false;
		bool pullquote = false;
		bool collapsed = false;
		ListKind listKind = ListKind::Bullet;
		OrderedListData orderedList;
		GroupedMediaIntent mediaIntent = GroupedMediaIntent::Collage;
		ButtonAlignment buttonAlignment = ButtonAlignment::Stretch;
		PhotoData *photo = nullptr;
		DocumentData *document = nullptr;
		PeerData *peer = nullptr;
		float64 latitude = 0.;
		float64 longitude = 0.;
		uint64 accessHash = 0;
		std::vector<Block> blocks;
		std::vector<ListItem> listItems;
		std::vector<GroupedMediaItem> mediaItems;
		std::vector<TableRow> tableRows;
		std::vector<RelatedArticle> relatedArticles;
		std::vector<Button> buttons;

		friend inline bool operator==(
			const Block &,
			const Block &) = default;
	};
	QString url;
	bool rtl = false;
	bool part = false;
	int views = 0;
	std::vector<Block> blocks;
	RichQuoteModelSlot quoteModel;

	friend inline bool operator==(
		const RichPage &,
		const RichPage &) = default;
};

struct RichPageBlocksSlice {
	std::vector<RichPage::Block> blocks;
	bool rtl = false;

	[[nodiscard]] bool empty() const {
		return blocks.empty();
	}
};

enum class RichCopyFormat : uchar {
	Text,
	Markdown,
	Html,
};

struct RichMessageLimits {
	int lengthLimit = 32768;
	int maxBlocks = 500;
	int maxDepth = 16;
	int maxMedia = 50;
	int maxTableCols = 20;
	int maxButtons = 8;
};

enum class RichMessageLimitError : unsigned char {
	Length,
	Blocks,
	Depth,
	Media,
	TableColumns,
	Buttons,
};

struct RichPageLinkUrl {
	QString url;
	uint64 webpageId = 0;
};

struct RichQuote {
	MTPVector<MTPRichText> fragments;
	std::optional<int> offset;
	TextWithEntities text;
};

enum class RichParseMode : uchar {
	Normal, // textDiff is resolved to the updated text.
	DisplayTextDiff, // textDiff shows old and new text with highlights.
	Quotable, // Normal text, plus the model that locates reply quotes.
};

// Special text color indices used for textDiff display, right after
// the eight syntax highlight colors and the native IV link color.
inline constexpr auto kTextDiffInsertedColorIndex = 10;
inline constexpr auto kTextDiffDeletedColorIndex = 11;

[[nodiscard]] inline QString RichExportGeneratorMarker() {
	return u"Telegram Desktop rich message export"_q;
}

[[nodiscard]] RichMessageLimits ResolveRichMessageLimits(
	not_null<Main::Session*> session);
[[nodiscard]] std::vector<RichPage::Block> SplitGroupedMediaBlock(
	RichPage::Block block);
[[nodiscard]] bool RichPagesEqual(
	const RichPage &a,
	const RichPage &b);
[[nodiscard]] std::optional<RichMessageLimitError> ValidateRichMessage(
	const RichPage &page,
	const RichMessageLimits &limits);
[[nodiscard]] int CountRichPageBlocks(const RichPage &page);
[[nodiscard]] QString EncodeRichPageLinkUrl(
	const QString &url,
	uint64 webpageId);
[[nodiscard]] std::optional<RichPageLinkUrl> DecodeRichPageLinkUrl(
	const QString &data);
[[nodiscard]] std::shared_ptr<const RichPage> ParseRichPage(
	not_null<Main::Session*> session,
	const MTPRichMessage &message,
	RichParseMode mode = RichParseMode::Normal);
[[nodiscard]] std::shared_ptr<const RichPage> ParseRichPage(
	not_null<Main::Session*> session,
	const MTPPage &page);
[[nodiscard]] std::shared_ptr<const RichPage> ParseRichPage(
	not_null<Main::Session*> session,
	const MTPDwebPage &webpage);
[[nodiscard]] std::shared_ptr<const RichQuote> ParseRichQuote(
	not_null<Main::Session*> session,
	const MTPVector<MTPRichText> &fragments,
	std::optional<int> offset);
[[nodiscard]] std::optional<TextWithEntities> SerializeAsSimple(
	const RichPage &page,
	not_null<Main::Session*> session);
[[nodiscard]] bool CanSerializeAsSimple(
	const RichPage &page,
	not_null<Main::Session*> session);
[[nodiscard]] bool RichPageUsesPremiumFormatting(const RichPage &page);
[[nodiscard]] bool RichPageIsFlattenSafe(const RichPage &page);
[[nodiscard]] RichPage SplitTextIntoRichPage(TextWithEntities text);
[[nodiscard]] RichPage SplitTextIntoRichPage(const TextWithTags &text);
[[nodiscard]] TextWithEntities FlattenRichPageSummary(
	const RichPage &page,
	bool emptyFallback = true);
[[nodiscard]] TextWithEntities FlattenRichPageSummary(
	const std::shared_ptr<const RichPage> &page,
	bool emptyFallback = true);
[[nodiscard]] TextWithEntities FlattenRichPageToSimpleText(
	const RichPage &page,
	bool emptyFallback = true);
[[nodiscard]] bool DetermineRichPageRtl(const RichPage &page);
[[nodiscard]] std::vector<not_null<DocumentData*>> CollectRichPageAudio(
	const RichPage &page);
[[nodiscard]] Main::Session *RichBlocksMediaSession(
	const std::vector<RichPage::Block> &blocks);
[[nodiscard]] Main::Session *RichListItemsMediaSession(
	const std::vector<RichPage::ListItem> &items);
[[nodiscard]] bool RichDocumentIsAudio(DocumentData *document);
[[nodiscard]] bool RichBlockIsDocumentRow(RichPage::BlockKind kind);
[[nodiscard]] bool RichBlockquoteIsCollapsible(const RichPage::Block &block);
[[nodiscard]] bool OrderedRomanSupported(int value);

} // namespace Iv

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/src/display_list.h"
#include "emoji.h"

#include <map>

class QBrush;
class QPaintDevice;
class QPainter;
class QPainterPath;
class QTransform;

namespace Tgw {

class EmojiAccount;
class QtBackend;
class RecordDevice;
struct EmojiCell;
struct PageGlyphs;
struct QtFont;

enum class PageCut : uchar {
	Free,
	Rounded,
	Banded,
	Whole,
};

enum class PageFetch : uchar {
	Exact,
	Sampled,
	Opaque,
	Translucent,
};

struct PageCorners {
	float64 top = 0.;
	float64 bottom = 0.;
};

struct PageShape {
	QRectF rect;
	PageCut cut = PageCut::Free;
	QRectF within;
	QRectF extent;
	QRectF outline;
	PageCorners corners;
	float64 support = 0.;
	PageFetch fetch = PageFetch::Exact;
	bool fixed = false;
};

struct PageClip {
	QRectF rect;
	PageCut cut = PageCut::Free;
	PageCorners corners;
	bool fixed = false;
	bool covers = false;
};

struct PageTexts {
	struct Key {
		int font = 0;
		std::array<uint64, 4> linear = {};
		std::string text;

		friend inline auto operator<=>(const Key &, const Key &) = default;
	};
	struct Ink {
		QRectF rect;
		QRectF cached;
		std::vector<std::pair<float64, EmojiPtr>> emoji;
		bool known = false;
		bool outlined = false;
		bool used = false;
	};

	std::map<Key, Ink> inks;
};

struct PageOp {
	enum Flag : uint16 {
		Hidden = 0x01,
		Drawn = 0x02,
		Layer = 0x04,
		Reads = 0x08,
		Unknown = 0x10,
		Refused = 0x20,
		Mask = 0x40,
		Pending = 0x80,
		Fixed = 0x100,
	};

	std::array<float64, 6> world = {};
	QRect support;
	QRect write;
	QRect read;
	QRect area;
	QRect whole;
	int parent = -1;
	int layer = -1;
	int mask = -1;
	int top = 0;
	int bottom = 0;
	int resources = 0;
	int resourceCount = 0;
	uint16 flags = Pending;
	PageCut cut = PageCut::Free;
};

struct PageRecord {
	twlite::DisplayList list;
	std::vector<PageOp> ops;
	std::vector<qint64> resources;
	std::vector<int> reactive;
	std::vector<int> effects;
	QSize device;
	float64 scale = 0.;
};

class PageRecording final {
public:
	PageRecording(
		QSize device,
		float64 scale,
		PageTexts &texts,
		crl::time deadline);
	~PageRecording();

	[[nodiscard]] QPaintDevice &root();
	[[nodiscard]] std::unique_ptr<QPaintDevice> layerDevice(QSize size);

	void begin(const QTransform &world, bool hidden);
	void push();
	void pop();
	void none();
	void clip(const QTransform &world, const PageClip &clip);
	void allocate(const QRect &area);
	void shape(const QTransform &world, const PageShape &shape);
	void write(const QRectF &device, PageCut cut, const QRectF &whole);
	void backdrop(
		const QRect &read,
		const QTransform &world,
		const QRectF &rect,
		std::optional<PageCorners> corners);
	void resource(qint64 key);
	void refuse();
	void unusable();
	void text(
		QPainter &p,
		const QtFont &font,
		const twlite::Command &command,
		const QString &text,
		const std::vector<EmojiCell> &cells,
		float64 stretch,
		const EmojiAccount &account);

	[[nodiscard]] bool failed() const;
	[[nodiscard]] bool unrecordable() const;
	[[nodiscard]] std::unique_ptr<PageRecord> finish();

private:
	struct Open {
		int op = -1;
		int layer = -1;
		int mask = -1;
		QRect support;
		bool covered = false;
	};

	[[nodiscard]] PageOp &current();
	[[nodiscard]] const PageTexts::Ink &measure(
		const QtFont &font,
		const twlite::Command &command,
		const QString &text,
		const std::vector<EmojiCell> &cells,
		const QTransform &linear);
	void store(
		PageOp &op,
		const QRect &stored,
		PageCut cut,
		const QRectF &whole,
		int top,
		int bottom);
	void unknown(PageOp &op);
	void close();

	PageTexts &_texts;
	const crl::time _deadline = 0;
	std::unique_ptr<PageRecord> _record;
	std::unique_ptr<RecordDevice> _root;
	std::unique_ptr<PageGlyphs> _glyphs;
	std::vector<Open> _stack;
	PageTexts::Ink _scratch;
	bool _exhausted = false;
	bool _unrecordable = false;
	bool _failed = false;

};

struct PagePrepared {
	enum class Outcome : uchar {
		Recorded,
		Refused,
		Exhausted,
		Unrecordable,
		Failed,
	};

	std::unique_ptr<PageRecord> record;
	QString limit;
	Outcome outcome = Outcome::Failed;
};

[[nodiscard]] PagePrepared PreparePage(
	const twlite::DisplayList &list,
	QtBackend &backend,
	QSize device,
	float64 scale,
	crl::time started,
	PageTexts &texts);
void TrimPageTexts(PageTexts &texts);
[[nodiscard]] uint64 PageInputDigest(const twlite::DisplayList &list);
[[nodiscard]] PageCut PathCut(const QPainterPath &path);
[[nodiscard]] PageShape RoundedShape(
	const QRectF &rect,
	std::optional<PageCorners> corners);
[[nodiscard]] PageShape FillShape(
	const QRectF &rect,
	const QRectF &clip,
	std::optional<PageCorners> corners,
	PageFetch fetch);
[[nodiscard]] PageShape PathShape(const QPainterPath &path, PageFetch fetch);
[[nodiscard]] PageFetch BrushFetch(
	const QBrush &brush,
	const QTransform &world);
[[nodiscard]] PageShape ImageShape(
	const QTransform &world,
	const QRectF &target,
	const QRectF &base,
	QSize size,
	std::optional<PageCorners> corners);

} // namespace Tgw

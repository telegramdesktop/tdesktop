/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_document.h"

#include "api/api_transcribes.h"
#include "apiwrap.h"
#include "base/random.h"
#include "core/click_handler_types.h" // kDocumentFilenameTooltipProperty.
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_document_resolver.h"
#include "data/data_file_click_handler.h"
#include "data/data_session.h"
#include "history/view/media/history_view_media_common.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_message.h"
#include "history/view/history_view_transcribe_button.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "main/main_session.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_float.h" // Media::Player::RoundPainter.
#include "media/player/media_player_instance.h"
#include "storage/localstorage.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/animation_value_f.h"
#include "ui/effects/voice_once_particles.h"
#include "ui/paint/blobs.h"
#include "ui/text/format_song_document_name.h"
#include "ui/text/format_values.h"
#include "ui/text/text_lottie_custom_emoji.h"
#include "ui/text/text_utilities.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"
#include "styles/style_dialogs.h"

#include <QtGui/QPaintEngine>

namespace HistoryView {
namespace {

constexpr auto kAudioVoiceMsgUpdateView = crl::time(100);

constexpr auto kVoiceBlobAlpha = 0.25;
constexpr auto kVoiceBlobMaxSpeed = 2.5;
constexpr auto kVoiceBlobLevelDuration = 100. + 500. * 0.33;
constexpr auto kVoiceBlobMinorScale = 0.88;
constexpr auto kVoiceBlobMajorScale = 0.85;
constexpr auto kVoiceBlobIdleLevel = 0.45;
constexpr auto kTranscribeChangeDuration = crl::time(320);
constexpr auto kTranscribeSlideDuration = crl::time(150);
constexpr auto kTranscribeShrinkTill = crl::time(60);
constexpr auto kTranscribeGrowTill = crl::time(200);
constexpr auto kTranscribeFadeInDuration = crl::time(120);
constexpr auto kTranscribeFadeOutDuration = crl::time(150);
constexpr auto kTranscribeShrinkScale = 0.82;
constexpr auto kTranscribeGrowScale = 1.06;
constexpr auto kTranscribePlatePadding = 0.09;
constexpr auto kTranscribePlateRadius = 0.22;
constexpr auto kCollapsedTranscribeLines = 2;
constexpr auto kCollapsedFadeOpacity = 0.65;
constexpr auto kCollapsedFadeExtent = 0.8;

[[nodiscard]] std::vector<Ui::Paint::Blobs::BlobData> VoicePlaybackBlobs() {
	return {
		{
			.segmentsCount = 6,
			.minScale = kVoiceBlobMinorScale,
			.minRadius = float(st::msgVoicePlaybackMinorBlobMinRadius),
			.maxRadius = float(st::msgVoicePlaybackMinorBlobMaxRadius),
			.speedScale = 1.,
			.alpha = kVoiceBlobAlpha,
			.maxSpeed = kVoiceBlobMaxSpeed,
		},
		{
			.segmentsCount = 8,
			.minScale = kVoiceBlobMajorScale,
			.minRadius = float(st::msgVoicePlaybackMajorBlobMinRadius),
			.maxRadius = float(st::msgVoicePlaybackMajorBlobMaxRadius),
			.speedScale = 1.,
			.alpha = kVoiceBlobAlpha,
			.maxSpeed = kVoiceBlobMaxSpeed,
		},
	};
}

[[nodiscard]] bool IsHostedInstantViewMedia(not_null<const Element*> parent) {
	return parent->Get<InstantViewMediaRuntime>() != nullptr;
}

[[nodiscard]] TextSelection TranscribedUnitSelection(
		const Api::Transcribes::Unit &unit,
		const Ui::Text::String &text) {
	const auto [from, to] = ApplyModificationsFrom(
		unit.from,
		unit.till,
		text);
	const auto till = std::min(to, int64(text.length()));
	return (0 <= from
		&& from < till
		&& till <= std::numeric_limits<uint16>::max())
		? TextSelection(uint16(from), uint16(till))
		: TextSelection();
}

[[nodiscard]] Api::Transcribes::Unit TranscribedUnitCore(
		Api::Transcribes::Unit unit,
		const QString &text) {
	const auto edge = [](char32_t code) {
		return QChar::isPunct(code) || QChar::isSymbol(code);
	};
	auto from = unit.from;
	auto till = std::min(unit.till, int(text.size()));
	while (from < till) {
		const auto pair = (from + 1 < till)
			&& text[from].isHighSurrogate()
			&& text[from + 1].isLowSurrogate();
		const auto code = pair
			? QChar::surrogateToUcs4(text[from], text[from + 1])
			: char32_t(text[from].unicode());
		if (!edge(code)) {
			break;
		}
		from += pair ? 2 : 1;
	}
	while (till > from) {
		const auto pair = (till - 1 > from)
			&& text[till - 2].isHighSurrogate()
			&& text[till - 1].isLowSurrogate();
		const auto code = pair
			? QChar::surrogateToUcs4(text[till - 2], text[till - 1])
			: char32_t(text[till - 1].unicode());
		if (!edge(code)) {
			break;
		}
		till -= pair ? 2 : 1;
	}
	if (from < till) {
		unit.from = from;
		unit.till = till;
	}
	return unit;
}

[[nodiscard]] float64 TranscribeBounce(float64 progress) {
	const auto ms = progress * kTranscribeChangeDuration;
	if (ms < kTranscribeShrinkTill) {
		return 1. + anim::sineInOut(
			kTranscribeShrinkScale - 1.,
			ms / kTranscribeShrinkTill);
	} else if (ms < kTranscribeGrowTill) {
		return kTranscribeShrinkScale + anim::easeOutCubic(
			kTranscribeGrowScale - kTranscribeShrinkScale,
			((ms - kTranscribeShrinkTill)
				/ (kTranscribeGrowTill - kTranscribeShrinkTill)));
	}
	return kTranscribeGrowScale + anim::sineInOut(
		1. - kTranscribeGrowScale,
		((ms - kTranscribeGrowTill)
			/ (kTranscribeChangeDuration - kTranscribeGrowTill)));
}

[[nodiscard]] QRectF TranscribePlate(
		const QRectF &from,
		const QRectF &to,
		float64 progress) {
	const auto slide = std::min(
		progress * kTranscribeChangeDuration / kTranscribeSlideDuration,
		1.);
	return anim::interpolatedRectF(from, to, anim::easeOutCubic(1., slide));
}

void FadeCollapsedTranscribeLine(QImage &image, QRect line, QRect pill) {
	auto gradient = QLinearGradient(
		0.,
		0.,
		0.,
		line.height() * kCollapsedFadeExtent);
	gradient.setStops({
		{ 0., QColor(0, 0, 0, int(kCollapsedFadeOpacity * 255)) },
		{ 1., QColor(0, 0, 0, 0) },
	});
	auto p = QPainter(&image);
	p.setClipRect(line);
	p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	p.fillRect(line, gradient);
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = pill.height() / 2.;
	p.setCompositionMode(QPainter::CompositionMode_DestinationOut);
	p.setPen(Qt::NoPen);
	p.setBrush(Qt::black);
	p.drawRoundedRect(pill, radius, radius);
}

[[nodiscard]] TranscribeButton *RowTranscribeButton(
		not_null<const HistoryDocumentVoice*> voice) {
	return voice->transcribeCollapsed ? nullptr : voice->transcribe.get();
}

[[nodiscard]] TextSelection FindTranscribeQuery(
		not_null<const HistoryItem*> item,
		const Ui::Text::String &text,
		const QString &query) {
	const auto saved = item->Get<HistoryMessageTranscription>();
	return saved
		? ApplyModificationsFrom(
			FindSearchQueryHighlight(saved->text, query),
			text)
		: TextSelection();
}

[[nodiscard]] bool TranscribeRangeShown(
		const Ui::Text::String &text,
		TextSelection range,
		int width) {
	const auto last = uint16(range.to - 1);
	return !text.countLetterRects({ last, range.to }, {
		.geometry = Ui::Text::SimpleGeometry(width, 0, 0, false),
		.clip = QRect(
			0,
			0,
			width,
			kCollapsedTranscribeLines * text.lineHeight()),
	}).empty();
}

[[nodiscard]] uint16 ExcerptPosition(int position, int from) {
	return uint16(std::min(
		(position < from)
			? 0
			: (position - from + int(Ui::kQEllipsis.size())),
		int(std::numeric_limits<uint16>::max())));
}

[[nodiscard]] TextSelection ExcerptSelection(
		TextSelection selection,
		int from) {
	return {
		ExcerptPosition(selection.from, from),
		ExcerptPosition(selection.to, from),
	};
}

[[nodiscard]] Ui::Text::StateResult ExcerptStateToText(
		Ui::Text::StateResult state,
		int from) {
	const auto prefix = int(Ui::kQEllipsis.size());
	state.afterSymbol = state.afterSymbol && (state.symbol >= prefix);
	state.symbol = uint16(std::max(state.symbol - prefix, 0) + from);
	return state;
}

[[nodiscard]] QRect TTLRectFromInner(const QRect &inner) {
	return QRect(
		rect::right(inner)
			- st::dialogsTTLBadgeSize
			+ rect::m::sum::h(st::dialogsTTLBadgeInnerMargins)
			- st::dialogsTTLBadgeSkip.x(),
		rect::bottom(inner)
			- st::dialogsTTLBadgeSize
			+ rect::m::sum::v(st::dialogsTTLBadgeInnerMargins)
			- st::dialogsTTLBadgeSkip.y(),
		st::dialogsTTLBadgeSize,
		st::dialogsTTLBadgeSize);
}

[[nodiscard]] HistoryView::TtlPaintCallback CreateTtlPaintCallback(
		rpl::producer<> stops,
		Fn<void()> update) {
	struct State final {
		std::unique_ptr<Lottie::Icon> start;
		std::unique_ptr<Lottie::Icon> idle;
		bool started = false;
		rpl::lifetime lifetime;
	};
	const auto iconSize = Size(std::min(
		st::historyFileInPause.width(),
		st::historyFileInPause.height()));
	const auto state = std::make_shared<State>();
	//state->start = Lottie::MakeIcon({
	//	.name = u"voice_ttl_start"_q,
	//	.color = &st::historyFileInIconFg,
	//	.sizeOverride = iconSize,
	//});
	state->idle = Lottie::MakeIcon({
		.name = u"voice_ttl_idle"_q,
		.color = &st::historyFileInIconFg,
		.sizeOverride = iconSize,
	});
	std::move(stops) | rpl::on_next([raw = state.get()] {
		raw->lifetime.destroy();
		raw->start = nullptr;
		raw->idle = nullptr;
	}, state->lifetime);

	return [=](QPainter &p, QRect r, QColor c) {
		if (!state->idle && !state->start) {
			return;
		}
		{
			const auto &icon = state->idle;
			if (icon) {
				icon->paintInCenter(p, r, c);
				if (!icon->animating()) {
					icon->animate(update, 0, icon->framesCount());
				}
				return;
			}
		}
		{
			const auto &icon = state->start;
			icon->paintInCenter(p, r, c);
			if (!icon->animating()) {
				if (!state->started) {
					icon->animate(update, 0, icon->framesCount());
					state->started = true;
				} else {
					state->idle = Lottie::MakeIcon({
						.name = u"voice_ttl_idle"_q,
						.color = &st::historyFileInIconFg,
						.sizeOverride = iconSize,
					});
				}
			}
		}
	};
}

void FillThumbnailOverlay(
		QPainter &p,
		QRect rect,
		Ui::BubbleRounding rounding,
		const PaintContext &context) {
	using Corner = Ui::BubbleCornerRounding;
	using Radius = Ui::CachedCornerRadius;
	auto corners = Ui::CornersPixmaps();
	const auto &st = context.st;
	const auto lookup = [&](Corner corner) {
		switch (corner) {
		case Corner::None: return Radius::Small;
		case Corner::Small: return Radius::ThumbSmall;
		case Corner::Large: return Radius::ThumbLarge;
		}
		Unexpected("Corner value in FillThumbnailOverlay.");
	};
	for (auto i = 0; i != 4; ++i) {
		corners.p[i] = st->msgSelectOverlayCorners(lookup(rounding[i])).p[i];
	}
	Ui::FillComplexOverlayRect(p, rect, st->msgSelectOverlay(), corners);
}

[[nodiscard]] QString CleanTagSymbols(const QString &value) {
	auto result = QString();
	const auto begin = value.begin(), end = value.end();
	auto from = begin;
	for (auto ch = begin; ch != end; ++ch) {
		if (ch->isHighSurrogate()
			&& (ch + 1) != end
			&& (ch + 1)->isLowSurrogate()
			&& QChar::surrogateToUcs4(
				ch->unicode(),
				(ch + 1)->unicode()) >= 0xe0000) {
			if (ch > from) {
				if (result.isEmpty()) {
					result.reserve(value.size());
				}
				result.append(from, ch - from);
			}
			++ch;
			from = ch + 1;
		}
	}
	if (from == begin) {
		return value;
	} else if (end > from) {
		result.append(from, end - from);
	}
	return result;
}

void FillWaveform(VoiceData *roundData) {
	if (!roundData || !roundData->waveform.empty()) {
		return;
	}
	const auto &size = ::Media::Player::kWaveformSamplesCount;
	auto randomBytes = bytes::vector(size);
	base::RandomFill(randomBytes.data(), randomBytes.size());
	roundData->waveform.resize(size);
	for (auto i = 1; i < size; i += 2) {
		const auto peak = uchar(randomBytes[i]) % 31;
		roundData->waveform[i - 1] = char(std::max(
			0,
			peak - (uchar(randomBytes[i - 1]) % 3 + 2)));
		roundData->waveform[i] = char(peak);
	}
	roundData->wavemax = *ranges::max_element(roundData->waveform);
}

void PaintWaveform(
		QPainter &p,
		const PaintContext &context,
		const VoiceData *voiceData,
		int availableWidth,
		float64 progress,
		bool ttl,
		float64 hoverProgress = -1,
		Ui::WaveformParticles *ttlParticles = nullptr) {
	const auto wf = [&]() -> const VoiceWaveform* {
		if (!voiceData) {
			return nullptr;
		}
		if (voiceData->waveform.isEmpty()) {
			return nullptr;
		} else if (voiceData->waveform.at(0) < 0) {
			return nullptr;
		}
		return &voiceData->waveform;
	}();
	if (ttl) {
		progress = 1. - progress;
	}
	const auto stm = context.messageStyle();

	// Rescale waveform by going in waveform.size * bar_count 1D grid.
	const auto active = stm->msgWaveformActive;
	const auto inactive = ttl ? stm->msgBg : stm->msgWaveformInactive;
	const auto wfSize = wf
		? int(wf->size())
		: ::Media::Player::kWaveformSamplesCount;
	const auto activeWidth = base::SafeRound(availableWidth * progress);
	const auto hoverWidth = (hoverProgress >= 0)
		? base::SafeRound(availableWidth * hoverProgress)
		: -1.;

	const auto &barWidth = st::msgWaveformBar;
	const auto barCount = std::min(
		availableWidth / (barWidth + st::msgWaveformSkip),
		wfSize);
	const auto barNormValue = (wf ? voiceData->wavemax : 0) + 1;
	const auto maxDelta = st::msgWaveformMax - st::msgWaveformMin;
	p.setPen(Qt::NoPen);
	auto hq = PainterHighQualityEnabler(p);
	auto edgeTop = 0.;
	auto edgeHeight = 0.;
	auto edgeFound = false;
	for (auto i = 0, barLeft = 0, sum = 0, maxValue = 0; i < wfSize; ++i) {
		const auto value = wf ? wf->at(i) : 0;
		if (sum + barCount < wfSize) {
			maxValue = std::max(maxValue, value);
			sum += barCount;
			continue;
		}
		// Draw bar.
		sum = sum + barCount - wfSize;
		if (sum < (barCount + 1) / 2) {
			maxValue = std::max(maxValue, value);
		}
		const auto barValue = ((maxValue * maxDelta) + (barNormValue / 2))
			/ barNormValue;
		const auto barHeight = st::msgWaveformMin + barValue;
		const auto barTop = st::lineWidth + (st::msgWaveformMax - barValue) / 2.;

		if (barLeft < activeWidth) {
			edgeTop = barTop;
			edgeHeight = barHeight;
			edgeFound = true;
		}
		if ((barLeft < activeWidth) && (barLeft + barWidth > activeWidth)) {
			const auto leftWidth = activeWidth - barLeft;
			const auto rightWidth = barWidth - leftWidth;
			p.fillRect(
				QRectF(barLeft, barTop, leftWidth, barHeight),
				active);
			if (!ttl) {
				p.fillRect(
					QRectF(activeWidth, barTop, rightWidth, barHeight),
					inactive);
			}
		} else if (!ttl || barLeft < activeWidth) {
			const auto &color = (barLeft >= activeWidth) ? inactive : active;
			p.fillRect(QRectF(barLeft, barTop, barWidth, barHeight), color);
		}
		if (hoverWidth >= 0) {
			const auto hoverFrom = std::min(activeWidth, hoverWidth);
			const auto hoverTo = std::max(activeWidth, hoverWidth);
			if (barLeft < hoverTo && barLeft + barWidth > hoverFrom) {
				const auto left = std::max(double(barLeft), hoverFrom);
				const auto right = std::min(
					double(barLeft + barWidth),
					hoverTo);
				p.fillRect(
					QRectF(left, barTop, right - left, barHeight),
					anim::with_alpha(active->c, 0.30));
			}
		}
		barLeft += barWidth + st::msgWaveformSkip;

		maxValue = (sum < (barCount + 1) / 2) ? 0 : value;
	}
	if (ttl && ttlParticles) {
		const auto emitArea = (edgeFound && activeWidth < availableWidth)
			? QRectF(
				activeWidth - barWidth,
				edgeTop,
				barWidth * 2.,
				edgeHeight)
			: QRectF();
		ttlParticles->paint(p, emitArea, active->c, 1.);
	}
}

[[nodiscard]] int MaxStatusWidth(not_null<DocumentData*> document) {
	using namespace Ui;
	auto result = 0;
	const auto add = [&](const QString &text) {
		accumulate_max(result, st::normalFont->width(text));
	};
	add(FormatDownloadText(document->size, document->size));
	const auto duration = document->duration() / 1000;
	if (document->song()) {
		add(FormatPlayedText(duration, duration));
		add(FormatDurationAndSizeText(duration, document->size));
	} else if (document->voice() ? document->voice() : document->round()) {
		add(FormatPlayedText(duration, duration));
		add(FormatDurationAndSizeText(duration, document->size));
	} else if (document->isVideoFile()) {
		add(FormatDurationAndSizeText(duration, document->size));
	} else {
		add(FormatSizeText(document->size));
	}
	return result;
}

} // namespace

struct Document::TranscribeHighlight {
	TextSelection range;
	QRectF from;
	QRectF to;
	Ui::Animations::Simple change;
	Ui::Animations::Simple opacity;
	float64 ratio = 0.;
	int unit = -1;
	int width = 0;
	bool shown = false;
};

Document::Document(
	not_null<Element*> parent,
	not_null<HistoryItem*> realParent,
	not_null<DocumentData*> document)
: File(parent, realParent)
, _data(document) {
	const auto isRound = _data->isVideoMessage();
	if (isRound) {
		const auto &entry = _data->session().api().transcribes().entry(
			realParent);
		_transcribedRound = entry.shown
			|| realParent->Has<HistoryMessageTranscription>();
	}

	createComponents();
	if (const auto named = Get<HistoryDocumentNamed>()) {
		fillNamedFromData(named);
		_tooltipFilename.setTooltipText(named->name.toString());
	}

	const auto media = _parent->data()->media();
	if ((_data->isVoiceMessage() || isRound)
		&& media
		&& media->ttlSeconds()
		&& (_parent->delegate()->elementContext() == Context::TTLViewer)) {
		_drawTtl = CreateTtlPaintCallback(
			TTLVoiceStops(_realParent->fullId()),
			[=] { repaint(); });
	} else {
		setDocumentLinks(_data, realParent);
	}

	setStatusSize(Ui::FileStatusSizeReady);
}

Document::~Document() {
	if (_dataMedia) {
		_data->owner().keepAlive(base::take(_dataMedia));
		_parent->checkHeavyPart();
	}
}

float64 Document::dataProgress() const {
	ensureDataMediaCreated();
	return _dataMedia->progress();
}

bool Document::dataFinished() const {
	return !_data->loading()
		&& (!_data->uploading() || _data->waitingForAlbum());
}

bool Document::dataLoaded() const {
	ensureDataMediaCreated();
	return _dataMedia->loaded();
}

void Document::createComponents() {
	uint64 mask = 0;
	if (_data->isVoiceMessage() || _transcribedRound) {
		mask |= HistoryDocumentVoice::Bit();
	} else {
		mask |= HistoryDocumentNamed::Bit();
		if (_data->hasThumbnail() && !_data->isSong()) {
			_data->loadThumbnail(_realParent->fullId());
			mask |= HistoryDocumentThumbed::Bit();
		}
	}
	UpdateComponents(mask);
	if (const auto thumbed = Get<HistoryDocumentThumbed>()) {
		thumbed->linksavel = std::make_shared<DocumentSaveClickHandler>(
			_data,
			_realParent->fullId());
		thumbed->linkopenwithl = std::make_shared<DocumentOpenWithClickHandler>(
			_data,
			_realParent->fullId());
		thumbed->linkcancell = std::make_shared<DocumentCancelClickHandler>(
			_data,
			crl::guard(this, [=](FullMsgId id) {
				_parent->delegate()->elementCancelUpload(id);
			}),
			_realParent->fullId());
	}
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		const auto media = _parent->data()->media();
		voice->seekl = (!media || !media->ttlSeconds())
			? std::make_shared<VoiceSeekClickHandler>(_data, [](FullMsgId) {})
			: nullptr;
		if (_transcribedRound) {
			voice->round = std::make_unique<::Media::Player::RoundPainter>(
				_realParent);
		}
	}
}

void Document::fillNamedFromData(not_null<HistoryDocumentNamed*> named) {
	named->name.setText(
		st::semiboldTextStyle,
		CleanTagSymbols(Ui::Text::FormatSongNameFor(_data).string()));
}

QSize Document::countOptimalSize() {
	auto hasTranscribe = false;
	auto timedTranscribe = false;
	const auto voice = Get<HistoryDocumentVoice>();
	if (voice) {
		const auto history = _realParent->history();
		const auto session = &history->session();
		const auto transcribes = &session->api().transcribes();
		const auto saved = _realParent->Get<HistoryMessageTranscription>();
		const auto savedShown = transcribes->savedShown(_realParent);
		const auto media = _parent->data()->media();
		const auto restricted = !session->premium()
			&& !transcribes->onDevice(_realParent);
		const auto setTranscribeText = [&](
				const TextWithEntities &text,
				const Ui::Text::MarkedContext &context) {
			const auto minResizeWidth = st::minPhotoSize
				- rect::m::sum::h(_parent->bubblePadding());
			voice->transcribeText = Ui::Text::String(minResizeWidth);
			voice->transcribeText.setMarkedText(
				st::messageTextStyle,
				text,
				kMarkupTextOptions,
				context);
			hasTranscribe = true;
			if (const auto skipBlockWidth = (_parent->hasVisibleText()
					|| !isBubbleBottom())
				? 0
				: _parent->skipBlockWidth()) {
				voice->transcribeText.updateSkipBlock(
					skipBlockWidth,
					_parent->skipBlockHeight());
			}
		};
		voice->transcribeCollapsed = saved && !savedShown;
		voice->transcribeLayoutWidth = 0;
		if (!voice->transcribeCollapsed
			|| !transcribes->entry(_realParent).searched) {
			voice->transcribeQuery = QString();
		}
		if (saved) {
			if (!voice->transcribe) {
				voice->transcribe = std::make_unique<TranscribeButton>(
					_realParent,
					false);
			}
			voice->transcribe->setLoading(false);
			voice->transcribe->setOpened(true, nullptr);
			setTranscribeText(tr::marked(saved->text), {});
			timedTranscribe = !saved->units.empty();
		} else if ((media && media->ttlSeconds())
			|| IsHostedInstantViewMedia(_parent)
			|| _realParent->isScheduled()
			|| _realParent->isAdminLogEntry()
			|| (restricted
				&& !transcribes->freeFor(_realParent)
				&& !transcribes->trialsSupport())
			|| (restricted
				&& _data->duration() > transcribes->trialsMaxLengthMs())) {
			voice->transcribe = nullptr;
			voice->transcribeText = {};
		} else {
			const auto creating = !voice->transcribe;
			if (creating) {
				voice->transcribe = std::make_unique<TranscribeButton>(
					_realParent,
					false);
			}
			const auto &entry = transcribes->entry(_realParent);
			const auto update = [=] { repaint(); };
			voice->transcribe->setLoading(
				entry.shown && (entry.requestId || entry.pending));
			const auto pending = entry.pending;
			auto descriptor = pending
				? Lottie::IconDescriptor{
					.name = u"transcribe_loading"_q,
					.color = &st::attentionButtonFg, // Any contrast.
					.sizeOverride = Size(st::historyTranscribeLoadingSize),
					.colorizeUsingAlpha = true,
				}
				: Lottie::IconDescriptor();
			auto text = (entry.requestId || !entry.shown)
				? TextWithEntities()
				: entry.toolong
				? tr::italic(tr::lng_audio_transcribe_long(tr::now))
				: entry.failed
				? tr::italic(tr::lng_attach_failed(tr::now))
				: entry.unrecognized
				? tr::italic(tr::lng_dictation_no_words(tr::now))
				: TextWithEntities{ entry.result }.append(
					pending
						? Ui::Text::LottieEmoji(descriptor)
						: TextWithEntities());
			voice->transcribe->setOpened(
				!text.empty(),
				creating ? Fn<void()>() : update);
			if (text.empty()) {
				voice->transcribeText = {};
			} else {
				setTranscribeText(
					text,
					(pending
						? Ui::Text::LottieEmojiContext(std::move(descriptor))
						: Ui::Text::MarkedContext()));
				timedTranscribe = !entry.units.empty() && !entry.failed;
			}
		}
		if (!timedTranscribe) {
			_transcribeHighlight = nullptr;
		} else if (_transcribeHighlight) {
			_transcribeHighlight->width = 0;
		}
	}

	auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr);
	if (thumbed) {
		const auto &location = _data->thumbnailLocation();
		auto tw = style::ConvertScale(location.width());
		auto th = style::ConvertScale(location.height());
		if (tw > th) {
			thumbed->thumbw = (tw * st.thumbSize) / th;
		} else {
			thumbed->thumbw = st.thumbSize;
		}
	}

	auto maxWidth = st::msgFileMinWidth;

	const auto tleft = st.padding.left() + st.thumbSize + st.thumbSkip;
	const auto tright = st.padding.right();
	if (thumbed) {
		accumulate_max(maxWidth, tleft + MaxStatusWidth(_data) + tright);
	} else {
		auto unread = (_data->isVoiceMessage() || _transcribedRound)
			? (st::mediaUnreadSkip + st::mediaUnreadSize)
			: 0;
		accumulate_max(maxWidth, tleft + MaxStatusWidth(_data) + unread + _parent->skipBlockWidth() + _parent->bubblePadding().right());
	}

	if (const auto named = Get<HistoryDocumentNamed>()) {
		accumulate_max(maxWidth, tleft + named->name.maxWidth() + tright);
		accumulate_min(maxWidth, st::msgMaxWidth);
	}
	if (voice) {
		const auto maxWaveformWidth = ::Media::Player::kWaveformSamplesCount *
			(st::msgWaveformBar + st::msgWaveformSkip);
		const auto button = RowTranscribeButton(voice);
		const auto transcribeWidth = button
			? (button->size().width() + st::historyTranscribeSkip)
			: 0;
		accumulate_max(
			maxWidth,
			maxWaveformWidth
				+ rect::m::sum::h(st.padding)
				+ st.thumbSize
				+ st.thumbSkip
				+ transcribeWidth);
	}

	auto minHeight = st.padding.top() + st.thumbSize + st.padding.bottom();
	if (isBubbleBottom() && !hasTranscribe) {
		if (const auto link = thumbedLinkMaxWidth()) {
			accumulate_max(
				maxWidth,
				(tleft
					+ link
					+ st.thumbSkip
					+ _parent->bottomInfoFirstLineWidth()
					+ tright));
		}
	}
	minHeight -= countTopMinus();

	if (hasTranscribe) {
		const auto &padding = _parent->bubblePadding();
		auto captionw = maxWidth - rect::m::sum::h(padding);
		validateTranscribeLayout(voice, captionw);
		minHeight += transcribeSkip() + voice->transcribeHeight;
		if (isBubbleBottom()) {
			minHeight += padding.bottom();
		}
	}
	return { maxWidth, minHeight };
}

QSize Document::countCurrentSize(int newWidth) {
	const auto captioned = Get<HistoryDocumentCaptioned>();
	const auto voice = Get<HistoryDocumentVoice>();
	const auto hasTranscribe = voice && !voice->transcribeText.isEmpty();
	const auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr);
	const auto hostedInstantView = IsHostedInstantViewMedia(_parent);
	if (!captioned && !hasTranscribe) {
		auto result = File::countCurrentSize(newWidth);
		if (hostedInstantView) {
			result.setWidth(std::max(newWidth, result.width()));
		}
		if (isBubbleBottom()) {
			const auto thumbedWidth = thumbedLinkMaxWidth();
			const auto statusWidth = thumbedWidth
				? 0
				: st::normalFont->width(_statusText);
			if (thumbedWidth || statusWidth) {
				const auto needed = st.padding.left()
					+ (thumbedWidth
						? st.thumbSize + st.thumbSkip
						: st::msgFileLayout.thumbSize
							+ st::mediaUnreadSkip)
					+ (thumbedWidth + statusWidth)
					+ st.thumbSkip
					+ (_realParent->isUnreadMedia()
						? st::mediaUnreadSkip + st::mediaUnreadSize
						: 0)
					+ _parent->bottomInfoFirstLineWidth()
					+ st.padding.right();
				if (result.width() < needed) {
					result.setHeight(result.height()
						+ st::msgDateFont->height
						- st::msgDateDelta.y());
				}
			}
		}
		return result;
	}

	if (!hostedInstantView) {
		accumulate_min(newWidth, std::max(maxWidth(), bubbleWidthLimit()));
	}
	auto newHeight = st.padding.top() + st.thumbSize + st.padding.bottom();
	newHeight -= countTopMinus();
	const auto &padding = _parent->bubblePadding();
	auto captionw = newWidth - rect::m::sum::h(padding);
	if (hasTranscribe) {
		validateTranscribeLayout(voice, captionw);
		newHeight += transcribeSkip() + voice->transcribeHeight;
		if (captioned) {
			newHeight += st::mediaCaptionSkip;
		} else if (isBubbleBottom()) {
			newHeight += padding.bottom();
		}
	}
	if (captioned) {
		newHeight += captioned->caption.countHeight(captionw);
		if (isBubbleBottom()) {
			newHeight += padding.bottom();
		}
	}

	return { newWidth, newHeight };
}

void Document::draw(QPainter &p, const PaintContext &context) const {
	draw(p, context, width(), LayoutMode::Full, adjustedBubbleRounding());
}

void Document::draw(
		QPainter &p,
		const PaintContext &context,
		int width,
		LayoutMode mode,
		Ui::BubbleRounding outsideRounding) const {
	const auto &padding = _parent->bubblePadding();
	if (width < rect::m::sum::h(padding) + 1) return;

	ensureDataMediaCreated();

	const auto cornerDownload = downloadInCorner();
	const auto mediaEditor = (_parent->context() == Context::MediaEditor);

	if (!_dataMedia->canBePlayed()) {
		_dataMedia->automaticLoad(_realParent->fullId(), _realParent);
	}
	bool loaded = dataLoaded(), displayLoading = _data->displayLoading();
	const auto sti = context.imageStyle();
	const auto stm = context.messageStyle();

	int captionw = width - rect::m::sum::h(padding);

	if (displayLoading && !mediaEditor) {
		ensureAnimation();
		if (!_animation->radial.animating()) {
			_animation->radial.start(dataProgress());
		}
	}
	auto voicePosition = std::optional<int>();
	const auto showPause = updateStatusText(&voicePosition);
	const auto radial = isRadialAnimation();

	const auto topMinus = countTopMinus();
	const auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr, mode);
	const auto nameleft = st.padding.left() + st.thumbSize + st.thumbSkip;
	const auto nametop = st.nameTop - topMinus;
	const auto nameright = st.padding.right();
	const auto statustop = st.statusTop - topMinus;
	const auto linktop = st.linkTop - topMinus;
	const auto bottom = st.padding.top() + st.thumbSize + st.padding.bottom() - topMinus;
	const auto rthumb = style::rtlrect(st.padding.left(), st.padding.top() - topMinus, st.thumbSize, st.thumbSize, width);
	const auto innerSize = st::msgFileLayout.thumbSize;
	const auto inner = QRect(rthumb.x() + (rthumb.width() - innerSize) / 2, rthumb.y() + (rthumb.height() - innerSize) / 2, innerSize, innerSize);
	const auto radialOpacity = radial ? _animation->radial.opacity() : 1.;
	if (thumbed) {
		const auto rounding = thumbRounding(mode, outsideRounding);
		validateThumbnail(thumbed, st.thumbSize, rounding);
		p.drawImage(rthumb, thumbed->thumbnail);
		if (context.selected()) {
			FillThumbnailOverlay(p, rthumb, rounding, context);
		}

		if (!mediaEditor
			&& (radial
				|| (!loaded && !_data->loading())
				|| _data->waitingForAlbum())) {
			const auto backOpacity = (loaded && !_data->uploading()) ? radialOpacity : 1.;
			p.setPen(Qt::NoPen);
			p.setBrush(sti->msgDateImgBg);
			p.setOpacity(backOpacity * p.opacity());

			{
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(inner);
			}

			const auto &icon = _data->waitingForAlbum()
				? sti->historyFileThumbWaiting
				: (radial || _data->loading())
				? sti->historyFileThumbCancel
				: sti->historyFileThumbDownload;
			const auto previous = _data->waitingForAlbum()
				? &sti->historyFileThumbCancel
				: nullptr;
			p.setOpacity(backOpacity);
			if (previous && radialOpacity > 0. && radialOpacity < 1.) {
				PaintInterpolatedIcon(p, icon, *previous, radialOpacity, inner);
			} else {
				icon.paintInCenter(p, inner);
			}
			p.setOpacity(1.);
			if (radial) {
				QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
				_animation->radial.draw(p, rinner, st::msgFileRadialLine, sti->historyFileThumbRadialFg);
			}
		}

		if (_data->status != FileUploadFailed && !mediaEditor) {
			const auto &lnk = (_data->loading() || _data->uploading())
				? thumbed->linkcancell
				: dataLoaded()
				? thumbed->linkopenwithl
				: thumbed->linksavel;
			bool over = ClickHandler::showAsActive(lnk);
			p.setFont(over ? st::semiboldFont->underline() : st::semiboldFont);
			p.setPen(stm->msgFileThumbLinkFg);
			Ui::DrawTextLeft(
				p,
				nameleft,
				linktop,
				width,
				thumbed->link,
				thumbed->linkw);
		}
	} else {
		p.setPen(Qt::NoPen);

		const auto hasTtlBadge = _parent->data()->media()
			&& _parent->data()->media()->ttlSeconds()
			&& _openl;
		const auto ttlRect = hasTtlBadge ? TTLRectFromInner(inner) : QRect();

		if (!mediaEditor) {
			paintPlaybackBlobs(p, context, inner);
		}

		const auto selectionOverlay = context.selected()
			? &context.textPalette->selectOverlay
			: nullptr;
		const auto coverDrawn = _data->isSongWithCover()
			&& DrawThumbnailAsSongCover(
				p,
				context.st->songCoverOverlayFg(),
				_dataMedia,
				inner,
				selectionOverlay);
		if (!coverDrawn) {
			if (_transcribedRound) {
				if (const auto voice = Get<HistoryDocumentVoice>()) {
					if (const auto &round = voice->round) {
						const auto streamed = ::Media::Player::instance()
							->roundVideoStreamed(_realParent);
						if (streamed && round->fillFrame(inner.size())) {
							p.drawImage(inner.topLeft(), round->frame());
						} else {
							DrawThumbnailAsSongCover(
								p,
								st::transparent,
								_dataMedia,
								inner,
								selectionOverlay);
						}
					}
				}
			} else {
				auto hq = PainterHighQualityEnabler(p);
				p.setBrush(stm->msgFileBg);
				p.drawEllipse(inner);
			}
		}

		const auto &icon = [&]() -> const style::icon& {
			if (!mediaEditor && _data->waitingForAlbum()) {
				return _data->isSongWithCover()
					? sti->historyFileThumbWaiting
					: stm->historyFileWaiting;
			} else if (!mediaEditor
				&& !cornerDownload
				&& (_data->loading() || _data->uploading())) {
				return _data->isSongWithCover()
					? sti->historyFileThumbCancel
					: stm->historyFileCancel;
			} else if (showPause) {
				return _data->isSongWithCover()
					? sti->historyFileThumbPause
					: stm->historyFilePause;
			} else if (mediaEditor || loaded || _dataMedia->canBePlayed()) {
				return _dataMedia->canBePlayed()
					? (_data->isSongWithCover()
						? sti->historyFileThumbPlay
						: stm->historyFilePlay)
					: _data->isImage()
					? stm->historyFileImage
					: stm->historyFileDocument;
			} else {
				return _data->isSongWithCover()
					? sti->historyFileThumbDownload
					: stm->historyFileDownload;
			}
		}();
		const auto previous = _data->waitingForAlbum()
			? &stm->historyFileCancel
			: nullptr;

		const auto paintContent = [&](QPainter &q) {
			constexpr auto kPenWidth = 1.5;
			if (_drawTtl) {
				_drawTtl(q, inner, context.st->historyFileInIconFg()->c);

				const auto voice = Get<HistoryDocumentVoice>();
				const auto progress = (voice && voice->playback)
					? voice->playback->progress.current()
					: 0.;

				if (progress > 0.) {
					auto pen = stm->msgBg->p;
					pen.setWidthF(style::ConvertScaleExact(kPenWidth));
					pen.setCapStyle(Qt::RoundCap);
					q.setPen(pen);

					const auto from = arc::kQuarterLength;
					const auto len = std::round(arc::kFullLength
						* (1. - progress));
					const auto stepInside = pen.widthF() * 2;
					auto hq = PainterHighQualityEnabler(q);
					q.drawArc(inner - Margins(stepInside), from, len);
				}
			} else if (previous && radialOpacity > 0. && radialOpacity < 1.) {
				PaintInterpolatedIcon(q, icon, *previous, radialOpacity, inner);
			} else {
				icon.paintInCenter(q, inner);
			}

			if (radial && !cornerDownload && !mediaEditor) {
				QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
				_animation->radial.draw(q, rinner, st::msgFileRadialLine, stm->historyFileRadialFg);
			}
			if (hasTtlBadge) {
				{
					auto hq = PainterHighQualityEnabler(q);
					p.setBrush(stm->msgFileBg);
					q.setPen(Qt::NoPen);
					p.drawEllipse(ttlRect);
					auto pen = stm->msgBg->p;
					pen.setWidthF(style::ConvertScaleExact(kPenWidth));
					q.setPen(pen);
					q.setBrush(Qt::NoBrush);
					q.drawEllipse(ttlRect);
				}
				stm->historyVoiceMessageTTL.paintInCenter(q, ttlRect);
			}
		};
		if (_data->isSongWithCover() || !usesBubblePattern(context)) {
			paintContent(p);
		} else {
			Ui::PaintPatternBubblePart(
				p,
				context.viewport,
				context.bubblesPattern->pixmap,
				hasTtlBadge ? inner.united(ttlRect) : inner,
				paintContent,
				_iconCache);
		}

		if (_drawTtl) {
			const auto voice = Get<HistoryDocumentVoice>();
			const auto progress = (voice && voice->playback)
				? voice->playback->progress.current()
				: 0.;
			if (voice && progress > 0.) {
				if (!voice->once) {
					voice->once
						= std::make_unique<Ui::VoiceOnceParticles>();
				}
				const auto stepInside = style::ConvertScaleExact(1.5) * 2;
				const auto arcRect = QRectF(inner - Margins(stepInside));
				const auto center = arcRect.center();
				const auto radius = arcRect.width() / 2.;
				const auto degrees = 90. + 360. * (1. - progress);
				const auto angle = degrees * M_PI / 180.;
				const auto cosa = std::cos(angle);
				const auto sina = std::sin(angle);
				voice->once->radial.paint(
					p,
					QPointF(
						center.x() + radius * cosa,
						center.y() - radius * sina),
					QPointF(-sina, -cosa),
					stm->msgBg->c,
					1.);
			}
		}

		if (!mediaEditor) {
			drawCornerDownload(p, context, mode);
		}
	}
	auto namewidth = controlsWidth(width) - nameleft - nameright;
	auto statuswidth = namewidth;

	auto voiceStatusOverride = QString();
	const auto voice = Get<HistoryDocumentVoice>();
	if (voice) {
		ensureDataMediaCreated();

		{
			const auto voiceData = _data->isVideoMessage()
				? _data->round()
				: _data->voice();
			if (voiceData && voiceData->waveform.isEmpty()) {
				if (loaded) {
					Local::countVoiceWaveform(_dataMedia.get());
				}
			}
		}

		const auto progress = [&] {
			if (!context.outbg
				&& !voice->playback
				&& _realParent->hasUnreadMediaFlag()) {
				return 1.;
			}
			if (voice->seeking()) {
				return voice->seekingCurrent();
			} else if (voice->playback) {
				return voice->playback->progress.current();
			}
			return 0.;
		}();
		if (voice->seeking()) {
			voiceStatusOverride = Ui::FormatPlayedText(
				base::SafeRound(progress * voice->lastDurationMs) / 1000,
				voice->lastDurationMs / 1000);
		} else if (_voiceHoverProgress >= 0 && voice->lastDurationMs > 0) {
			voiceStatusOverride = Ui::FormatPlayedText(
				base::SafeRound(_voiceHoverProgress * voice->lastDurationMs) / 1000,
				voice->lastDurationMs / 1000);
		}
		const auto button = RowTranscribeButton(voice);
		if (button && !mediaEditor) {
			const auto size = button->size();
			namewidth -= st::historyTranscribeSkip + size.width();
			const auto x = nameleft + namewidth + st::historyTranscribeSkip;
			const auto y = st.padding.top() - topMinus;
			button->paint(p, x, y, context);
		}
		p.save();
		p.translate(nameleft, st.padding.top() - topMinus);

		if (_transcribedRound) {
			FillWaveform(_data->round());
		}
		const auto inTTLViewer = _parent->delegate()->elementContext()
			== Context::TTLViewer;
		if (inTTLViewer && !voice->once) {
			voice->once = std::make_unique<Ui::VoiceOnceParticles>();
		}
		if (voice->playback && !inTTLViewer) {
			voice->playback->waveformWidth = namewidth + st::msgWaveformSkip;
		}
		if (!voice->playback
			|| voice->playback->blobsRect.isEmpty()
			|| context.clip.isEmpty()
			|| context.clip.right() >= nameleft) {
			PaintWaveform(
				p,
				context,
				_transcribedRound ? _data->round() : _data->voice(),
				namewidth + st::msgWaveformSkip,
				progress,
				inTTLViewer,
				_voiceHoverProgress,
				inTTLViewer ? &voice->once->waveform : nullptr);
		}
		p.restore();
	} else if (const auto named = Get<HistoryDocumentNamed>()) {
		p.setPen(stm->historyFileNameFg);
		named->name.draw(p, {
			.position = QPoint(nameleft, nametop),
			.outerWidth = width,
			.availableWidth = namewidth,
			.elisionLines = 1,
			.elisionMiddle = true,
		});
		_tooltipFilename.setElided(namewidth < named->name.maxWidth());
	}

	auto statusText = voiceStatusOverride.isEmpty() ? _statusText : voiceStatusOverride;
	p.setFont(st::normalFont);
	p.setPen(stm->mediaFg);
	Ui::DrawTextLeft(p, nameleft, statustop, width, statusText);

	if (_realParent->isUnreadMedia() && !mediaEditor) {
		auto w = st::normalFont->width(statusText);
		if (w + st::mediaUnreadSkip + st::mediaUnreadSize <= statuswidth) {
			p.setPen(Qt::NoPen);
			p.setBrush(stm->msgFileBg);

			{
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(style::rtlrect(nameleft + w + st::mediaUnreadSkip, statustop + st::mediaUnreadTop, st::mediaUnreadSize, st::mediaUnreadSize, width));
			}
		}
	}

	auto selection = context.selection;
	auto captiontop = bottom;
	const auto captioned = Get<HistoryDocumentCaptioned>();
	if (voice && !voice->transcribeText.isEmpty()) {
		validateTranscribeLayout(voice, captionw);
		captiontop += transcribeSkip();
		const auto collapsed = (voice->transcribeShowMoreWidth > 0);
		if (collapsed) {
			p.save();
			p.setClipRect(
				padding.left(),
				captiontop,
				captionw,
				((kCollapsedTranscribeLines + 1)
					* voice->transcribeText.lineHeight()),
				Qt::IntersectClip);
		}
		paintTranscribed(
			p,
			context,
			{ padding.left(), captiontop },
			captionw,
			voicePosition,
			selection);
		if (collapsed) {
			p.restore();
			PaintTranscribePill(
				p,
				context,
				transcribeShowMoreRect(voice, captiontop));
		}
		if (captioned) {
			captiontop += voice->transcribeHeight + st::mediaCaptionSkip;
		}
		selection = HistoryView::UnshiftItemSelection(selection, voice->transcribeText);
	}
	if (captioned) {
		p.setPen(stm->historyTextFg);
		_parent->prepareCustomEmojiPaint(captioned->caption);

		auto highlightRequest = context.computeHighlightCache();
		captioned->caption.draw(p, {
			.position = { padding.left(), captiontop },
			.availableWidth = captionw,
			.palette = &stm->textPalette,
			.pre = stm->preCache.get(),
			.blockquote = context.quoteCache(
				parent()->contentColorCollectible(),
				parent()->contentColorIndex()),
			.colors = context.st->highlightColors(),
			.spoiler = Ui::Text::DefaultSpoilerCache(),
			.now = context.now,
			.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
			.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
			.selection = selection,
			.highlight = highlightRequest ? &*highlightRequest : nullptr,
			.useFullWidth = true,
		});
	}
}

Ui::BubbleRounding Document::thumbRounding(
		LayoutMode mode,
		Ui::BubbleRounding outsideRounding) const {
	using Corner = Ui::BubbleCornerRounding;
	if (mode != LayoutMode::Grouped && _parent->media() != this) {
		return Ui::BubbleRounding(); // In a WebPage preview.
	}
	const auto hasCaption = Has<HistoryDocumentCaptioned>();
	const auto adjust = [&](Corner already, bool skip = false) {
		return (already == Corner::Large && !skip)
			? Corner::Large
			: Corner::Small;
	};
	auto result = Ui::BubbleRounding();
	result.topLeft = adjust(outsideRounding.topLeft);
	result.bottomLeft = adjust(outsideRounding.bottomLeft, hasCaption);
	result.topRight = result.bottomRight = Corner::Small;
	return result;
}

void Document::validateThumbnail(
		not_null<const HistoryDocumentThumbed*> thumbed,
		int size,
		Ui::BubbleRounding rounding) const {
	const auto normal = _dataMedia->thumbnail();
	const auto blurred = _dataMedia->thumbnailInline();
	if (!normal && !blurred) {
		return;
	}
	const auto outer = QSize(size, size);
	if ((thumbed->thumbnail.size() == outer * style::DevicePixelRatio())
		&& (thumbed->blurred == !normal)
		&& (thumbed->rounding == rounding)) {
		return;
	}
	const auto small = (rounding == Ui::BubbleRounding());
	auto image = normal ? normal : blurred;
	const auto imageWidth = thumbed->thumbw * style::DevicePixelRatio();
	auto thumbnail = Images::Prepare(image->original(), imageWidth, {
		.options = (normal ? Images::Option() : Images::Option::Blur)
			| (small ? Images::Option::RoundSmall : Images::Option()),
		.outer = outer,
	});
	if (!small) {
		using Corner = Ui::BubbleCornerRounding;
		using Radius = Ui::CachedCornerRadius;
		auto corners = std::array<QImage, 4>();
		const auto &small = Ui::CachedCornersMasks(Radius::ThumbSmall);
		const auto &large = Ui::CachedCornersMasks(Radius::ThumbLarge);
		for (auto i = 0; i != 4; ++i) {
			switch (rounding[i]) {
			case Corner::Small: corners[i] = small[i]; break;
			case Corner::Large: corners[i] = large[i]; break;
			}
		}
		thumbnail = Images::Round(std::move(thumbnail), corners);
	}
	thumbed->thumbnail = std::move(thumbnail);
	thumbed->blurred = !normal;
	thumbed->rounding = rounding;
}

bool Document::hasHeavyPart() const {
	return (_dataMedia != nullptr);
}

void Document::unloadHeavyPart() {
	_dataMedia = nullptr;
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		if (voice->round) {
			voice->round = std::make_unique<::Media::Player::RoundPainter>(
				_realParent);
		}
	}
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		captioned->caption.unloadPersistentAnimation();
	}
}

void Document::ensureDataMediaCreated() const {
	if (_dataMedia) {
		return;
	}
	_dataMedia = _data->createMediaView();
	if (Get<HistoryDocumentThumbed>()
		|| _data->isSongWithCover()
		|| _transcribedRound) {
		_dataMedia->thumbnailWanted(_realParent->fullId());
	}
	history()->owner().registerHeavyViewPart(_parent);
}

bool Document::downloadInCorner() const {
	return !_hideCornerDownload
		&& _data->isAudioFile()
		&& _realParent->allowsMediaDownloadControls()
		&& _data->canBeStreamed()
		&& !_data->inappPlaybackFailed();
}

void Document::drawCornerDownload(
		QPainter &p,
		const PaintContext &context,
		LayoutMode mode) const {
	if (dataLoaded()
		|| _data->loadedInMediaCache()
		|| !downloadInCorner()) {
		return;
	}
	auto topMinus = countTopMinus();
	const auto stm = context.messageStyle();
	const auto thumbed = false;
	const auto &st = fileLayout(thumbed, mode);
	const auto shift = st::historyAudioDownloadShift;
	const auto size = st::historyAudioDownloadSize;
	const auto inner = style::rtlrect(st.padding.left() + shift, st.padding.top() - topMinus + shift, size, size, width());
	const auto bubblePattern = usesBubblePattern(context);
	if (bubblePattern) {
		p.setPen(Qt::NoPen);
	} else {
		auto pen = stm->msgBg->p;
		pen.setWidth(st::lineWidth);
		p.setPen(pen);
	}
	p.setBrush(stm->msgFileBg);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.drawEllipse(inner);
	}
	const auto &icon = _data->loading()
		? stm->historyAudioCancel
		: stm->historyAudioDownload;
	const auto paintContent = [&](QPainter &q) {
		if (bubblePattern) {
			auto hq = PainterHighQualityEnabler(q);
			auto pen = stm->msgBg->p;
			pen.setWidth(st::lineWidth);
			q.setPen(pen);
			q.setBrush(Qt::NoBrush);
			q.drawEllipse(inner);
		}
		icon.paintInCenter(q, inner);
		if (_animation && _animation->radial.animating()) {
			const auto rinner = inner.marginsRemoved(QMargins(st::historyAudioRadialLine, st::historyAudioRadialLine, st::historyAudioRadialLine, st::historyAudioRadialLine));
			_animation->radial.draw(q, rinner, st::historyAudioRadialLine, stm->historyFileRadialFg);
		}
	};
	if (bubblePattern) {
		const auto add = st::lineWidth * 2;
		const auto target = inner.marginsAdded({ add, add, add, add });
		Ui::PaintPatternBubblePart(
			p,
			context.viewport,
			context.bubblesPattern->pixmap,
			target,
			paintContent,
			_cornerDownloadCache);
	} else {
		paintContent(p);
	}
}

TextState Document::cornerDownloadTextState(
		QPoint point,
		StateRequest request,
		LayoutMode mode) const {
	auto result = TextState(_parent);
	if (dataLoaded()
		|| _data->loadedInMediaCache()
		|| !downloadInCorner()) {
		return result;
	}
	auto topMinus = countTopMinus();
	const auto thumbed = false;
	const auto &st = fileLayout(thumbed, mode);
	const auto shift = st::historyAudioDownloadShift;
	const auto size = st::historyAudioDownloadSize;
	const auto inner = style::rtlrect(st.padding.left() + shift, st.padding.top() - topMinus + shift, size, size, width());
	if (inner.contains(point)) {
		result.link = _data->loading() ? _cancell : _savel;
	}
	return result;
}

TextState Document::textState(QPoint point, StateRequest request) const {
	return textState(point, { width(), height() }, request, LayoutMode::Full);
}

TextState Document::textState(
		QPoint point,
		QSize layout,
		StateRequest request,
		LayoutMode mode) const {
	const auto width = layout.width();

	auto result = TextState(_parent);

	const auto &padding = _parent->bubblePadding();
	if (width < rect::m::sum::h(padding) + 1) {
		return result;
	}

	ensureDataMediaCreated();
	bool loaded = dataLoaded();

	updateStatusText();

	const auto topMinus = countTopMinus();
	const auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr, mode);
	const auto nameleft = st.padding.left() + st.thumbSize + st.thumbSkip;
	const auto nametop = st.nameTop - topMinus;
	const auto nameright = st.padding.right();
	auto namewidth = controlsWidth(width) - nameleft - nameright;
	const auto linktop = st.linkTop - topMinus;
	auto bottom = st.padding.top() + st.thumbSize + st.padding.bottom() - topMinus;
	const auto rthumb = style::rtlrect(st.padding.left(), st.padding.top() - topMinus, st.thumbSize, st.thumbSize, width);
	const auto innerSize = st::msgFileLayout.thumbSize;
	const auto inner = QRect(rthumb.x() + (rthumb.width() - innerSize) / 2, rthumb.y() + (rthumb.height() - innerSize) / 2, innerSize, innerSize);

	const auto filenameMoused = QRect(nameleft, nametop, namewidth, st::semiboldFont->height).contains(point);
	_tooltipFilename.setMoused(filenameMoused);
	if (const auto thumbed = Get<HistoryDocumentThumbed>()) {
		if ((_data->loading() || _data->uploading()) && rthumb.contains(point)) {
			result.link = _cancell;
			return result;
		}

		if (_data->status != FileUploadFailed) {
			if (style::rtlrect(nameleft, linktop, thumbed->linkw, st::semiboldFont->height, width).contains(point)) {
				result.link = (_data->loading() || _data->uploading())
					? thumbed->linkcancell
					: dataLoaded()
					? thumbed->linkopenwithl
					: thumbed->linksavel;
				return result;
			}
		}
	} else {
		if (const auto state = cornerDownloadTextState(point, request, mode); state.link) {
			return state;
		}
		if ((_data->loading() || _data->uploading()) && inner.contains(point) && !downloadInCorner()) {
			result.link = _cancell;
			return result;
		}
	}

	const auto voice = Get<HistoryDocumentVoice>();
	auto transcribeLength = 0;
	auto transcribeHeight = 0;
	auto painth = layout.height();
	if (voice) {
		auto waveformbottom = st.padding.top() - topMinus + st::msgWaveformMax + st::msgWaveformMin;
		if (const auto button = RowTranscribeButton(voice)) {
			const auto size = button->size();
			namewidth -= st::historyTranscribeSkip + size.width();
			const auto x = nameleft + namewidth + st::historyTranscribeSkip;
			const auto y = st.padding.top() - topMinus;
			if (QRect(QPoint(x, y), size).contains(point)) {
				result.link = button->link();
				return result;
			}
		}
		if (QRect(nameleft, nametop, namewidth, waveformbottom - nametop).contains(point)) {
			const auto state = ::Media::Player::instance()->getState(AudioMsgId::Type::Voice);
			if (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId())
				&& !::Media::Player::IsStoppedOrStopping(state.state)) {
				const auto hover = std::clamp(
					(point.x() - nameleft) / float64(namewidth),
					0.,
					1.);
				if (_voiceHoverProgress != hover) {
					_voiceHoverProgress = hover;
					repaint();
				}
				if (!voice->seeking()) {
					voice->setSeekingStart((point.x() - nameleft) / float64(namewidth));
				}
				result.link = voice->seekl;
				return result;
			}
		}
		if (_voiceHoverProgress >= 0) {
			_voiceHoverProgress = -1;
			repaint();
		}
		transcribeLength = voice->transcribeText.length();
		if (transcribeLength > 0) {
			auto captionw = width - rect::m::sum::h(padding);
			validateTranscribeLayout(voice, captionw);
			transcribeHeight = voice->transcribeHeight;
			painth -= transcribeHeight;
			bottom += transcribeSkip();
			if (point.y() >= bottom && point.y() < bottom + transcribeHeight) {
				if (transcribeShowMoreRect(voice, bottom).contains(point)) {
					result.link = voice->transcribe->link();
					return result;
				}
				const auto collapsed = (voice->transcribeShowMoreWidth > 0);
				const auto visible = (kCollapsedTranscribeLines + 1)
					* voice->transcribeText.lineHeight();
				const auto below = collapsed && (point.y() >= bottom + visible);
				const auto position = QPoint(
					point.x() - padding.left(),
					below ? (visible - 1) : (point.y() - bottom));
				const auto &excerpt = voice->transcribeExcerpt;
				auto state = !excerpt.isEmpty()
					? ExcerptStateToText(
						excerpt.getState(
							position,
							captionw,
							request.forText()),
						voice->transcribeExcerptFrom)
					: voice->transcribeText.getState(
						position,
						captionw,
						request.forText());
				if (below) {
					state.link = nullptr;
					state.uponSymbol = false;
				}
				result = TextState(_parent, state);
				return result;
			}
			bottom += transcribeHeight;
		}
	}

	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		if (point.y() >= bottom) {
			result.symbol += transcribeLength;
		}
		if (transcribeHeight) {
			painth -= st::mediaCaptionSkip;
			bottom += st::mediaCaptionSkip;
		}
		if (point.y() >= bottom) {
			result = TextState(_parent, captioned->caption.getState(
				point - QPoint(padding.left(), bottom),
				width - rect::m::sum::h(padding),
				request.forText()));
			result.symbol += transcribeLength;
			return result;
		}
		auto captionw = width - rect::m::sum::h(padding);
		painth -= captioned->caption.countHeight(captionw);
		if (isBubbleBottom()) {
			painth -= padding.bottom();
		}
	} else if (transcribeHeight && isBubbleBottom()) {
		painth -= padding.bottom();
	}
	const auto till = voice ? (nameleft + namewidth) : width;
	if (QRect(0, 0, till, painth).contains(point)
		&& (!_data->loading() || downloadInCorner())
		&& !_data->uploading()
		&& !_data->isNull()) {
		if (loaded || _dataMedia->canBePlayed()) {
			result.link = _openl;
		} else {
			result.link = _savel;
		}
		_tooltipFilename.updateTooltipForLink(result.link.get());
		return result;
	}
	_tooltipFilename.updateTooltipForState(result);
	return result;
}

void Document::updatePressed(QPoint point) {
	// LayoutMode should be passed here.
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		if (!voice->seeking()) {
			return;
		}
		const auto thumbed = Get<HistoryDocumentThumbed>();
		const auto &st = fileLayout(thumbed != nullptr);
		const auto nameleft = st.padding.left() + st.thumbSize + st.thumbSkip;
		const auto nameright = st.padding.right();
		const auto button = RowTranscribeButton(voice);
		const auto transcribeWidth = button
			? (st::historyTranscribeSkip + button->size().width())
			: 0;
		voice->setSeekingCurrent(std::clamp(
			(point.x() - nameleft)
				/ float64(controlsWidth(width())
					- transcribeWidth
					- nameleft
					- nameright),
			0.,
			1.));
		repaint();
	}
}

TextSelection Document::adjustSelection(
		TextSelection selection,
		TextSelectType type) const {
	auto transcribe = (const Ui::Text::String*)nullptr;
	auto caption = (const Ui::Text::String*)nullptr;
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		transcribe = &voice->transcribeText;
	}
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		caption = &captioned->caption;
	}
	const auto transcribeLength = transcribe ? transcribe->length() : 0;
	if (transcribe && selection.from < transcribeLength) {
		const auto adjusted = transcribe->adjustSelection(selection, type);
		if (selection.to <= transcribeLength) {
			return adjusted;
		}
		selection = TextSelection(adjusted.from, selection.to);
	}
	if (caption && selection.to > transcribeLength) {
		auto unshifted = transcribe
			? HistoryView::UnshiftItemSelection(selection, *transcribe)
			: selection;
		const auto adjusted = caption->adjustSelection(unshifted, type);
		const auto shifted = transcribe
			? HistoryView::ShiftItemSelection(adjusted, *transcribe)
			: adjusted;
		if (selection.from >= transcribeLength) {
			return shifted;
		}
		selection = TextSelection(selection.from, shifted.to);
	}
	return selection;
}

uint16 Document::fullSelectionLength() const {
	auto result = uint16();
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		result += voice->transcribeText.length();
	}
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		result += captioned->caption.length();
	}
	return result;
}

bool Document::hasTextForCopy() const {
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		if (!voice->transcribeText.isEmpty()) {
			return true;
		}
	}
	return Has<HistoryDocumentCaptioned>();
}

TextForMimeData Document::selectedText(TextSelection selection) const {
	auto result = TextForMimeData();
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		const auto length = voice->transcribeText.length();
		if (selection.from < length) {
			result.append(
				voice->transcribeText.toTextForMimeData(selection));
		}
		if (selection.to <= length) {
			return result;
		}
		selection = HistoryView::UnshiftItemSelection(
			selection,
			voice->transcribeText);
	}
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		if (!result.empty()) {
			result.append("\n\n");
		}
		result.append(captioned->caption.toTextForMimeData(selection));
	}
	return result;
}

SelectedQuote Document::selectedQuote(TextSelection selection) const {
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		const auto length = voice->transcribeText.length();
		if (selection.from < length) {
			return {};
		}
		selection = HistoryView::UnshiftItemSelection(
			selection,
			voice->transcribeText);
	}
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		return Element::FindSelectedQuote(
			captioned->caption,
			selection,
			_realParent);
	}
	return {};
}

TextSelection Document::selectionFromQuote(
		const SelectedQuote &quote) const {
	const auto voice = Get<HistoryDocumentVoice>();
	if (voice
		&& quote.item == _realParent
		&& quote.highlight.quoteOffset == kSearchQueryOffsetHint
		&& _realParent->Has<HistoryMessageTranscription>()) {
		const auto &query = quote.highlight.quote.text;
		const auto result = FindTranscribeQuery(
			_realParent,
			voice->transcribeText,
			query);
		auto &transcribes = _data->session().api().transcribes();
		if (!result.empty() && !transcribes.entry(_realParent).shown) {
			transcribes.markSearched(_realParent);
			voice->transcribeQuery = query;
			voice->transcribeLayoutWidth = 0;
		}
		return result;
	} else if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		const auto result = Element::FindSelectionFromQuote(
			captioned->caption,
			quote);
		if (result.empty()) {
			return {};
		} else if (const auto voice = Get<HistoryDocumentVoice>()) {
			return HistoryView::ShiftItemSelection(
				result,
				voice->transcribeText);
		}
		return result;
	}
	return {};
}

bool Document::uploading() const {
	return _data->uploading();
}

int Document::thumbedLinkMaxWidth() const {
	if (Has<HistoryDocumentThumbed>()) {
		const auto w = [](const QString &text) {
			return st::semiboldFont->width(Ui::Text::Upper(text));
		};
		return std::max({
			w(tr::lng_media_download(tr::now)),
			w(tr::lng_media_open_with(tr::now)),
			w(tr::lng_media_cancel(tr::now)),
		});
	}
	return 0;
}

void Document::setStatusSize(int64 newSize, TimeId realDuration) const {
	const auto duration = (_data->isSong()
		|| _data->isVoiceMessage()
		|| _transcribedRound)
		? _data->duration()
		: -1;
	File::setStatusSize(
		newSize,
		_data->size,
		(duration >= 0) ? duration / 1000 : -1,
		realDuration);
	if (auto thumbed = Get<HistoryDocumentThumbed>()) {
		if (_statusSize == Ui::FileStatusSizeReady) {
			thumbed->link = tr::lng_media_download(tr::now, tr::upper);
		} else if (_statusSize == Ui::FileStatusSizeLoaded) {
			thumbed->link = tr::lng_media_open_with(tr::now, tr::upper);
		} else if (_statusSize == Ui::FileStatusSizeFailed) {
			thumbed->link = tr::lng_media_download(tr::now, tr::upper);
		} else if (_statusSize >= 0) {
			thumbed->link = tr::lng_media_cancel(tr::now, tr::upper);
		} else {
			thumbed->link = tr::lng_media_open_with(tr::now, tr::upper);
		}
		thumbed->linkw = st::semiboldFont->width(thumbed->link);
	}
}

bool Document::updateStatusText(std::optional<int> *voicePositionMs) const {
	auto showPause = false;
	auto statusSize = int64();
	auto realDuration = TimeId();
	const auto mediaEditor = (_parent->context() == Context::MediaEditor);
	if (_data->status == FileDownloadFailed || _data->status == FileUploadFailed) {
		statusSize = Ui::FileStatusSizeFailed;
	} else if (mediaEditor) {
		statusSize = dataLoaded()
			? Ui::FileStatusSizeLoaded
			: Ui::FileStatusSizeReady;
	} else if (_data->uploading()) {
		statusSize = _data->uploadingData->offset;
	} else if (_data->loading()) {
		statusSize = _data->loadOffset();
	} else if (dataLoaded()) {
		statusSize = Ui::FileStatusSizeLoaded;
	} else {
		statusSize = Ui::FileStatusSizeReady;
	}

	if (mediaEditor) {
	} else if (_data->isVoiceMessage() || _transcribedRound) {
		const auto state = ::Media::Player::instance()->getState(AudioMsgId::Type::Voice);
		if (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId())
			&& !::Media::Player::IsStoppedOrStopping(state.state)) {
			if (auto voice = Get<HistoryDocumentVoice>()) {
				bool was = (voice->playback != nullptr);
				voice->ensurePlayback(this);
				if (!was || state.position != voice->playback->position) {
					auto prg = state.length
						? std::clamp(
							float64(state.position) / state.length,
							0.,
							1.)
						: 0.;
					if (voice->playback->position < state.position) {
						voice->playback->progress.start(prg);
					} else {
						voice->playback->progress = anim::value(0., prg);
					}
					voice->playback->position = state.position;
					voice->playback->progressAnimation.start();
				}
				voice->lastDurationMs = static_cast<int>((state.length * 1000LL) / state.frequency); // Bad :(
				if (voicePositionMs && state.frequency > 0) {
					*voicePositionMs = voice->seeking()
						? int(voice->seekingCurrent()
							* state.length
							* 1000.
							/ state.frequency)
						: int(state.position * 1000 / state.frequency);
				}
			}

			statusSize = -1 - (state.position / state.frequency);
			realDuration = (state.length / state.frequency);
			showPause = ::Media::Player::ShowPauseIcon(state.state);
		} else {
			if (auto voice = Get<HistoryDocumentVoice>()) {
				voice->checkPlaybackFinished();
			}
		}
		if (!showPause && (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId()))) {
			showPause = ::Media::Player::instance()->isSeeking(AudioMsgId::Type::Voice);
		}
	} else if (_data->isAudioFile()) {
		const auto state = ::Media::Player::instance()->getState(AudioMsgId::Type::Song);
		if (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId())
			&& !::Media::Player::IsStoppedOrStopping(state.state)) {
			statusSize = -1 - (state.position / state.frequency);
			realDuration = (state.length / state.frequency);
			showPause = ::Media::Player::ShowPauseIcon(state.state);
		} else {
		}
		if (!showPause && (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId()))) {
			showPause = ::Media::Player::instance()->isSeeking(AudioMsgId::Type::Song);
		}
	}

	if (statusSize != _statusSize) {
		setStatusSize(statusSize, realDuration);
	}
	if (_data->uploading() && _data->uploadingData->preparing) {
		const auto percent = int(base::SafeRound(
			_data->uploadingData->prepareProgress * 100));
		_statusText = tr::lng_send_video_preparing(
			tr::now,
			lt_progress,
			QString::number(percent));
		_statusSize = Ui::FileStatusSizeReady;
	}
	return showPause;
}

void Document::paintTranscribed(
		QPainter &p,
		const PaintContext &context,
		QPoint position,
		int availableWidth,
		std::optional<int> positionMs,
		TextSelection selection) const {
	if (!p.isActive()) {
		return;
	}
	const auto voice = Get<HistoryDocumentVoice>();
	const auto collapsed = (voice->transcribeShowMoreWidth > 0);
	const auto excerpt = !voice->transcribeExcerpt.isEmpty();
	const auto from = voice->transcribeExcerptFrom;
	const auto &text = excerpt
		? voice->transcribeExcerpt
		: voice->transcribeText;
	auto searched = (_realParent->Has<HistoryMessageTranscription>()
		&& !_parent->hasVisibleText())
		? context.computeHighlightCache()
		: std::nullopt;
	if (searched) {
		if (excerpt) {
			searched->range = ExcerptSelection(searched->range, from);
		}
		positionMs = std::nullopt;
	}
	const auto lineHeight = voice->transcribeText.lineHeight();
	const auto fadeTop = position.y()
		+ kCollapsedTranscribeLines * lineHeight;
	const auto line = QRect(0, 0, availableWidth, lineHeight);
	const auto cut = transcribeShowMoreRect(voice, position.y()).translated(
		-position.x(),
		-fadeTop);
	static auto cache = QImage();
	const auto fade = Ui::Text::LinePostprocess{
		.method = [=](int index) -> Fn<void(QImage&)> {
			if (index != kCollapsedTranscribeLines) {
				return nullptr;
			}
			return [=](QImage &image) {
				FadeCollapsedTranscribeLine(image, line, cut);
			};
		},
		.cache = &cache,
	};
	const auto stm = context.messageStyle();
	auto args = Ui::Text::PaintContext{
		.position = position,
		.availableWidth = availableWidth,
		.clip = context.clip,
		.palette = context.textPalette,
		.paused = context.paused,
		.selection = (excerpt
			? ExcerptSelection(selection, from)
			: selection),
		.highlight = (searched ? &*searched : nullptr),
		.useFullWidth = collapsed,
		.linePostprocess = collapsed ? &fade : nullptr,
	};
	const auto active = (positionMs || _transcribeHighlight)
		&& validateTranscribeHighlight(
			positionMs,
			availableWidth,
			p.paintEngine()->paintDevice()->devicePixelRatioF());
	const auto state = _transcribeHighlight.get();
	if (!state) {
		p.setPen(stm->historyTextFg);
		text.draw(p, args);
		return;
	}
	const auto dark = context.st->dark();
	const auto out = context.outbg;
	const auto opacity = state->opacity.value(state->shown ? 1. : 0.);
	if (opacity > 0.) {
		const auto progress = state->change.value(1.);
		const auto plate = TranscribePlate(state->from, state->to, progress);
		auto rect = QRectF(
			QPointF(),
			plate.size() * TranscribeBounce(progress));
		rect.moveCenter(plate.center() + QPointF(position));
		const auto radius = rect.height() * kTranscribePlateRadius;
		const auto alpha = (dark ? 0.25 : (out ? 0.21 : 0.14));
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::with_alpha(stm->msgFileBg->c, alpha * opacity));
		p.drawRoundedRect(rect, radius, radius);
	}
	const auto dimmed = QPen(anim::with_alpha(
		stm->historyTextFg->c,
		(dark ? (out ? 0.55 : 0.47) : (out ? 0.36 : 0.40))));
	if (active && state->unit < 0) {
		p.setPen(dimmed);
	} else {
		p.setPen(stm->historyTextFg);
		if (active && !state->range.empty()) {
			args.progress = {
				.range = state->range,
				.current = &stm->msgFileThumbLinkFg->p,
				.future = &dimmed,
			};
		}
	}
	text.draw(p, args);
}

bool Document::validateTranscribeHighlight(
		std::optional<int> positionMs,
		int availableWidth,
		float64 ratio) const {
	const auto update = [=] { repaint(); };
	const auto untracked = Ui::Animations::Simple::Tracking::None;
	if (!positionMs) {
		const auto state = _transcribeHighlight.get();
		if (base::take(state->shown)) {
			state->width = 0;
			state->opacity.start(
				update,
				state->opacity.value(1.),
				0.,
				kTranscribeFadeOutDuration,
				anim::sineInOut,
				untracked);
		} else if (!state->opacity.animating()) {
			_transcribeHighlight = nullptr;
		}
		return false;
	}
	const auto voice = Get<HistoryDocumentVoice>();
	const auto session = &_realParent->history()->session();
	const auto &entry = session->api().transcribes().entry(_realParent);
	const auto saved = _realParent->Get<HistoryMessageTranscription>();
	const auto error = !saved
		&& (entry.failed || entry.toolong || entry.unrecognized);
	const auto &units = saved ? saved->units : entry.units;
	if (units.empty()
		|| error
		|| _transcribedRound
		|| voice->transcribeShowMoreWidth) {
		_transcribeHighlight = nullptr;
		return false;
	} else if (!_transcribeHighlight) {
		_transcribeHighlight = std::make_unique<TranscribeHighlight>();
	}
	const auto state = _transcribeHighlight.get();
	const auto index = int(ranges::upper_bound(
		units,
		*positionMs,
		ranges::less(),
		&Api::Transcribes::Unit::startMs) - begin(units)) - 1;
	if (state->unit == index
		&& state->width == availableWidth
		&& state->ratio == ratio) {
		return true;
	}
	const auto changed = (state->unit != index);
	state->unit = index;
	state->width = availableWidth;
	state->ratio = ratio;

	const auto &text = voice->transcribeText;
	state->range = (index >= 0)
		? TranscribedUnitSelection(units[index], text)
		: TextSelection();
	auto target = QRectF();
	if (!state->range.empty()) {
		const auto core = TranscribedUnitSelection(
			TranscribedUnitCore(
				units[index],
				saved ? saved->text : entry.result),
			text);
		const auto rects = text.countHighlightRects({ &core, 1 }, {
			.geometry = Ui::Text::SimpleGeometry(
				std::min(availableWidth, text.maxWidth()),
				0,
				0,
				false),
			.ratio = ratio,
		});
		if (!rects.empty()) {
			const auto padding = kTranscribePlatePadding
				* st::messageTextStyle.font->size();
			target = QRectF(rects.front()).marginsAdded(
				{ padding, 0., padding, 0. });
		}
	}

	if (target.isEmpty()) {
		state->shown = false;
		state->change.stop();
		state->opacity.stop();
	} else if (!state->shown) {
		state->shown = true;
		state->from = state->to = target;
		state->change.stop();
		state->change.start(
			update,
			0.,
			1.,
			kTranscribeChangeDuration,
			anim::linear,
			untracked);
		state->opacity.start(
			update,
			state->opacity.value(0.),
			1.,
			kTranscribeFadeInDuration,
			anim::sineInOut,
			untracked);
	} else if (changed) {
		const auto progress = state->change.value(1.);
		state->from = (state->to.y() == target.y())
			? TranscribePlate(state->from, state->to, progress)
			: target;
		state->to = target;
		state->change.stop();
		state->change.start(
			update,
			0.,
			1.,
			kTranscribeChangeDuration,
			anim::linear,
			untracked);
	} else if (state->to != target) {
		state->from = state->to = target;
	}
	return true;
}

const style::HistoryFileLayout &Document::fileLayout(
		bool thumbed,
		LayoutMode mode) const {
	if (mode == LayoutMode::Full) {
		return DocumentFileLayout(_parent, thumbed);
	} else if (_parent->bubbleless()) {
		return thumbed
			? st::msgFileThumbLayoutGroupedBubbleless
			: st::msgFileLayoutGroupedBubbleless;
	}
	return thumbed
		? st::msgFileThumbLayoutGrouped
		: st::msgFileLayoutGrouped;
}

int Document::countTopMinus() const {
	return (isBubbleTop() || _parent->bubbleless())
		? 0
		: st::msgFileTopMinus;
}

int Document::transcribeSkip() const {
	return _parent->bubbleless() ? st::msgFileLayout.padding.bottom() : 0;
}

int Document::controlsWidth(int width) const {
	return (_parent->bubbleless() && Has<HistoryDocumentVoice>())
		? std::min(width, maxWidth())
		: width;
}

void Document::validateTranscribeLayout(
		not_null<const HistoryDocumentVoice*> voice,
		int captionw) const {
	if (voice->transcribeLayoutWidth == captionw) {
		return;
	}
	const auto &text = voice->transcribeText;
	voice->transcribeLayoutWidth = captionw;
	voice->transcribeShowMoreWidth = 0;
	voice->transcribeExcerpt = Ui::Text::String();
	if (!voice->transcribeCollapsed) {
		voice->transcribeHeight = text.countHeight(captionw);
		return;
	}
	const auto skip = (_parent->hasVisibleText() || !isBubbleBottom())
		? 0
		: _parent->skipBlockWidth();
	auto elided = false;
	auto geometry = Ui::Text::SimpleGeometry(
		captionw,
		kCollapsedTranscribeLines + 1,
		0,
		false);
	geometry.outElided = &elided;
	const auto fit = text.countDimensions(geometry, {
		.lineWidths = true,
		.reserve = kCollapsedTranscribeLines + 1,
	});
	voice->transcribeHeight = fit.height;
	const auto &lines = fit.lineWidths;
	// A third line no wider than the date skip block holds no text.
	if (!elided
		&& (int(lines.size()) <= kCollapsedTranscribeLines
			|| lines.back() <= skip)) {
		return;
	}
	const auto &padding = st::historyTranscribePillPadding;
	const auto pillWidth = std::min(
		(padding.left()
			+ st::historyTranscribeInIcon.width()
			+ st::historyTranscribePillSkip
			+ st::historyTranscribePillFont->width(
				tr::lng_audio_transcribe_show(tr::now))
			+ padding.right()),
		captionw);
	voice->transcribeShowMoreWidth = pillWidth;
	const auto line = text.lineHeight();
	const auto pill = st::historyTranscribePillHeight;
	const auto date = (_parent->hasVisibleText() || !isBubbleBottom())
		? 0
		: _parent->skipBlockHeight();
	voice->transcribeHeight = kCollapsedTranscribeLines * line
		+ ((pillWidth + 2 * skip <= captionw)
			? std::max(line + date, pill)
			: (std::max(line, pill) + date));
	if (!voice->transcribeQuery.isEmpty()) {
		validateTranscribeExcerpt(voice, captionw);
	}
}

void Document::validateTranscribeExcerpt(
		not_null<const HistoryDocumentVoice*> voice,
		int captionw) const {
	const auto &text = voice->transcribeText;
	const auto base = text.toString();
	const auto found = FindTranscribeQuery(
		_realParent,
		text,
		voice->transcribeQuery);
	if (found.empty()
		|| found.to > base.size()
		|| TranscribeRangeShown(text, found, captionw)) {
		return;
	}
	const auto excerpt = [&](int offset) {
		voice->transcribeExcerptFrom = offset;
		voice->transcribeExcerpt = Ui::Text::String(
			st::messageTextStyle,
			tr::marked(Ui::kQEllipsis + base.mid(offset)),
			kMarkupTextOptions,
			text.minResizeWidth());
	};
	const auto font = st::messageTextStyle.font;
	auto end = int(found.from);
	while (end > 0 && base[end - 1].isSpace()) {
		--end;
	}
	auto from = int(found.from);
	for (auto i = end; i > 0;) {
		i -= (i > 1 && base[i - 1].isLowSurrogate()) ? 2 : 1;
		if (base[i] == QChar::LineFeed
			|| font->elidew + font->width(base.mid(i, end - i)) > captionw) {
			break;
		}
		from = i;
	}
	for (auto i = from; i < int(found.from); ++i) {
		if ((!i || base[i - 1].isSpace()) && !base[i].isSpace()) {
			from = i;
			break;
		}
	}
	if (from > 0 && from < int(found.from)) {
		excerpt(from);
		if (TranscribeRangeShown(
				voice->transcribeExcerpt,
				ExcerptSelection(found, from),
				captionw)) {
			return;
		}
	}
	if (found.from > 0) {
		excerpt(found.from);
	}
}

QRect Document::transcribeShowMoreRect(
		not_null<const HistoryDocumentVoice*> voice,
		int top) const {
	const auto width = voice->transcribeShowMoreWidth;
	return QRect(
		(_parent->bubblePadding().left()
			+ (voice->transcribeLayoutWidth - width) / 2),
		top + kCollapsedTranscribeLines * voice->transcribeText.lineHeight(),
		width,
		st::historyTranscribePillHeight);
}

QMargins Document::bubbleMargins() const {
	if (!Has<HistoryDocumentThumbed>()) {
		return _parent->bubblePadding();
	}
	const auto padding = fileLayout(true).padding;
	return QMargins(padding.left(), padding.top(), padding.right(), padding.bottom());
}

int Document::bubbleWidthLimit() const {
	const auto voice = Get<HistoryDocumentVoice>();
	return (voice && _parent->bubbleless())
		? (voice->transcribeText.maxWidth()
			+ rect::m::sum::h(_parent->bubblePadding()))
		: 0;
}

void Document::refreshCaption(bool last) {
	const auto applySkipBlock = [&](Ui::Text::String &caption) {
		const auto skip = last ? _parent->skipBlockWidth() : 0;
		if (skip) {
			caption.updateSkipBlock(
				_parent->skipBlockWidth(),
				_parent->skipBlockHeight());
		} else {
			caption.removeSkipBlock();
		}
	};
	if (const auto now = Get<HistoryDocumentCaptioned>()) {
		applySkipBlock(now->caption);
		return;
	}
	auto caption = createCaption();
	if (caption.isEmpty()) {
		return;
	}
	AddComponents(HistoryDocumentCaptioned::Bit());
	const auto captioned = Get<HistoryDocumentCaptioned>();
	captioned->caption = std::move(caption);
	applySkipBlock(captioned->caption);
}

int Document::widenGroupingMaxWidth(int current, bool last) {
	refreshCaption(last);
	const auto captioned = Get<HistoryDocumentCaptioned>();
	if (!captioned) {
		return current;
	}
	const auto &caption = captioned->caption;
	const auto padding = rect::m::sum::h(_parent->bubblePadding());
	const auto proseFull = padding + caption.maxWidth();
	const auto proseCapped = _parent->bubbleless()
		? proseFull
		: std::min(proseFull, int(st::msgMaxWidth));
	const auto monospaceRaw = caption.countMaxMonospaceWidth();
	const auto monospaceFull = monospaceRaw
		? (padding + monospaceRaw)
		: 0;
	return std::max({ current, proseCapped, monospaceFull });
}

QMargins Document::paddingForGrouping() const {
	const auto thumbed = Has<HistoryDocumentThumbed>();
	return fileLayout(thumbed, LayoutMode::Grouped).padding;
}

QSize Document::sizeForGroupingOptimal(int maxWidth, bool last) const {
	const auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr, LayoutMode::Grouped);
	auto height = st.padding.top() + st.thumbSize + st.padding.bottom();
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		auto captionw = maxWidth
			- rect::m::sum::h(_parent->bubblePadding());
		height += captioned->caption.countHeight(captionw);
	}
	return { maxWidth, height };
}

QSize Document::sizeForGrouping(int width) const {
	const auto thumbed = Get<HistoryDocumentThumbed>();
	const auto &st = fileLayout(thumbed != nullptr, LayoutMode::Grouped);
	auto height = st.padding.top() + st.thumbSize + st.padding.bottom();
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		auto captionw = width
			- rect::m::sum::h(_parent->bubblePadding());
		height += captioned->caption.countHeight(captionw);
	}
	return { maxWidth(), height };
}

void Document::drawGrouped(
		QPainter &p,
		const PaintContext &context,
		const QRect &geometry,
		RectParts sides,
		Ui::BubbleRounding rounding,
		float64 highlightOpacity,
		not_null<uint64*> cacheKey,
		not_null<QPixmap*> cache) const {
	const auto maybeMediaHighlight = context.highlightPathCache
		&& context.highlightPathCache->isEmpty();
	const auto origin = geometry.topLeft();
#if defined(Q_OS_WIN) && defined(_M_ARM64)
	// Workaround MSVC ARM64 /O2 codegen bug: QPointF(QPoint(0, -3))
	// produces yp == ~4.29e9 instead of -3.0 here. Touching the ints
	// through a volatile load first forces correct sign-extension on
	// the path that feeds QPointF's int->double conversion.
	[[maybe_unused]] volatile auto touch = 0 + origin.x() + origin.y();
#endif // defined(Q_OS_WIN) && defined(_M_ARM64)
	const auto forigin = QPointF(origin);
	p.translate(forigin);
	draw(
		p,
		context.translated(-geometry.topLeft()),
		geometry.width(),
		LayoutMode::Grouped,
		rounding);
	if (maybeMediaHighlight
		&& !context.highlightPathCache->isEmpty()) {
		context.highlightPathCache->translate(geometry.topLeft());
	}
	p.translate(-geometry.topLeft());
}

TextState Document::getStateGrouped(
		const QRect &geometry,
		RectParts sides,
		QPoint point,
		StateRequest request) const {
	point -= geometry.topLeft();
	return textState(
		point,
		geometry.size(),
		request,
		LayoutMode::Grouped);
}

void Document::paintPlaybackBlobs(
		QPainter &p,
		const PaintContext &context,
		QRect inner) const {
	if (anim::Disabled() || _drawTtl) {
		return;
	}
	const auto voice = Get<HistoryDocumentVoice>();
	if (!voice || !voice->playback) {
		return;
	}
	const auto voiceData = _transcribedRound
		? _data->round()
		: _data->voice();
	if (!voiceData) {
		return;
	}
	auto &playback = *voice->playback;
	if (!playback.blobs) {
		playback.blobs = std::make_unique<Ui::Paint::Blobs>(
			VoicePlaybackBlobs(),
			kVoiceBlobLevelDuration,
			1.);
	}

	const auto margin = int(playback.blobs->maxRadius())
		+ st::lineWidth
		- inner.width() / 2;
	const auto bounds = inner.adjusted(-margin, -margin, margin, margin);
	playback.blobsRect = (_parent->media() == this
		&& !_transcribedRound
		&& !context.gestureHorizontal.visualTranslationFor(
			_realParent->id.bare)
		&& !_parent->delegate()->elementInSelectionMode(_parent).progress)
		? bounds.translated(_parent->mediaTopLeft())
		: QRect();

	const auto &waveform = voiceData->waveform;
	auto loudness = 0.;
	if (!waveform.isEmpty() && waveform.at(0) >= 0) {
		const auto count = int(waveform.size());
		const auto progress = std::clamp(playback.progress.current(), 0., 1.);
		const auto center = std::clamp(int(progress * count), 0, count - 1);
		auto peak = 0;
		for (auto i = center - 1; i <= center + 1; ++i) {
			if (i >= 0 && i < count) {
				peak = std::max(peak, int(waveform.at(i)));
			}
		}
		const auto maxValue = std::max(1, int(voiceData->wavemax));
		loudness = std::sqrt(std::clamp(peak / float64(maxValue), 0., 1.));
	}
	const auto level = kVoiceBlobIdleLevel
		+ (1. - kVoiceBlobIdleLevel) * loudness;
	playback.blobs->setLevel(level);

	const auto now = context.now;
	if (!playback.blobsLastUpdate) {
		playback.blobsLastUpdate = now;
	}
	playback.blobs->updateLevel(now - playback.blobsLastUpdate);
	playback.blobsLastUpdate = now;

	p.save();
	p.translate(QRectF(inner).center());
	auto hq = PainterHighQualityEnabler(p);
	playback.blobs->paint(p, QBrush(context.messageStyle()->msgFileBg->c));
	p.restore();
}

bool Document::voiceProgressAnimationCallback(crl::time now) {
	if (anim::Disabled()) {
		now += (2 * kAudioVoiceMsgUpdateView);
	}
	if (const auto voice = Get<HistoryDocumentVoice>()) {
		if (voice->playback) {
			auto &playback = *voice->playback;
			const auto activeWidth = [&] {
				return base::SafeRound(
					playback.waveformWidth * playback.progress.current());
			};
			const auto before = activeWidth();
			const auto dt = (now - playback.progressAnimation.started())
				/ float64(2 * kAudioVoiceMsgUpdateView);
			if (dt >= 1.) {
				playback.progressAnimation.stop();
				playback.progress.finish();
			} else {
				playback.progress.update(std::min(dt, 1.), anim::linear);
			}
			if (dt < 1.
				&& !playback.blobsRect.isEmpty()
				&& playback.waveformWidth > 0
				&& before == activeWidth()
				&& !voice->seeking()
				&& voice->transcribeText.isEmpty()) {
				_parent->repaint(playback.blobsRect);
			} else {
				repaint();
			}
			return (dt < 1.);
		}
	}
	return false;
}

void Document::clickHandlerActiveChanged(const ClickHandlerPtr &p, bool active) {
	if (!active && _voiceHoverProgress >= 0) {
		if (const auto voice = Get<HistoryDocumentVoice>()) {
			if (p == voice->seekl) {
				_voiceHoverProgress = -1;
				repaint();
			}
		}
	}
}

void Document::clickHandlerPressedChanged(const ClickHandlerPtr &p, bool pressed) {
	if (auto voice = Get<HistoryDocumentVoice>()) {
		if (pressed && p == voice->seekl && !voice->seeking()) {
			voice->startSeeking();
		} else if (!pressed && voice->seeking()) {
			const auto type = AudioMsgId::Type::Voice;
			const auto state = ::Media::Player::instance()->getState(type);
			if (state.id == AudioMsgId(_data, _realParent->fullId(), state.id.externalPlayId()) && state.length) {
				const auto currentProgress = voice->seekingCurrent();
				::Media::Player::instance()->finishSeeking(
					AudioMsgId::Type::Voice,
					currentProgress);

				voice->ensurePlayback(this);
				voice->playback->position = 0;
				voice->playback->progress = anim::value(currentProgress, currentProgress);
			}
			voice->stopSeeking();
		}
	}
	File::clickHandlerPressedChanged(p, pressed);
}

void Document::refreshParentId(not_null<HistoryItem*> realParent) {
	File::refreshParentId(realParent);

	const auto fullId = realParent->fullId();
	if (auto thumbed = Get<HistoryDocumentThumbed>()) {
		if (thumbed->linksavel) {
			thumbed->linksavel->setMessageId(fullId);
		}
		if (thumbed->linkopenwithl) {
			thumbed->linkopenwithl->setMessageId(fullId);
		}
		if (thumbed->linkcancell) {
			thumbed->linkcancell->setMessageId(fullId);
		}
	}
	if (auto voice = Get<HistoryDocumentVoice>()) {
		if (voice->seekl) {
			voice->seekl->setMessageId(fullId);
		}
	}
}

void Document::parentTextUpdated() {
	RemoveComponents(HistoryDocumentCaptioned::Bit());
}

void Document::hideSpoilers() {
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		captioned->caption.setSpoilerRevealed(false, anim::type::instant);
	}
}

Ui::Text::String Document::createCaption() const {
	return File::createCaption(_realParent);
}

int Document::contributedMaxMonospaceWidth() const {
	if (const auto captioned = Get<HistoryDocumentCaptioned>()) {
		return captioned->caption.countMaxMonospaceWidth();
	}
	return 0;
}

void Document::TooltipFilename::setElided(bool value) {
	if (_elided != value) {
		_elided = value;
		_stale = true;
	}
}

void Document::TooltipFilename::setMoused(bool value) {
	if (_moused != value) {
		_moused = value;
		_stale = true;
	}
}

void Document::TooltipFilename::setTooltipText(QString text) {
	if (_tooltip != text) {
		_tooltip = text;
		_stale = true;
	}
}

void Document::TooltipFilename::updateTooltipForLink(ClickHandler *link) {
	if (_lastLink != link) {
		_lastLink = link;
		_stale = true;
	}
	if (_stale && link) {
		_stale = false;
		link->setProperty(
			kDocumentFilenameTooltipProperty,
			(_elided && _moused) ? _tooltip : QString());
	}
}

void Document::TooltipFilename::updateTooltipForState(
		TextState &state) const {
	if (_elided && _moused) {
		state.customTooltip = true;
		state.customTooltipText = _tooltip;
	}
}

bool DrawThumbnailAsSongCover(
		QPainter &p,
		const style::color &colored,
		const std::shared_ptr<Data::DocumentMedia> &dataMedia,
		const QRect &rect,
		const style::color *selectionOverlay) {
	if (!dataMedia) {
		return false;
	}

	auto cover = QPixmap();
	const auto scaled = [&](not_null<Image*> image) {
		const auto aspectRatio = Qt::KeepAspectRatioByExpanding;
		return image->size().scaled(rect.size(), aspectRatio);
	};
	const auto args = Images::PrepareArgs{
		.colored = &colored,
		.options = Images::Option::RoundCircle,
		.outer = rect.size(),
	};
	if (const auto normal = dataMedia->thumbnail()) {
		cover = normal->pixSingle(scaled(normal), args);
	} else if (const auto blurred = dataMedia->thumbnailInline()) {
		cover = blurred->pixSingle(scaled(blurred), args.blurred());
	} else {
		return false;
	}
	if (selectionOverlay) {
		auto selectedCover = Images::Colored(
			cover.toImage(),
			*selectionOverlay);
		cover = QPixmap::fromImage(
			std::move(selectedCover),
			Qt::ColorOnly);
	}
	p.drawPixmap(rect.topLeft(), cover);

	return true;
}

const style::HistoryFileLayout &DocumentFileLayout(
		not_null<const Element*> view,
		bool thumbed) {
	if (view->bubbleless()) {
		return thumbed
			? st::msgFileThumbLayoutBubbleless
			: st::msgFileLayoutBubbleless;
	}
	return thumbed ? st::msgFileThumbLayout : st::msgFileLayout;
}

rpl::producer<> TTLVoiceStops(FullMsgId fullId) {
	return rpl::merge(
		::Media::Player::instance()->updatedNotifier(
		) | rpl::filter([=](::Media::Player::TrackState state) {
			return (state.id.contextId() != fullId)
				&& !::Media::Player::IsStoppedOrStopping(state.state)
				&& !::Media::Player::IsPausedOrPausing(state.state);
		}) | rpl::to_empty,
		::Media::Player::instance()->tracksFinished(
		) | rpl::filter([=](AudioMsgId::Type type) {
			return (type == AudioMsgId::Type::Voice);
		}) | rpl::to_empty,
		::Media::Player::instance()->stops(AudioMsgId::Type::Voice)
	);
}

} // namespace HistoryView

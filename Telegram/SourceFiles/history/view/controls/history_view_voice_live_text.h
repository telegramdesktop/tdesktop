/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/unique_qptr.h"
#include "history/view/controls/history_view_voice_live_effects.h"
#include "speech/speech_recognizer.h"
#include "ui/effects/animations.h"
#include "ui/effects/glare.h"
#include "ui/layers/box_content.h"
#include "ui/text/text.h"
#include "ui/rp_widget.h"

class History;
struct HistoryTranscription;

namespace style {
struct RecordBar;
} // namespace style

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
class DraftKey;
struct AiComposeTone;
struct Draft;
} // namespace Data

namespace Ui {
class IconButton;
class InputField;
class PopupMenu;
class RoundButton;
template <typename Widget>
class FadeWrap;
} // namespace Ui

namespace HistoryView::Controls {

class VoiceRecordButton;

[[nodiscard]] bool CanSendLiveText(
	std::shared_ptr<ChatHelpers::Show> show,
	History *history,
	Data::DraftKey key,
	not_null<const Ui::InputField*> field);
void DropSentDraft(
	not_null<History*> history,
	Data::DraftKey key,
	not_null<const Ui::InputField*> field,
	const TextWithTags *sent);
[[nodiscard]] std::unique_ptr<Data::Draft> TakeHeldDraft(
	not_null<History*> history,
	Data::DraftKey key,
	not_null<const Ui::InputField*> field);

class VoiceLiveText final : public Ui::RpWidget {
public:
	struct Trim {
		float64 from = 0.;
		float64 till = std::numeric_limits<float64>::infinity();
	};
	struct Dictation {
		std::vector<Speech::Recognizer::Unit> kept;
		Trim trim;
		float64 origin = 0.;
		float64 start = 0.;
	};

	VoiceLiveText(
		not_null<Ui::RpWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		const style::RecordBar &st,
		not_null<Speech::Recognizer*> recognizer,
		not_null<VoiceRecordButton*> level,
		Fn<void()> settings,
		Fn<void(QString)> send,
		bool allowAi = true);
	~VoiceLiveText();

	void place(QRect bar, int trailing);
	void pause();
	void resume(float64 shift);
	void setTrim(Trim trim, bool dragging);
	void trimApplied(float64 origin);
	[[nodiscard]] std::optional<QString> editedText() const;
	void restoreEditedText(QString text);
	[[nodiscard]] rpl::producer<> edits() const;
	[[nodiscard]] std::optional<Dictation> dictation() const;
	[[nodiscard]] bool handlesKeys() const;
	[[nodiscard]] base::unique_qptr<Ui::RpWidget> createGhost();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	struct Composed {
		TextWithEntities marked;
		QString text;
	};
	struct Extent {
		int height = 0;
		int scroll = 0;

		friend inline bool operator==(Extent, Extent) = default;
	};

	[[nodiscard]] Composed composed() const;
	void refresh();
	void refresh(Composed value);
	void animateText();
	void layout();
	void updateGeometry();
	[[nodiscard]] Extent currentExtent() const;
	[[nodiscard]] QRect fieldRect() const;
	[[nodiscard]] QRect textWindow() const;
	[[nodiscard]] QRect extentWindow(Extent extent) const;
	[[nodiscard]] LiveTextPalette textPalette() const;
	void updateGlow(float64 level);
	void updateGlowArea();
	void updateRow();
	void toggleRow(bool starting);
	void animateRow(float64 paused);
	void finishRow();
	void settle();
	[[nodiscard]] bool loadingShown() const;
	[[nodiscard]] float64 completionTime() const;
	void paintCompletion(QPainter &p);
	void updateShimmer();
	void paintShimmer(QPainter &p);
	void setRowText(int available);
	void showMenu();
	void popupMenu(not_null<QWidget*> anchor);
	void sendText();
	void startEditing(QPoint point);
	void showStyles();
	void showStylesBox();
	void applyStyle(const Data::AiComposeTone *tone);
	void styled(const QString &text, const QString &source, bool fixed);
	void styleFailed(const QString &error);
	void cancelStyle();
	void reset();
	void swapText(Fn<void()> apply);

	const std::shared_ptr<ChatHelpers::Show> _show;
	const style::RecordBar &_st;
	const not_null<Speech::Recognizer*> _recognizer;
	const Fn<void(QString)> _submit;
	const not_null<Ui::FadeWrap<Ui::IconButton>*> _settings;
	const not_null<Ui::FadeWrap<Ui::RoundButton>*> _language;
	const not_null<Ui::FadeWrap<Ui::RoundButton>*> _send;
	const not_null<Ui::FadeWrap<Ui::IconButton>*> _fieldSend;
	const not_null<Ui::FadeWrap<Ui::RoundButton>*> _enhance;
	const not_null<Ui::FadeWrap<Ui::RoundButton>*> _styles;
	const not_null<Ui::IconButton*> _reset;
	const not_null<Ui::RpWidget*> _loading;
	const not_null<Ui::RpWidget*> _shimmer;
	base::unique_qptr<Ui::PopupMenu> _menu;
	base::unique_qptr<Ui::InputField> _field;
	Ui::BoxPointer _box;
	base::Timer _styleTimer;
	Ui::Text::String _text{ 1 };
	LiveTextEffects _effects;
	LiveTextRebuild _rebuild;
	Ui::GlareEffect _glare;
	QImage _shimmerMask;
	QImage _shimmerFrame;
	std::vector<Speech::Recognizer::Unit> _kept;
	std::optional<QString> _head;
	std::optional<QString> _fixed;
	rpl::event_stream<> _edits;
	std::optional<QString> _original;
	TextWithEntities _marked;
	QString _shown;
	QString _languageName;
	QString _sendText;
	QString _enhanceText;
	QString _enhancingText;
	QRect _bar;
	QRect _textRect;
	Ui::Animations::Simple _appearAnimation;
	Ui::Animations::Simple _rowAnimation;
	Ui::Animations::Simple _heightAnimation;
	Ui::Animations::Simple _glowAnimation;
	Ui::Animations::Simple _rebuildAnimation;
	Extent _from;
	Extent _to;
	Trim _trim;
	std::optional<Trim> _drag;
	float64 _origin = 0.;
	float64 _start = 0.;
	float64 _glow = 0.;
	crl::time _rebuildDuration = 0;
	mtpRequestId _styleRequestId = 0;
	int _trailing = 0;
	int _textHeight = 0;
	const bool _allowAi = true;
	bool _paused = false;
	bool _styling = false;
	bool _originalFixed = false;
	bool _completing = false;
	bool _uncertain = false;
	bool _cut = false;

};

[[nodiscard]] HistoryTranscription ComposeTranscription(
	const VoiceLiveText::Dictation &dictation,
	not_null<const Speech::Recognizer*> recognizer);

} // namespace HistoryView::Controls

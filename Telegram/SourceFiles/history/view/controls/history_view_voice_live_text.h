/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/unique_qptr.h"
#include "speech/speech_recognizer.h"
#include "ui/layers/box_content.h"
#include "ui/text/text.h"
#include "ui/rp_widget.h"

class History;

namespace style {
struct RecordBar;
} // namespace style

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
class DraftKey;
struct AiComposeTone;
} // namespace Data

namespace Ui {
class IconButton;
class InputField;
class PopupMenu;
class RoundButton;
} // namespace Ui

namespace HistoryView::Controls {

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

class VoiceLiveText final : public Ui::RpWidget {
public:
	struct Trim {
		float64 from = 0.;
		float64 till = std::numeric_limits<float64>::infinity();
	};

	VoiceLiveText(
		not_null<Ui::RpWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		const style::RecordBar &st,
		not_null<Speech::Recognizer*> recognizer,
		Fn<void()> settings,
		Fn<void(QString)> send);
	~VoiceLiveText();

	void place(QRect bar, int trailing);
	void pause();
	void resume(float64 shift);
	void setTrim(Trim trim, bool dragging);
	[[nodiscard]] bool handlesKeys() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	struct Composed {
		TextWithEntities marked;
		QString text;
	};

	[[nodiscard]] Composed composed() const;
	void refresh();
	void refresh(Composed value);
	void layout();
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

	const std::shared_ptr<ChatHelpers::Show> _show;
	const style::RecordBar &_st;
	const not_null<Speech::Recognizer*> _recognizer;
	const Fn<void(QString)> _submit;
	const not_null<Ui::IconButton*> _settings;
	const not_null<Ui::RoundButton*> _language;
	const not_null<Ui::RoundButton*> _send;
	const not_null<Ui::IconButton*> _fieldSend;
	const not_null<Ui::RoundButton*> _enhance;
	const not_null<Ui::RoundButton*> _styles;
	const not_null<Ui::IconButton*> _reset;
	const not_null<Ui::RpWidget*> _loading;
	base::unique_qptr<Ui::PopupMenu> _menu;
	base::unique_qptr<Ui::InputField> _field;
	Ui::BoxPointer _box;
	base::Timer _styleTimer;
	Ui::Text::String _text{ 1 };
	std::vector<Speech::Recognizer::Unit> _kept;
	std::optional<QString> _head;
	std::optional<QString> _fixed;
	std::optional<QString> _original;
	TextWithEntities _marked;
	QString _shown;
	QString _languageName;
	QString _sendText;
	QString _enhanceText;
	QString _enhancingText;
	QRect _bar;
	QRect _textRect;
	Trim _trim;
	std::optional<Trim> _drag;
	float64 _start = 0.;
	mtpRequestId _styleRequestId = 0;
	int _trailing = 0;
	int _textHeight = 0;
	bool _paused = false;
	bool _styling = false;
	bool _originalFixed = false;

};

} // namespace HistoryView::Controls

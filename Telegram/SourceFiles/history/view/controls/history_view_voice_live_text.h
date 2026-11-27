/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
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
} // namespace Data

namespace Speech {
class Recognizer;
} // namespace Speech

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
	VoiceLiveText(
		not_null<Ui::RpWidget*> parent,
		const style::RecordBar &st,
		not_null<Speech::Recognizer*> recognizer,
		Fn<void()> settings,
		Fn<void(QString)> send);

	void place(QRect bar, int trailing);
	[[nodiscard]] bool handlesKeys() const;

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	void refresh();
	void layout();
	void setRowText(int available);
	void showMenu();

	const style::RecordBar &_st;
	const not_null<Speech::Recognizer*> _recognizer;
	const not_null<Ui::IconButton*> _settings;
	const not_null<Ui::RoundButton*> _language;
	const not_null<Ui::RoundButton*> _send;
	base::unique_qptr<Ui::PopupMenu> _menu;
	Ui::Text::String _text{ 1 };
	QString _shown;
	QString _languageName;
	QString _sendText;
	QRect _bar;
	int _trailing = 0;
	int _textHeight = 0;

};

} // namespace HistoryView::Controls

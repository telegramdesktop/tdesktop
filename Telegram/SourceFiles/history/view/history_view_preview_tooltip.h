/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "history/view/history_view_settings_preview_shadow.h"
#include "ui/widgets/tooltip.h"

namespace Ui {
class ElasticScroll;
} // namespace Ui

namespace HistoryView {

class PreviewTooltip final : public Ui::ImportantTooltip {
public:
	PreviewTooltip(
		not_null<Ui::ElasticScroll*> scroll,
		not_null<Ui::RpWidget*> content,
		Fn<void()> closing);
	[[nodiscard]] static const style::ImportantTooltip &Style();
	[[nodiscard]] bool setAnchor(QRect anchor);
	void setShownAnimated(bool shown);

private:
	bool eventFilter(QObject *watched, QEvent *event) override;

	void paintEvent(QPaintEvent *event) override;
	[[nodiscard]] SettingsPreviewShadow::Frame bubbleFrame() const;

	const not_null<Ui::RpWidget*> _content;
	Ui::Animations::Simple _growth;
	QPixmap _frame;
	QRect _anchor;
	bool _shown = false;
	Fn<void()> _closing;
	base::unique_qptr<SettingsPreviewShadow> _shadow;

};

} // namespace HistoryView

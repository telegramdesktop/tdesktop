/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/layers/box_content.h"
#include "ui/widgets/scroll_area.h"

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class Controller;
class SessionController;
} // namespace Window

struct TranslationControls {
	QPointer<Ui::RpWidget> showButton;
	QPointer<Ui::RpWidget> translateChats;
	QPointer<Ui::RpWidget> skipLanguages;
	QPointer<Ui::RpWidget> platform;

	void checkHighlight(not_null<Window::Controller*> window) const;
};

TranslationControls SetupTranslationControls(
	not_null<Ui::VerticalLayout*> container,
	not_null<Window::SessionController*> controller,
	std::shared_ptr<Ui::Show> show);

class LanguageList final : public Ui::RpWidget {
public:
	explicit LanguageList(QWidget *parent);

	[[nodiscard]] static int RowHeight();
	[[nodiscard]] Ui::ScrollToRequest navigate(int key, int pageHeight);
	void filter(const QString &query);
	void activateBySubmit();
	[[nodiscard]] rpl::producer<Ui::ScrollToRequest> mustScrollTo() const;

private:
	Fn<Ui::ScrollToRequest(int rows)> _jump;
	Fn<void(const QString &query)> _filter;
	Fn<void()> _activateBySubmit;
	rpl::event_stream<Ui::ScrollToRequest> _mustScrollTo;

};

class LanguageBox : public Ui::BoxContent {
public:
	LanguageBox(
		QWidget*,
		Window::SessionController *controller,
		const QString &highlightId = QString());

	void setInnerFocus() override;

	static void Show(
		Window::SessionController *controller,
		const QString &highlightId = QString());

protected:
	void prepare() override;
	void showFinished() override;

	void keyPressEvent(QKeyEvent *e) override;

private:
	Window::SessionController *_controller = nullptr;
	QString _highlightId;
	TranslationControls _controls;
	QPointer<LanguageList> _list;
	Fn<void()> _setInnerFocus;

};

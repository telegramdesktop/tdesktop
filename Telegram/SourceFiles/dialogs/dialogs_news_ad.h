/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "data/components/sponsored_messages.h"
#include "dialogs/ui/dialogs_news_row.h"
#include "ui/widgets/buttons.h"

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class DynamicImage;
class EmptyUserpic;
class PopupMenu;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs {

class NewsAd final : public Ui::RippleButton {
public:
	NewsAd(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Data::SponsoredMessage ad);
	~NewsAd();

	void setController(Window::SessionController *controller);
	void setExpanded(bool expanded);
	[[nodiscard]] bool expanded() const;
	void setSeparator(bool separator);
	void markViewed();
	void unloadHeavyPart();
	[[nodiscard]] rpl::producer<> removeRequests() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	QPoint prepareRippleStartPosition() const override;

private:
	void prepareText();
	void updateHeader(int outerWidth);
	void subscribeToImages(Fn<void()> callback);
	void validateLoading(bool loading);
	void openLink();
	void showMenu();

	const not_null<Main::Session*> _session;
	Window::SessionController *_controller = nullptr; // Null while News is closed.
	const Data::SponsoredMessage _ad;
	const not_null<Ui::RoundButton*> _pill;
	base::unique_qptr<Ui::PopupMenu> _menu;
	std::shared_ptr<Ui::DynamicImage> _userpic;
	std::unique_ptr<Ui::EmptyUserpic> _emptyUserpic;
	std::shared_ptr<Ui::DynamicImage> _media;
	Ui::NewsPreviewMedia _preview;
	std::shared_ptr<Data::PhotoMedia> _photoMedia;
	std::shared_ptr<Data::DocumentMedia> _documentMedia;
	Ui::Text::String _name;
	Ui::Text::String _text;
	QImage _lineCache;
	rpl::event_stream<> _removeRequests;
	rpl::lifetime _loading;
	Ui::NewsRowMetrics _metrics;
	Ui::NewsShortLayout _layout;
	Ui::NewsExpandedLayout _expandedLayout;
	Ui::NewsLabelHeader _header;
	int _layoutWidth = 0;
	Ui::NewsTextDirection _direction;
	bool _expanded = false;
	bool _separator = false;
	bool _viewed = false;
	bool _heavy = false;

};

} // namespace Dialogs

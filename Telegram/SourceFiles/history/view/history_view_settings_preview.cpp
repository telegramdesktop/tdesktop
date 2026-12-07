/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/invoke_queued.h"
#include "base/unique_qptr.h"
#include "history/view/history_view_link_preview.h"
#include "history/view/history_view_preview_tooltip.h"
#include "lang/lang_keys.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/tooltip.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_history_view_settings_preview.h"
#include "styles/style_layers.h"

namespace HistoryView {
namespace {

class SettingsPreviewContent final : public Ui::RpWidget {
public:
	SettingsPreviewContent(
		not_null<QWidget*> parent,
		Fn<void()> openFull);
	~SettingsPreviewContent();

	[[nodiscard]] bool prepare(
		not_null<Window::SessionController*> controller,
		Settings::Type section,
		const QString &controlId,
		int maxWidth);
	[[nodiscard]] bool attach(
		not_null<PreviewTooltip*> tooltip,
		QRect anchor);

private:
	bool eventFilter(QObject *watched, QEvent *event) override;
	[[nodiscard]] bool relayout();
	void dismiss();

	const not_null<Ui::IconButton*> _close;
	const not_null<Ui::IconButton*> _open;
	const not_null<Ui::FlatLabel*> _title;
	const not_null<Ui::RpWidget*> _clip;
	const not_null<Ui::VerticalLayout*> _content;
	SingleQueuedInvokation _relayout;
	QPointer<QWidget> _row;
	QPointer<PreviewTooltip> _tooltip;
	QRect _anchor;
	int _width = 0;

};

SettingsPreviewContent::SettingsPreviewContent(
	not_null<QWidget*> parent,
	Fn<void()> openFull)
: RpWidget(parent)
, _close(Ui::CreateChild<Ui::IconButton>(
	this,
	st::historySettingsPreviewButton))
, _open(Ui::CreateChild<Ui::IconButton>(
	this,
	st::historySettingsPreviewButton))
, _title(Ui::CreateChild<Ui::FlatLabel>(
	this,
	st::historySettingsPreviewTitle))
, _clip(Ui::CreateChild<Ui::RpWidget>(this))
, _content(Ui::CreateChild<Ui::VerticalLayout>(_clip.get()))
, _relayout([=] {
	if (!relayout() || (_tooltip && !_tooltip->setAnchor(_anchor))) {
		dismiss();
	}
}) {
	_close->setAccessibleName(tr::lng_close(tr::now));
	_close->setClickedCallback([=] { dismiss(); });
	_open->setIconOverride(
		&st::historySettingsPreviewOpen,
		&st::historySettingsPreviewOpenOver);
	_open->setAccessibleName(tr::lng_menu_settings(tr::now));
	Ui::InstallTooltip(_open, [] { return tr::lng_menu_settings(tr::now); });
	Ui::InstallTooltip(_title, [=] {
		return (_title->textMaxWidth() > _title->width())
			? _title->accessibilityName()
			: QString();
	});
	_open->setClickedCallback([=, openFull = std::move(openFull)] {
		dismiss();
		openFull();
	});
}

SettingsPreviewContent::~SettingsPreviewContent() {
	if (_row) {
		disconnect(_row.data(), nullptr, this, nullptr);
	}
}

bool SettingsPreviewContent::prepare(
		not_null<Window::SessionController*> controller,
		Settings::Type section,
		const QString &controlId,
		int maxWidth) {
	_width = std::min(st::historySettingsPreviewMaxWidth, maxWidth);
	if (!section || _width < _open->width() + 2 * _close->width()) {
		return false;
	}
	const auto preview = section->buildPreview(
		_content,
		controller,
		controlId,
		[=](Settings::Type target) {
			dismiss();
			controller->showSettings(target);
		});
	_row = preview.widget;
	if (!_row) {
		return false;
	}
	if (const auto checkbox = dynamic_cast<Ui::Checkbox*>(_row.data())) {
		checkbox->setAllowTextLines();
	}
	_title->setText(preview.title);
	_content->resizeToWidth(_width);
	for (auto widget = _row.data();
			widget != _content.get();
			widget = widget->parentWidget()) {
		const auto siblings = widget->parentWidget()->children();
		for (const auto child : siblings) {
			if (const auto other = qobject_cast<QWidget*>(child);
				other && other != widget) {
				other->hide();
			}
		}
	}
	Ui::SendPendingMoveResizeEvents(this);
	return relayout();
}

bool SettingsPreviewContent::attach(
		not_null<PreviewTooltip*> tooltip,
		QRect anchor) {
	Ui::SendPendingMoveResizeEvents(this);
	if (!relayout()) {
		return false;
	}
	_tooltip = tooltip;
	_anchor = anchor;
	for (auto widget = _row.data();
			widget != _content.get();
			widget = widget->parentWidget()) {
		widget->installEventFilter(this);
	}
	connect(
		_row.data(),
		&QObject::destroyed,
		this,
		[=] {
			if (_tooltip) {
				_tooltip->hide();
				_tooltip->deleteLater();
			}
		});
	return true;
}

bool SettingsPreviewContent::eventFilter(QObject *, QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::Move && _row) {
		const auto position = _row->mapTo(_content.get(), QPoint());
		_content->move(-std::max(position.x(), 0), -position.y());
	}
	if (type == QEvent::Resize
		|| type == QEvent::Move
		|| type == QEvent::Hide
		|| type == QEvent::Show) {
		_relayout.call();
	}
	return false;
}

void SettingsPreviewContent::dismiss() {
	if (_tooltip) {
		_tooltip->setShownAnimated(false);
	}
}

bool SettingsPreviewContent::relayout() {
	if (!_row || !_row->isVisibleTo(_content.get())) {
		return false;
	}
	const auto rowPosition = _row->mapTo(_content.get(), QPoint());
	const auto left = std::max(rowPosition.x(), 0);
	const auto right = std::min(rowPosition.x() + _row->width(), _width);
	const auto height = _row->height();
	if (height <= 0 || right <= left) {
		return false;
	}
	const auto header = _close->height();
	const auto rowTop = header + st::historySettingsPreviewRowTopSkip;
	const auto inset = st::historySettingsPreviewInset;
	const auto gap = st::historySettingsPreviewActionsGap;
	const auto actionsWidth = _close->width() + gap + _open->width();
	const auto iconWidth = _close->st().icon.width();
	const auto titleInset = inset
		+ (_close->width() - iconWidth) / 2
		+ st::historySettingsPreviewTitleOffset;
	const auto titleWidth = _width
		- titleInset
		- inset
		- actionsWidth
		- gap;
	resize(_width, rowTop + height);
	_open->moveToRight(inset + _close->width() + gap, 0);
	_close->moveToRight(inset, 0);
	_title->setVisible(titleWidth > 0);
	if (titleWidth > 0) {
		_title->resizeToWidth(titleWidth);
		_title->moveToLeft(titleInset, (header - _title->height()) / 2);
	}
	_clip->setGeometry(left, rowTop, right - left, height);
	_content->move(-left, -rowPosition.y());
	return true;
}

} // namespace

bool LinkPreview::showSettings(
		not_null<QWidget*> source,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<Window::SessionController*> controller,
		QPoint globalPoint,
		Setting setting) {
	const auto &[section, controlId] = setting;
	const auto local = scroll->mapFromGlobal(globalPoint);
	if (!scroll->rect().contains(local)) {
		return false;
	}
	if (suppressRepeat(setting)) {
		return true;
	}
	const auto &st = PreviewTooltip::Style();
	const auto weak = base::make_weak(controller);
	const auto openFull = [=] {
		if (const auto controller = weak.get()) {
			controller->setHighlightControlId(controlId);
			controller->showSettings(section);
		}
	};
	using Content = SettingsPreviewContent;
	auto content = std::make_unique<Content>(scroll.get(), openFull);
	const auto maxWidth = scroll->width()
		- st.margin.left()
		- st.margin.right()
		- st.padding.left()
		- st.padding.right();
	if (!content->prepare(controller, section, controlId, maxWidth)) {
		return false;
	}
	const auto raw = content.get();
	const auto closing = crl::guard(source, [=, this] { remember(setting); });
	const auto tooltip = Ui::CreateChild<PreviewTooltip>(
		scroll.get(),
		content.release(),
		closing);
	const auto gap = st::historySettingsPreviewAnchorGap;
	const auto anchor = QRect(local - QPoint(0, gap), QSize(1, 2 * gap));
	if (!raw->attach(tooltip, anchor)
		|| !tooltip->setAnchor(anchor)) {
		delete tooltip;
		return false;
	}
	showTooltip(source, tooltip, setting);
	return true;
}

} // namespace HistoryView

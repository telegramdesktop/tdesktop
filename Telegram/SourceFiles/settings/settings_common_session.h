/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"
#include "settings/settings_common.h"
#include "settings/settings_type.h"
#include "ui/rp_widget.h"

namespace Ui {
class ScrollArea;
class VerticalLayout;
} // namespace Ui

namespace Ui::Menu {
struct MenuCallback;
} // namespace Ui::Menu

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

enum class Container {
	Section,
	Layer,
};

class AbstractSection;

struct AbstractSectionFactory {
	[[nodiscard]] virtual object_ptr<AbstractSection> create(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		not_null<Ui::ScrollArea*> scroll,
		rpl::producer<Container> containerValue) const = 0;
	[[nodiscard]] virtual bool hasCustomTopBar() const {
		return false;
	}
	[[nodiscard]] virtual bool samePreviewSection(const Type &other) const {
		return this == other.get();
	}
	[[nodiscard]] virtual PreviewRow buildPreview(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		const QString &controlId,
		Fn<void(Type)> showOther) const;

	virtual ~AbstractSectionFactory() = default;
};

template <typename SectionType>
struct SectionFactory : AbstractSectionFactory {
	object_ptr<AbstractSection> create(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		not_null<Ui::ScrollArea*> scroll,
		rpl::producer<Container> containerValue
	) const final override {
		return object_ptr<SectionType>(parent, controller);
	}

	PreviewRow buildPreview(
			not_null<Ui::VerticalLayout*> container,
			not_null<Window::SessionController*> controller,
			const QString &controlId,
			Fn<void(Type)> showOther) const final override {
		if constexpr (requires {
			SectionType::BuildPreview(container, controller, controlId);
		}) {
			return SectionType::BuildPreview(
				container,
				controller,
				controlId);
		}
		return AbstractSectionFactory::buildPreview(
			container,
			controller,
			controlId,
			std::move(showOther));
	}

	[[nodiscard]] static const std::shared_ptr<SectionFactory> &Instance() {
		static const auto result = std::make_shared<SectionFactory>();
		return result;
	}

};

template <typename SectionType>
class Section : public AbstractSection {
public:
	using AbstractSection::AbstractSection;

	[[nodiscard]] static Type Id() {
		return SectionFactory<SectionType>::Instance();
	}
	[[nodiscard]] Type id() const final override {
		return Id();
	}

};

} // namespace Settings

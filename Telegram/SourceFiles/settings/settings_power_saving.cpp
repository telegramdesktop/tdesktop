/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_power_saving.h"

#include "base/battery_saving.h"
#include "boxes/peers/edit_peer_permissions_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "settings/sections/settings_main.h"
#include "settings/settings_builder.h"
#include "settings/settings_common_session.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/power_saving.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

constexpr auto kForceDisableTooltipDuration = 3 * crl::time(1000);

const auto kPowerPrefix = u"power/"_q;

Ui::RpWidget *SetupPowerSaving(
		not_null<Ui::VerticalLayout*> container,
		std::shared_ptr<Ui::Show> show,
		Ui::GenericBox *box = nullptr,
		PowerSaving::Flags highlightFlags = {}) {
	const auto ignore = Core::App().settings().ignoreBatterySaving();
	const auto batterySaving = Core::App().batterySaving().enabled();

	const auto subtitle = Ui::AddSubsectionTitle(
		container,
		tr::lng_settings_power_subtitle(),
		st::powerSavingSubtitlePadding);

	struct State {
		rpl::variable<QString> forceDisabledMessage;
	};
	const auto state = container->lifetime().make_state<State>();
	state->forceDisabledMessage = (batterySaving.value_or(false) && !ignore)
		? tr::lng_settings_power_turn_off(tr::now)
		: QString();

	auto [checkboxes, getResult, changes, highlightWidget] = CreateEditPowerSaving(
		container,
		PowerSaving::kAll & ~PowerSaving::Current(),
		state->forceDisabledMessage.value(),
		highlightFlags,
		!box);

	const auto controlsRaw = checkboxes.data();
	const auto highlightWidgetRaw = highlightWidget.data();
	container->add(std::move(checkboxes));

	auto automatic = (Ui::SettingsButton*)nullptr;
	if (batterySaving.has_value()) {
		Ui::AddSkip(container);
		Ui::AddDivider(container);
		Ui::AddSkip(container);
		automatic = container->add(object_ptr<Ui::SettingsButton>(
			container,
			tr::lng_settings_power_auto(),
			st::powerSavingButtonNoIcon
		))->toggleOn(rpl::single(!ignore));
		Ui::AddSkip(container);
		Ui::AddDividerText(container, tr::lng_settings_power_auto_about());

		state->forceDisabledMessage = rpl::combine(
			automatic->toggledValue(),
			Core::App().batterySaving().value()
		) | rpl::map([=](bool dontIgnore, bool saving) {
			return (saving && dontIgnore)
				? tr::lng_settings_power_turn_off()
				: rpl::single(QString());
		}) | rpl::flatten_latest();

		const auto disabler = Ui::CreateChild<Ui::AbstractButton>(
			container.get());
		disabler->setClickedCallback([=] {
			show->showToast(
				tr::lng_settings_power_turn_off(tr::now),
				kForceDisableTooltipDuration);
		});
		disabler->paintRequest() | rpl::on_next([=](QRect clip) {
			auto color = st::boxBg->c;
			color.setAlpha(96);
			QPainter(disabler).fillRect(clip, color);
		}, disabler->lifetime());
		rpl::combine(
			subtitle->geometryValue(),
			controlsRaw->geometryValue()
		) | rpl::on_next([=](QRect subtitle, QRect controls) {
			disabler->setGeometry(subtitle.united(controls));
		}, disabler->lifetime());
		disabler->showOn(state->forceDisabledMessage.value(
		) | rpl::map([=](const QString &value) {
			return !value.isEmpty();
		}));
	}

	const auto save = [=, collect = getResult] {
		const auto ignore = automatic
			? !automatic->toggled()
			: Core::App().settings().ignoreBatterySaving();
		const auto batterySaving = Core::App().batterySaving().enabled();
		if (ignore || !batterySaving.value_or(false)) {
			Set(PowerSaving::kAll & ~collect());
		}
		Core::App().settings().setIgnoreBatterySavingValue(ignore);
		Core::App().saveSettingsDelayed();
	};
	if (!box) {
		std::move(changes) | rpl::on_next(save, container->lifetime());
		if (automatic) {
			automatic->toggledChanges(
			) | rpl::on_next(save, container->lifetime());
		}
		return highlightFlags ? highlightWidgetRaw : automatic;
	}

	box->addButton(tr::lng_settings_save(), [=] {
		save();
		box->closeBox();
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

	if (highlightWidgetRaw) {
		box->showFinishes(
		) | rpl::take(1) | rpl::on_next([=] {
			HighlightWidget(highlightWidgetRaw);
		}, box->lifetime());
	}
	return nullptr;
}

class PowerSavingSection final : public Section<PowerSavingSection> {
public:
	PowerSavingSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

};

PowerSavingSection::PowerSavingSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	Ui::AddSkip(content);
	const auto id = controller->highlightControlId();
	const auto flags = id.startsWith(kPowerPrefix)
		? PowerSaving::Flags::from_raw(id.mid(kPowerPrefix.size()).toUInt())
		: PowerSaving::Flags();
	const auto target = SetupPowerSaving(
		content,
		controller->window().uiShow(),
		nullptr,
		flags);
	if (target && (flags || id == u"power/auto"_q)) {
		showFinishes() | rpl::take(1) | rpl::on_next([=] {
			controller->checkHighlightControl(id, target);
		}, lifetime());
	}
	Ui::ResizeFitChild(this, content);
}

rpl::producer<QString> PowerSavingSection::title() {
	return tr::lng_settings_power_menu();
}

void IndexControls(Builder::SectionBuilder &builder) {
	auto descriptor = PowerSavingLabels();
	const auto add = [&](PowerSaving::Flags flags, const QString &text) {
		builder.addControl({
			.id = kPowerPrefix + QString::number(flags.value()),
			.title = rpl::single(text),
		});
	};
	for (auto &group : descriptor.labels) {
		auto title = QString();
		auto flags = PowerSaving::Flags();
		if (group.nestingLabel) {
			const auto label = rpl::variable<QString>(
				std::move(*group.nestingLabel));
			title = label.current();
		}
		for (const auto &entry : group.nested) {
			flags |= entry.flags;
			const auto text = title.isEmpty()
				? entry.label
				: title + u" > "_q + entry.label;
			add(entry.flags, text);
		}
		if (!title.isEmpty()) {
			add(flags, title);
		}
	}
	if (Core::App().batterySaving().enabled().has_value()) {
		builder.addControl({
			.id = u"power/auto"_q,
			.title = tr::lng_settings_power_auto(),
		});
	}
}

const auto kMeta = Builder::BuildHelper(
	{
		.id = PowerSavingSection::Id(),
		.parentId = MainId(),
		.title = &tr::lng_settings_power_menu,
		.icon = &st::menuIconPowerUsage,
		.indexTitle = false,
	},
	IndexControls);

} // namespace

Type PowerSavingId() {
	return PowerSavingSection::Id();
}

void PowerSavingBox(
		not_null<Ui::GenericBox*> box,
		PowerSaving::Flags highlightFlags) {
	box->setStyle(st::layerBox);
	box->setTitle(tr::lng_settings_power_title());
	box->setWidth(st::boxWideWidth);

	// Force top shadow visibility.
	box->setPinnedToTopContent(
		object_ptr<Ui::FixedHeightWidget>(box, st::lineWidth));

	SetupPowerSaving(
		box->verticalLayout(),
		box->uiShow(),
		box,
		highlightFlags);
}

EditFlagsDescriptor<PowerSaving::Flags> PowerSavingLabels() {
	using namespace PowerSaving;
	using Label = EditFlagsLabel<Flags>;

	auto stickers = std::vector<Label>{
		{
			kStickersPanel,
			tr::lng_settings_power_stickers_panel(tr::now),
			&st::menuIconStickers,
		},
		{ kStickersChat, tr::lng_settings_power_stickers_chat(tr::now) },
	};
	auto emoji = std::vector<Label>{
		{
			kEmojiPanel,
			tr::lng_settings_power_emoji_panel(tr::now),
			&st::menuIconEmoji,
		},
		{ kEmojiReactions, tr::lng_settings_power_emoji_reactions(tr::now) },
		{ kEmojiChat, tr::lng_settings_power_emoji_chat(tr::now) },
		{ kEmojiStatus, tr::lng_settings_power_emoji_status(tr::now) },
	};
	auto chat = std::vector<Label>{
		{
			kChatBackground,
			tr::lng_settings_power_chat_background(tr::now),
			&st::menuIconChatBubble,
		},
		{ kChatSpoiler, tr::lng_settings_power_chat_spoiler(tr::now) },
		{ kChatEffects, tr::lng_settings_power_chat_effects(tr::now) },
		{ kChatUserpics, tr::lng_settings_power_chat_userpics(tr::now) },
	};
	auto calls = std::vector<Label>{
		{
			kCalls,
			tr::lng_settings_power_calls(tr::now),
			&st::menuIconPhone,
		},
	};
	auto animations = std::vector<Label>{
		{
			kAnimations,
			tr::lng_settings_power_ui(tr::now),
			&st::menuIconStartStream,
		},
	};
	return { .labels = {
		{ tr::lng_settings_power_stickers(), std::move(stickers) },
		{ tr::lng_settings_power_emoji(), std::move(emoji) },
		{ tr::lng_settings_power_chat(), std::move(chat) },
		{ std::nullopt, std::move(calls) },
		{ std::nullopt, std::move(animations) },
	},
		.st = &st::powerSavingButton,
		.roundNestedCheckboxes = true,
	};
}

} // namespace Settings

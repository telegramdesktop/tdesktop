/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_stickers.h"

#include "apiwrap.h"
#include "boxes/sticker_pack_creator_box.h"
#include "chat_helpers/emoji_sets_manager.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/stickers/data_stickers.h"
#include "data/stickers/data_stickers_settings.h"
#include "data/data_chat_participant_status.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "info/profile/tabs/info_profile_tabs_strip.h"
#include "info/info_wrap_widget.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_chat.h"
#include "settings/sections/settings_sticker_pack_selection.h"
#include "settings/sections/settings_sticker_packs.h"
#include "settings/settings_builder.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_media_player.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

using namespace Builder;
using Data::StickersType;

constexpr auto kUnknownArchiveCount = -1;

extern const BuildHelper kStickers;
extern const BuildHelper kEmoji;
extern const BuildHelper kTrending;
extern const BuildHelper kTrendingEmoji;
extern const BuildHelper kCreated;
extern const BuildHelper kArchived;
extern const BuildHelper kArchivedEmoji;

void FillStickers(SectionBuilder &builder, StickerPackSelection *selection);
void FillEmoji(SectionBuilder &builder, StickerPackSelection *selection);

template <const tr::phrase<> &Title, const BuildHelper &Meta>
class StickerPage final : public Section<StickerPage<Title, Meta>> {
public:
	StickerPage(QWidget *parent, not_null<Window::SessionController*> window);

	[[nodiscard]] rpl::producer<QString> title() override;
	[[nodiscard]] auto selectedListValue()
		-> rpl::producer<Info::SelectedItems> override;
	void selectionAction(Info::SelectionAction action) override;

	void sectionSaveState(std::any &state) override {
		state = _tab.current();
	}
	void sectionRestoreState(const std::any &state) override {
		if (const auto id = std::any_cast<QString>(&state)) {
			_tab = *id;
		}
	}

private:
	rpl::variable<QString> _tab;
	rpl::variable<StickerPackSelection*> _selection = nullptr;

};

template <const tr::phrase<> &Title, const BuildHelper &Meta>
StickerPage<Title, Meta>::StickerPage(
	QWidget *parent,
	not_null<Window::SessionController*> window)
: Section<StickerPage<Title, Meta>>(parent, window) {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	if constexpr (&Meta == &kStickers || &Meta == &kEmoji) {
		Ui::AddSkip(content, st::settingsStickerTabsTopSkip);
		const auto tabs = content->add(
			object_ptr<Info::Profile::TabsStrip>(
				content,
				st::infoProfileTabsStrip),
			st::boxRowPadding,
			style::al_top);
		const auto stickersId = u"stickers"_q;
		const auto emojiId = u"emoji"_q;
		tabs->setTabs({
			{ stickersId, { tr::lng_switch_stickers(tr::now) } },
			{ emojiId, { tr::lng_switch_emoji(tr::now) } },
		});
		const auto addTab = [&](StickersType type, auto fill) {
			const auto wrap = content->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					content,
					object_ptr<Ui::VerticalLayout>(content)));
			auto &lifetime = wrap->lifetime();
			using Selection = StickerPackSelection;
			const auto selection = lifetime.template make_state<Selection>(
				this,
				window,
				type);
			const auto build = [=](SectionBuilder &builder) {
				fill(builder, selection);
			};
			this->build(wrap->entity(), BuildHelper::Build(build));
			return std::pair(wrap, selection);
		};
		const auto stickers = addTab(StickersType::Stickers, FillStickers);
		const auto emoji = addTab(StickersType::Emoji, FillEmoji);
		_tab = (&Meta == &kEmoji) ? emojiId : stickersId;
		_tab.value() | rpl::on_next([=](const QString &id) {
			const auto showEmoji = (id == emojiId);
			tabs->setActiveTab(id);
			stickers.first->toggle(!showEmoji, anim::type::instant);
			emoji.first->toggle(showEmoji, anim::type::instant);
			_selection = showEmoji ? emoji.second : stickers.second;
		}, tabs->lifetime());
		tabs->activated() | rpl::on_next([=](const QString &id) {
			_tab = id;
		}, tabs->lifetime());
	} else {
		this->build(content, Meta.build);
	}
	Ui::ResizeFitChild(this, content);
}

template <const tr::phrase<> &Title, const BuildHelper &Meta>
rpl::producer<QString> StickerPage<Title, Meta>::title() {
	return Title();
}

template <const tr::phrase<> &Title, const BuildHelper &Meta>
auto StickerPage<Title, Meta>::selectedListValue()
-> rpl::producer<Info::SelectedItems> {
	if (!_selection.current()) {
		return nullptr;
	}
	return _selection.value() | rpl::map([](StickerPackSelection *selection) {
		return selection->selectedItemsValue();
	}) | rpl::flatten_latest();
}

template <const tr::phrase<> &Title, const BuildHelper &Meta>
void StickerPage<Title, Meta>::selectionAction(Info::SelectionAction action) {
	if (const auto selection = _selection.current()) {
		selection->selectionAction(action);
	}
}

using Stickers = StickerPage<tr::lng_settings_stickers_emoji, kStickers>;
using Emoji = StickerPage<tr::lng_settings_stickers_emoji, kEmoji>;
using Trending = StickerPage<tr::lng_stickers_featured_tab, kTrending>;
using TrendingEmoji = StickerPage<
	tr::lng_stickers_featured_tab,
	kTrendingEmoji>;
using Created = StickerPage<tr::lng_settings_stickers_created, kCreated>;
using Archived = StickerPage<tr::lng_stickers_archived_tab, kArchived>;
using ArchivedEmoji = StickerPage<
	tr::lng_stickers_archived_tab,
	kArchivedEmoji>;

void AddPacks(
		SectionBuilder &builder,
		StickersType type,
		StickerPacksList list) {
	if (const auto container = builder.container()) {
		AddStickerPacks(container, builder.controller(), type, list);
	}
}

void AddInlinePacks(
		SectionBuilder &builder,
		StickersType type,
		StickerPacksList list,
		SectionBuilder::SubsectionTitleArgs title,
		StickerPackSelection *selection = nullptr) {
	auto hasPacks = rpl::producer<bool>();
	builder.scope(
		[&] {
			builder.addSkip();
			builder.addSubsectionTitle(std::move(title));
			if (const auto container = builder.container()) {
				hasPacks = AddStickerPacks(
					container,
					builder.controller(),
					type,
					list,
					selection);
			}
			builder.addSkip();
		},
		nullptr,
		[&](SectionBuilder::ToggledScopePtr wrap) {
			wrap->toggleOn(std::move(hasPacks));
			wrap->finishAnimating();
		});
}

QString FormatPackCount(int count) {
	return (count > 0) ? Lang::FormatCountDecimal(count) : QString();
}

void AddPackLink(
		SectionBuilder &builder,
		SectionBuilder::SectionArgs &&args,
		rpl::producer<int> count,
		std::optional<bool> initialArchiveShown = std::nullopt) {
	const auto target = args.targetSection;
	const auto showOther = builder.showOther();
	auto shown = rpl::producer<bool>();
	if (initialArchiveShown) {
		auto afterSlide = builder.showFinishes(
		) | rpl::take(1) | rpl::map_to(true);
		shown = rpl::combine(
			rpl::single(false) | rpl::then(std::move(afterSlide)),
			rpl::duplicate(count),
			[=](bool ready, int count) {
				return (ready && count != kUnknownArchiveCount)
					? (count > 0)
					: *initialArchiveShown;
			}
		) | rpl::distinct_until_changed();
	}
	builder.addButton({
		.title = std::move(args.title),
		.icon = std::move(args.icon),
		.label = std::move(count) | rpl::map(FormatPackCount),
		.onClick = [=] { showOther(target); },
		.shown = std::move(shown),
	});
}

rpl::producer<int> ArchiveCount(
		SectionBuilder &builder,
		StickersType type,
		int initialCount) {
	const auto container = builder.container();
	if (!container) {
		return rpl::single(kUnknownArchiveCount);
	}
	const auto session = builder.session();
	struct State {
		State(not_null<Main::Session*> session, int initialCount)
		: api(&session->mtp())
		, count(initialCount) {
		}

		MTP::Sender api;
		mtpRequestId requestId = 0;
		rpl::variable<int> count;
	};
	const auto state = container->lifetime().make_state<State>(
		session,
		initialCount);
	const auto stickers = &session->data().stickers();
	const auto emoji = (type == StickersType::Emoji);
	rpl::single() | rpl::then(
		stickers->updated(type)
	) | rpl::map([=] {
		return emoji ? stickers->emojiSetsOrder() : stickers->setsOrder();
	}) | rpl::distinct_until_changed(
	) | rpl::on_next([=] {
		using Flag = MTPmessages_GetArchivedStickers::Flag;
		state->api.request(state->requestId).cancel();
		state->requestId = state->api.request(
			MTPmessages_GetArchivedStickers(
				MTP_flags(emoji ? Flag::f_emojis : Flag(0)),
				MTP_long(0),
				MTP_int(0)
			)).done([=](const MTPmessages_ArchivedStickers &result) {
			const auto count = result.data().vcount().v;
			stickers->setArchivedCount(type, count);
			state->count = count;
		}).send();
	}, container->lifetime());
	return state->count.value();
}

void AddArchiveLink(
		SectionBuilder &builder,
		SectionBuilder::SectionArgs &&args,
		StickersType type) {
	const auto &stickers = builder.session()->data().stickers();
	const auto count = stickers.archivedCount(type);
	const auto knownPacks = count
		? (*count > 0)
		: ranges::any_of(stickers.sets(), [=](const auto &entry) {
			const auto &set = *entry.second;
			return (set.type() == type)
				&& (set.flags & Data::StickersSetFlag::Archived);
		});
	AddPackLink(
		builder,
		std::move(args),
		ArchiveCount(builder, type, count.value_or(kUnknownArchiveCount)),
		knownPacks);
}

void AddPackCreator(SectionBuilder &builder, StickersType type) {
	const auto controller = builder.controller();
	const auto emoji = (type == StickersType::Emoji);
	builder.addButton({
		.id = emoji ? u"emoji/create-pack"_q : u"stickers/create-pack"_q,
		.title = emoji
			? tr::lng_sticker_pack_create_emoji()
			: tr::lng_sticker_pack_create(),
		.st = emoji ? &st::settingsButton : &st::settingsStickerPackCreate,
		.icon = { emoji
			? &st::menuIconStickerCreate
			: &st::menuIconStickerCreateActive },
		.onClick = [=] {
			ShowStickerPackCreator(controller->uiShow(), type);
		},
		.keywords = { u"create"_q, u"stickers"_q, u"emoji"_q },
	});
}

using Suggestions = Data::StickerSuggestions;

const tr::phrase<> &SuggestionsTitle(Suggestions mode) {
	switch (mode) {
	case Suggestions::All: return tr::lng_settings_sticker_suggestions_all;
	case Suggestions::MySets: return tr::lng_settings_sticker_suggestions_my;
	case Suggestions::None: return tr::lng_settings_sticker_suggestions_none;
	}
	Unexpected("Invalid sticker suggestions mode.");
}

void ChooseSuggestions(not_null<Ui::SettingsButton*> button) {
	const auto popup = Ui::CreateChild<Ui::PopupMenu>(
		button.get(),
		st::popupMenuWithIcons);
	const auto selected = Data::GetStickerSuggestions();
	for (const auto option : {
			Suggestions::All,
			Suggestions::MySets,
			Suggestions::None }) {
		popup->addAction(
			SuggestionsTitle(option)(tr::now),
			[=] { Data::SetStickerSuggestions(option); },
			(option == selected) ? &st::mediaPlayerMenuCheck : nullptr);
	}
	const auto rtl = style::RightToLeft();
	const auto inset = st::settingsButtonNoIcon.padding.right();
	const auto x = rtl ? inset : (button->width() - inset);
	const auto extend = Ui::BoxShadow::ExtendFor(popup->st().shadow);
	const auto anchor = QPoint(
		x + extend.right() + st::settingsStickerSuggestionsMenuShift,
		button->height());
	using Origin = Ui::PanelAnimation::Origin;
	popup->setForcedOrigin(rtl ? Origin::TopLeft : Origin::TopRight);
	const auto position = Ui::PopupMenu::ConstrainToParentScreen(
		popup,
		button->mapToGlobal(anchor));
	popup->popup(position);
}

Ui::SettingsButton *AddToggle(
		SectionBuilder &builder,
		SectionBuilder::ButtonArgs &&args,
		Fn<void(bool)> save) {
	args.st = &st::settingsButtonNoIcon;
	const auto button = builder.addButton(std::move(args));
	if (button) {
		button->toggledValue(
		) | rpl::skip(1) | rpl::on_next(std::move(save), button->lifetime());
	}
	return button;
}

void FillStickers(
		SectionBuilder &builder,
		StickerPackSelection *selection) {
	const auto controller = builder.controller();
	const auto session = builder.session();
	const auto stickers = &session->data().stickers();
	const auto type = StickersType::Stickers;
	if (controller) {
		session->api().updateCustomEmoji();
	}
	builder.addSkip();
	AddPackLink(
		builder,
		{
			.title = tr::lng_stickers_featured_tab(),
			.targetSection = Trending::Id(),
			.icon = { &st::settingsStickersTrending },
		},
		rpl::single() | rpl::then(stickers->updated(type)) | rpl::map([=] {
			return int(stickers->featuredSetsOrder().size());
		}));
	AddArchiveLink(
		builder,
		{
			.title = tr::lng_stickers_archived_tab(),
			.targetSection = Archived::Id(),
			.icon = { &st::settingsStickersArchived },
		},
		type);
	builder.addButton({
		.id = u"stickers/created"_q,
		.title = tr::lng_settings_stickers_created(),
		.icon = { &st::menuIconStickers },
		.onClick = [show = builder.showOther()] { show(Created::Id()); },
	});
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();
	builder.addSubsectionTitle(tr::lng_menu_settings());
	const auto suggestions = builder.addButton({
		.id = u"chat/suggest-by-emoji"_q,
		.title = tr::lng_settings_sticker_suggestions(),
		.st = &st::settingsButtonNoIcon,
		.label = Data::StickerSuggestionsValue(
		) | rpl::map([](Suggestions mode) {
			return SuggestionsTitle(mode)();
		}) | rpl::flatten_latest(),
		.keywords = { u"suggest"_q, u"stickers"_q, u"emoji"_q },
	});
	if (suggestions) {
		suggestions->setIsMenuButton(true);
		suggestions->addClickHandler([=] { ChooseSuggestions(suggestions); });
	}
	AddToggle(
		builder,
		{
			.id = u"chat/loop-stickers"_q,
			.title = tr::lng_settings_loop_stickers(),
			.toggled = rpl::single(
				Core::App().settings().loopAnimatedStickers()),
			.keywords = { u"loop"_q, u"stickers"_q, u"animated"_q },
		},
		[](bool value) {
			Core::App().settings().setLoopAnimatedStickers(value);
			Core::App().saveSettingsDelayed();
		});
	AddToggle(
		builder,
		{
			.id = u"stickers/dynamic-order"_q,
			.title = tr::lng_settings_dynamic_pack_order(),
			.toggled = Data::DynamicPackOrderValue(),
			.keywords = { u"automatic"_q, u"reorder"_q },
		},
		Data::SetDynamicPackOrder);
	builder.addSkip();
	builder.addDividerText(tr::lng_settings_dynamic_pack_order_about());
	AddInlinePacks(
		builder,
		type,
		StickerPacksList::Installed,
		{
			.id = u"chat/my-stickers"_q,
			.title = tr::lng_settings_stickers_installed(),
			.keywords = { u"stickers"_q, u"manage"_q, u"installed"_q },
		},
		selection);
}

void FillEmoji(
		SectionBuilder &builder,
		StickerPackSelection *selection) {
	const auto controller = builder.controller();
	const auto session = builder.session();
	const auto type = StickersType::Emoji;
	builder.addSkip();
	const auto stickers = &session->data().stickers();
	AddPackLink(
		builder,
		{
			.title = tr::lng_stickers_featured_tab(),
			.targetSection = TrendingEmoji::Id(),
			.icon = { &st::settingsStickersTrending },
		},
		rpl::single() | rpl::then(stickers->updated(type)) | rpl::map([=] {
			return int(stickers->featuredEmojiSetsOrder().size());
		}));
	AddArchiveLink(
		builder,
		{
			.title = tr::lng_stickers_archived_tab(),
			.targetSection = ArchivedEmoji::Id(),
			.icon = { &st::settingsStickersArchived },
		},
		type);
	builder.addButton({
		.id = u"chat/emoji-sets"_q,
		.title = tr::lng_emoji_manage_sets(),
		.icon = { &st::settingsStickersEmoji },
		.onClick = [=] {
			controller->show(Box<Ui::Emoji::ManageSetsBox>(session));
		},
		.keywords = { u"emoji"_q, u"sets"_q, u"artwork"_q },
	});
	AddPackCreator(builder, type);
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();
	builder.addSubsectionTitle(tr::lng_menu_settings());
	AddChatEmojiSettings(builder);
	builder.addSkip();
	builder.addDivider();
	AddInlinePacks(
		builder,
		type,
		StickerPacksList::Installed,
		{
			.id = u"emoji/installed"_q,
			.title = tr::lng_settings_emoji_installed(),
			.keywords = { u"custom"_q, u"packs"_q, u"installed"_q },
		},
		selection);
}

const BuildHelper kStickers({
	.id = Stickers::Id(),
	.parentId = ChatId(),
	.title = &tr::lng_settings_stickers_emoji,
	.icon = &st::menuIconStickers,
}, [](SectionBuilder &builder) { FillStickers(builder, nullptr); });

const BuildHelper kEmoji({
	.id = Emoji::Id(),
	.parentId = Stickers::Id(),
	.title = &tr::lng_settings_emoji_packs,
	.icon = &st::settingsStickersEmoji,
}, [](SectionBuilder &builder) { FillEmoji(builder, nullptr); });

const BuildHelper kTrending({
	.id = Trending::Id(),
	.parentId = Stickers::Id(),
	.title = &tr::lng_stickers_featured_tab,
	.icon = &st::settingsStickersTrending,
}, [](SectionBuilder &builder) {
	AddPacks(builder, StickersType::Stickers, StickerPacksList::Featured);
});

const BuildHelper kTrendingEmoji({
	.id = TrendingEmoji::Id(),
	.parentId = Emoji::Id(),
	.title = &tr::lng_stickers_featured_tab,
	.icon = &st::settingsStickersTrending,
}, [](SectionBuilder &builder) {
	AddPacks(builder, StickersType::Emoji, StickerPacksList::FeaturedEmoji);
});

const BuildHelper kCreated({
	.id = Created::Id(),
	.parentId = Stickers::Id(),
	.title = &tr::lng_settings_stickers_created,
	.icon = &st::menuIconStickers,
}, [](SectionBuilder &builder) {
	builder.addSkip();
	AddPackCreator(builder, StickersType::Stickers);
	AddPacks(builder, StickersType::Stickers, StickerPacksList::Created);

});

const BuildHelper kArchived({
	.id = Archived::Id(),
	.parentId = Stickers::Id(),
	.title = &tr::lng_stickers_archived_tab,
	.icon = &st::settingsStickersArchived,
}, [](SectionBuilder &builder) {
	builder.addSkip();
	AddPacks(builder, StickersType::Stickers, StickerPacksList::Archived);
});

const BuildHelper kArchivedEmoji({
	.id = ArchivedEmoji::Id(),
	.parentId = Emoji::Id(),
	.title = &tr::lng_stickers_archived_tab,
	.icon = &st::settingsStickersArchived,
}, [](SectionBuilder &builder) {
	AddPacks(builder, StickersType::Emoji, StickerPacksList::Archived);
});

} // namespace

void AddChatEmojiSettings(Builder::SectionBuilder &builder) {
	AddToggle(
		builder,
		{
			.id = u"chat/large-emoji"_q,
			.title = tr::lng_settings_large_emoji(),
			.toggled = Core::App().settings().largeEmojiValue(),
			.keywords = { u"large"_q, u"emoji"_q, u"big"_q },
		},
		[](bool value) {
			Core::App().settings().setLargeEmoji(value);
			Core::App().saveSettingsDelayed();
		});
	AddToggle(
		builder,
		{
			.id = u"chat/replace-emoji"_q,
			.title = tr::lng_settings_replace_emojis(),
			.toggled = Core::App().settings().replaceEmojiValue(),
			.keywords = { u"replace"_q, u"emoji"_q, u"convert"_q },
		},
		[](bool value) {
			Core::App().settings().setReplaceEmoji(value);
			Core::App().saveSettingsDelayed();
		});
	const auto suggest = AddToggle(
		builder,
		{
			.id = u"chat/suggest-emoji"_q,
			.title = tr::lng_settings_suggest_emoji(),
			.toggled = rpl::single(Core::App().settings().suggestEmoji()),
			.keywords = { u"suggest"_q, u"emoji"_q, u"autocomplete"_q },
		},
		[](bool value) {
			Core::App().settings().setSuggestEmoji(value);
			Core::App().saveSettingsDelayed();
		});
	AddToggle(
		builder,
		{
			.id = u"chat/suggest-animated-emoji"_q,
			.title = tr::lng_settings_suggest_animated_emoji(),
			.toggled = rpl::single(
				Core::App().settings().suggestAnimatedEmoji()),
			.keywords = {
				u"animated"_q,
				u"emoji"_q,
				u"custom"_q,
				u"premium"_q,
			},
			.shown = rpl::combine(
				Data::AmPremiumValue(builder.session()),
				suggest
					? suggest->toggledValue()
					: rpl::single(Core::App().settings().suggestEmoji()),
				rpl::mappers::_1 && rpl::mappers::_2),
		},
		[](bool value) {
			Core::App().settings().setSuggestAnimatedEmoji(value);
			Core::App().saveSettingsDelayed();
		});
}

Type StickersId() {
	return Stickers::Id();
}

Type EmojiPacksId() {
	return Emoji::Id();
}

Type TrendingStickersId() {
	return Trending::Id();
}

Type ArchivedEmojiPacksId() {
	return ArchivedEmoji::Id();
}

Type ArchivedStickersId() {
	return Archived::Id();
}

} // namespace Settings

#include "PCH.h"

#include "AutoSheatheWeapons.h"

#include <SimpleIni.h>
#include <RE/T/TESCombatEvent.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace AutoSheathe
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        struct Settings
        {
            float timeBeforeAutoSheathe = 15.0f;
            bool  allowTimeSheathe      = true;
            bool  allowDialogueSheathe  = true;
            bool  autoDrawOnCombatEnter = true;
            bool  forceDrawnDuringCombat = true;
            bool  autoSheatheAfterCombat = true;
            float autoSheatheAfterCombatDelay = 3.0f;
        };

        Settings& GetSettings()
        {
            static Settings settings;
            return settings;
        }

        void LoadSettings()
        {
            constexpr auto path = "Data/SKSE/Plugins/AutoSheathe.ini";

            CSimpleIniA ini;
            ini.SetUnicode();
            SI_Error rc = ini.LoadFile(path);
            if (rc < 0) {
                logger::info("No settings file found at {}, using defaults", path);
                return;
            }

            auto& s = GetSettings();
            s.timeBeforeAutoSheathe = static_cast<float>(ini.GetDoubleValue("Settings", "AutoSheatheTime", s.timeBeforeAutoSheathe));
            s.allowTimeSheathe = ini.GetBoolValue("Settings", "AllowTimeSheathe", s.allowTimeSheathe);
            s.allowDialogueSheathe = ini.GetBoolValue("Settings", "AllowDialogueSheathe", s.allowDialogueSheathe);
            s.autoDrawOnCombatEnter = ini.GetBoolValue("Settings", "AutoDrawOnCombatEnter", s.autoDrawOnCombatEnter);
            s.forceDrawnDuringCombat = ini.GetBoolValue("Settings", "ForceDrawnDuringCombat", s.forceDrawnDuringCombat);
            s.autoSheatheAfterCombat = ini.GetBoolValue("Settings", "AutoSheatheAfterCombat", s.autoSheatheAfterCombat);
            s.autoSheatheAfterCombatDelay = static_cast<float>(ini.GetDoubleValue("Settings", "AutoSheatheAfterCombatDelay", s.autoSheatheAfterCombatDelay));

            logger::info("Loaded settings: time={} allowTime={} allowDialogue={} autoDraw={} forceDrawn={} autoSheatheAfterCombat={} delay={}",
                s.timeBeforeAutoSheathe, s.allowTimeSheathe, s.allowDialogueSheathe,
                s.autoDrawOnCombatEnter, s.forceDrawnDuringCombat, s.autoSheatheAfterCombat, s.autoSheatheAfterCombatDelay);
        }

        struct State
        {
            std::atomic<Clock::time_point> lastPlayerWeaponUse{ Clock::now() };
            std::atomic<bool>              inMenu{ false };
            std::atomic<bool>              inAir{ false };
            std::atomic<bool>              running{ true };
            std::atomic<Clock::time_point> combatEndTime{ Clock::now() };
            std::atomic<bool>              awaitingPostCombatSheathe{ false };
        };

        State& GetState()
        {
            static State state;
            return state;
        }

        void MarkWeaponUsed()
        {
            GetState().lastPlayerWeaponUse.store(Clock::now());
        }

        void SheathePlayerWeapon()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) {
                return;
            }

            player->DrawWeaponMagicHands(false);
            if (!player->AsActorState()->IsWeaponDrawn()) {
                MarkWeaponUsed();
            }
        }

        void CheckAutoSheathe()
        {
            auto& settings = GetSettings();
            if (!settings.allowTimeSheathe) {
                return;
            }

            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) {
                return;
            }

            auto& state = GetState();
            if (state.inMenu.load() || state.inAir.load()) {
                return;
            }
            if (!player->AsActorState()->IsWeaponDrawn()) {
                return;
            }
            if (player->IsInCombat()) {
                return;
            }

            auto elapsed = std::chrono::duration<float>(Clock::now() - state.lastPlayerWeaponUse.load()).count();
            if (elapsed >= settings.timeBeforeAutoSheathe) {
                SheathePlayerWeapon();
            }
        }

        void CheckPostCombatSheathe()
        {
            auto& settings = GetSettings();
            if (!settings.autoSheatheAfterCombat) {
                return;
            }

            auto& state = GetState();
            if (!state.awaitingPostCombatSheathe.load()) {
                return;
            }

            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) {
                return;
            }

            if (player->IsInCombat()) {
                state.awaitingPostCombatSheathe.store(false);
                return;
            }
            if (!player->AsActorState()->IsWeaponDrawn()) {
                state.awaitingPostCombatSheathe.store(false);
                return;
            }
            if (state.inMenu.load() || state.inAir.load()) {
                return;
            }

            auto elapsed = std::chrono::duration<float>(Clock::now() - state.combatEndTime.load()).count();
            if (elapsed >= settings.autoSheatheAfterCombatDelay) {
                SheathePlayerWeapon();
                state.awaitingPostCombatSheathe.store(false);
            }
        }

        class ActionSink : public RE::BSTEventSink<SKSE::ActionEvent>
        {
        public:
            static ActionSink* GetSingleton()
            {
                static ActionSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(const SKSE::ActionEvent* a_event,
                RE::BSTEventSource<SKSE::ActionEvent>*) override
            {
                if (!a_event || !a_event->actor || !a_event->actor->IsPlayerRef()) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                if (a_event->type.get() == SKSE::ActionEvent::Type::kBeginDraw) {
                    MarkWeaponUsed();
                } else if (a_event->type.get() == SKSE::ActionEvent::Type::kBeginSheathe ||
                           a_event->type.get() == SKSE::ActionEvent::Type::kEndSheathe) {
                    if (GetSettings().forceDrawnDuringCombat) {
                        auto* player = RE::PlayerCharacter::GetSingleton();
                        if (player && player->IsInCombat()) {
                            player->DrawWeaponMagicHands(true);
                        }
                    }
                }

                return RE::BSEventNotifyControl::kContinue;
            }
        };

        class InputSink : public RE::BSTEventSink<RE::InputEvent*>
        {
        public:
            static InputSink* GetSingleton()
            {
                static InputSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_events,
                RE::BSTEventSource<RE::InputEvent*>*) override
            {
                if (!a_events) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                for (auto* event = *a_events; event; event = event->next) {
                    if (event->GetEventType() != RE::INPUT_EVENT_TYPE::kButton) {
                        continue;
                    }
                    auto* button = event->AsButtonEvent();
                    if (!button || !button->IsPressed()) {
                        continue;
                    }
                    const auto& userEvent = button->QUserEvent();
                    if (userEvent == "Left Attack/Block" || userEvent == "Right Attack/Block") {
                        MarkWeaponUsed();
                    }
                }

                return RE::BSEventNotifyControl::kContinue;
            }
        };

        class MenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
        {
        public:
            static MenuSink* GetSingleton()
            {
                static MenuSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event,
                RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
            {
                if (!a_event) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto& state = GetState();
                state.inMenu.store(a_event->opening);

                if (a_event->opening) {
                    if (a_event->menuName == "Dialogue Menu" && GetSettings().allowDialogueSheathe) {
                        auto* player = RE::PlayerCharacter::GetSingleton();
                        if (player && player->AsActorState()->IsWeaponDrawn() && !state.inAir.load()) {
                            SheathePlayerWeapon();
                        }
                    }
                } else {
                    MarkWeaponUsed();
                }

                return RE::BSEventNotifyControl::kContinue;
            }
        };

        class AnimGraphSink : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
        {
        public:
            static AnimGraphSink* GetSingleton()
            {
                static AnimGraphSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* a_event,
                RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override
            {
                if (!a_event) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto& state = GetState();
                if (a_event->tag == "JumpLandSoft") {
                    state.inAir.store(true);
                } else if (a_event->tag == "JumpLandFailSafe" || a_event->tag == "JumpDown") {
                    state.inAir.store(false);
                }

                return RE::BSEventNotifyControl::kContinue;
            }
        };

        class CombatSink : public RE::BSTEventSink<RE::TESCombatEvent>
        {
        public:
            static CombatSink* GetSingleton()
            {
                static CombatSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(const RE::TESCombatEvent* a_event,
                RE::BSTEventSource<RE::TESCombatEvent>*) override
            {
                if (!a_event) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto* player = RE::PlayerCharacter::GetSingleton();
                if (!player || a_event->actor.get() != player) {
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto& settings = GetSettings();
                auto& state = GetState();

                if (a_event->newState.get() == RE::ACTOR_COMBAT_STATE::kCombat) {
                    state.awaitingPostCombatSheathe.store(false);
                    if (settings.autoDrawOnCombatEnter && !player->AsActorState()->IsWeaponDrawn()) {
                        player->DrawWeaponMagicHands(true);
                    }
                } else if (a_event->newState.get() == RE::ACTOR_COMBAT_STATE::kNone) {
                    if (settings.autoSheatheAfterCombat) {
                        state.combatEndTime.store(Clock::now());
                        state.awaitingPostCombatSheathe.store(true);
                    }
                }

                return RE::BSEventNotifyControl::kContinue;
            }
        };

        void StartPollThread()
        {
            std::thread([]() {
                auto& state = GetState();
                while (state.running.load()) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    if (auto* task = SKSE::GetTaskInterface()) {
                        task->AddTask([]() {
                            CheckAutoSheathe();
                            CheckPostCombatSheathe();
                        });
                    }
                }
            }).detach();
        }
    }

    void RegisterSinks()
    {
        LoadSettings();

        SKSE::GetActionEventSource()->AddEventSink(ActionSink::GetSingleton());
        RE::BSInputDeviceManager::GetSingleton()->AddEventSink(InputSink::GetSingleton());
        RE::UI::GetSingleton()->AddEventSink(MenuSink::GetSingleton());
        RE::ScriptEventSourceHolder::GetSingleton()->AddEventSink<RE::TESCombatEvent>(CombatSink::GetSingleton());

        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            player->AddAnimationGraphEventSink(AnimGraphSink::GetSingleton());
        }

        StartPollThread();

        logger::info("AutoSheatheWeapons: sinks registered");
    }
}
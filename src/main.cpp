#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/loader/ModEvent.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

using namespace geode::prelude;

namespace {
    constexpr int RESET_TAG = 1000;

    // ---------------------------------------------------------------
    // Keys
    // ---------------------------------------------------------------
    bool isModifier(int vk) {
        switch (vk) {
            case VK_LCONTROL: case VK_RCONTROL:
            case VK_LSHIFT: case VK_RSHIFT:
            case VK_LMENU: case VK_RMENU:
            case VK_LWIN: case VK_RWIN:
                return true;
            default:
                return false;
        }
    }

    bool isExtended(int vk) {
        switch (vk) {
            case VK_RCONTROL: case VK_RMENU:
            case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
            case VK_PRIOR: case VK_NEXT:
            case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN:
            case VK_NUMLOCK: case VK_DIVIDE:
            case VK_LWIN: case VK_RWIN: case VK_APPS:
                return true;
            default:
                return false;
        }
    }

    std::string keyName(int vk) {
        switch (vk) {
            case VK_LCONTROL: return "Ctrl";
            case VK_RCONTROL: return "R-Ctrl";
            case VK_LSHIFT: return "Shift";
            case VK_RSHIFT: return "R-Shift";
            case VK_LMENU: return "Alt";
            case VK_RMENU: return "R-Alt";
            case VK_LWIN: case VK_RWIN: return "Win";
            case VK_SPACE: return "Space";
            case VK_RETURN: return "Enter";
            case VK_TAB: return "Tab";
            case VK_BACK: return "Backspace";
            case VK_PRIOR: return "PgUp";
            case VK_NEXT: return "PgDn";
            case VK_HOME: return "Home";
            case VK_END: return "End";
            case VK_INSERT: return "Ins";
            case VK_DELETE: return "Del";
            case VK_LEFT: return "Left";
            case VK_RIGHT: return "Right";
            case VK_UP: return "Up";
            case VK_DOWN: return "Down";
            default: break;
        }
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
            return std::string(1, static_cast<char>(vk));
        }
        if (vk >= VK_F1 && vk <= VK_F24) {
            return fmt::format("F{}", vk - VK_F1 + 1);
        }
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
            return fmt::format("Num{}", vk - VK_NUMPAD0);
        }
        char buf[64] = {};
        LONG lParam = static_cast<LONG>(MapVirtualKeyA(vk, MAPVK_VK_TO_VSC) << 16);
        if (isExtended(vk)) lParam |= (1 << 24);
        if (GetKeyNameTextA(lParam, buf, 64) > 0) return std::string(buf);
        return fmt::format("Key{}", vk);
    }

    // Modifiers first, then the rest.
    std::vector<int> sortedKeys(std::vector<int> keys) {
        std::stable_sort(keys.begin(), keys.end(), [](int a, int b) {
            return isModifier(a) && !isModifier(b);
        });
        return keys;
    }

    std::string keysToString(std::vector<int> const& keys) {
        std::string out;
        for (auto vk : sortedKeys(keys)) {
            if (!out.empty()) out += " + ";
            out += keyName(vk);
        }
        return out;
    }

    std::vector<int> defaultKeys() {
        return { VK_LCONTROL, VK_LSHIFT, 'D' };
    }

    std::vector<int> getKeys() {
        auto keys = Mod::get()->getSavedValue<std::vector<int>>("keys", defaultKeys());
        if (keys.empty()) return defaultKeys();
        return keys;
    }

    void setKeys(std::vector<int> const& keys) {
        Mod::get()->setSavedValue<std::vector<int>>("keys", keys);
    }

    void sendKey(int vk, bool up) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = static_cast<WORD>(vk);
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        in.ki.dwFlags = (isExtended(vk) ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0);
        SendInput(1, &in, sizeof(INPUT));
    }

    // Presses the saved combination (in a separate thread, so the game doesn't freeze).
    void sendCombo() {
        auto keys = sortedKeys(getKeys());
        std::thread([keys]() {
            for (int k : keys) { sendKey(k, false); Sleep(20); }
            Sleep(60);
            for (auto it = keys.rbegin(); it != keys.rend(); ++it) { sendKey(*it, true); Sleep(20); }
        }).detach();
    }

    // ---------------------------------------------------------------
    // Percentages
    // ---------------------------------------------------------------
    std::string levelKey(GJGameLevel* level) {
        if (!level) return "";
        int id = level->m_levelID.value();
        if (id > 0) return fmt::format("level-{}", id);
        return fmt::format("local-{}", std::string(level->m_levelName));
    }

    // 0 = no custom percentage for this level.
    int levelOverride(GJGameLevel* level) {
        auto key = levelKey(level);
        if (key.empty()) return 0;
        return Mod::get()->getSavedValue<int>(key, 0);
    }

    int globalPercent() {
        return static_cast<int>(Mod::get()->getSettingValue<int64_t>("percent"));
    }

    int targetPercent(GJGameLevel* level) {
        int ov = levelOverride(level);
        return ov > 0 ? ov : globalPercent();
    }
}

// -------------------------------------------------------------------
// Mini menu: "Recording your keys..."
// -------------------------------------------------------------------
class KeyRecordPopup : public Popup {
protected:
    CCLabelBMFont* m_keysLabel = nullptr;
    std::vector<int> m_pressed;
    bool m_seenAny = false;
    bool m_done = false;
    std::function<void()> m_onDone;

    bool init(std::function<void()> onDone) {
        if (!Popup::init(300.f, 170.f)) return false;
        m_onDone = std::move(onDone);

        this->setTitle("Record keybind");

        auto hint = CCLabelBMFont::create("Recording your keys...", "goldFont.fnt");
        hint->setScale(0.7f);
        m_mainLayer->addChildAtPosition(hint, Anchor::Center, {0.f, 32.f});

        auto sub = CCLabelBMFont::create("Press your Discord deafen combination, then release it", "chatFont.fnt");
        sub->setScale(0.7f);
        m_mainLayer->addChildAtPosition(sub, Anchor::Center, {0.f, 8.f});

        m_keysLabel = CCLabelBMFont::create("...", "bigFont.fnt");
        m_keysLabel->setScale(0.6f);
        m_mainLayer->addChildAtPosition(m_keysLabel, Anchor::Center, {0.f, -25.f});

        this->schedule(schedule_selector(KeyRecordPopup::poll));
        return true;
    }

    void poll(float) {
        if (m_done) return;

        std::vector<int> down;
        for (int vk = 0x08; vk <= 0xFE; ++vk) {
            // Generic modifiers are skipped: the left/right versions are used instead.
            if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) continue;
            if (vk == VK_ESCAPE || vk == VK_PROCESSKEY || vk == VK_PACKET) continue;
            if (GetAsyncKeyState(vk) & 0x8000) down.push_back(vk);
        }

        if (!down.empty()) {
            m_seenAny = true;
            for (int vk : down) {
                if (m_pressed.size() >= 4) break;
                if (std::find(m_pressed.begin(), m_pressed.end(), vk) == m_pressed.end()) {
                    m_pressed.push_back(vk);
                }
            }
            m_keysLabel->setString(keysToString(m_pressed).c_str());
        }
        else if (m_seenAny) {
            m_done = true;
            setKeys(sortedKeys(m_pressed));
            m_keysLabel->setString(fmt::format("Saved: {}", keysToString(m_pressed)).c_str());
            this->unschedule(schedule_selector(KeyRecordPopup::poll));
            this->scheduleOnce(schedule_selector(KeyRecordPopup::finish), 0.8f);
        }
    }

    void finish(float) {
        if (m_onDone) m_onDone();
        this->onClose(nullptr);
    }

public:
    static KeyRecordPopup* create(std::function<void()> onDone = nullptr) {
        auto ret = new KeyRecordPopup();
        if (ret->init(std::move(onDone))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// -------------------------------------------------------------------
// Main menu (circle button in the pause menu / "Open menu" in settings)
// -------------------------------------------------------------------
class AutoDeafenPopup : public Popup {
protected:
    CCMenuItemToggler* m_enabledToggle = nullptr;
    CCLabelBMFont* m_defaultLabel = nullptr;
    CCLabelBMFont* m_levelLabel = nullptr;
    CCLabelBMFont* m_keyLabel = nullptr;
    bool m_inLevel = false;

    CCMenuItemSpriteExtra* addBtn(char const* text, int tag, SEL_MenuHandler cb, CCPoint pos) {
        auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", 0.8f);
        spr->setScale(0.55f);
        auto item = CCMenuItemSpriteExtra::create(spr, this, cb);
        item->setTag(tag);
        m_buttonMenu->addChildAtPosition(item, Anchor::Center, pos);
        return item;
    }

    CCLabelBMFont* addLabel(char const* text, CCPoint pos, float scale = 0.5f) {
        auto label = CCLabelBMFont::create(text, "bigFont.fnt");
        label->setScale(scale);
        label->setAnchorPoint({0.f, 0.5f});
        m_mainLayer->addChildAtPosition(label, Anchor::Center, pos);
        return label;
    }

    bool init() {
        if (!Popup::init(360.f, 240.f)) return false;
        this->setTitle("AutoDeafen");

        m_inLevel = PlayLayer::get() != nullptr;

        // Enabled
        this->addLabel("Enabled", {-165.f, 68.f});
        m_enabledToggle = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(AutoDeafenPopup::onEnabled), 0.6f
        );
        m_enabledToggle->toggle(Mod::get()->getSettingValue<bool>("enabled"));
        m_buttonMenu->addChildAtPosition(m_enabledToggle, Anchor::Center, {-70.f, 68.f});

        // Default percentage (all levels)
        m_defaultLabel = this->addLabel("", {-165.f, 36.f});
        float xs[4] = {10.f, 43.f, 76.f, 109.f};
        int deltas[4] = {-5, -1, 1, 5};
        char const* names[4] = {"-5", "-1", "+1", "+5"};
        for (int i = 0; i < 4; i++) {
            this->addBtn(names[i], deltas[i], menu_selector(AutoDeafenPopup::onDefault), {xs[i], 36.f});
        }

        // Percentage for this level
        m_levelLabel = this->addLabel("", {-165.f, 4.f});
        if (m_inLevel) {
            for (int i = 0; i < 4; i++) {
                this->addBtn(names[i], deltas[i], menu_selector(AutoDeafenPopup::onLevel), {xs[i], 4.f});
            }
            this->addBtn("Reset", RESET_TAG, menu_selector(AutoDeafenPopup::onLevel), {148.f, 4.f});
        }

        // Key
        m_keyLabel = this->addLabel("", {-165.f, -32.f});
        this->addBtn("Record", 0, menu_selector(AutoDeafenPopup::onRecord), {95.f, -32.f});
        this->addBtn("Test", 0, menu_selector(AutoDeafenPopup::onTest), {148.f, -32.f});

        auto hint = CCLabelBMFont::create("Set the same keys in Discord: Settings > Keybinds > Toggle Deafen", "chatFont.fnt");
        hint->setScale(0.6f);
        m_mainLayer->addChildAtPosition(hint, Anchor::Center, {0.f, -75.f});

        this->refresh();
        return true;
    }

    void refresh() {
        m_defaultLabel->setString(fmt::format("Default: {}%", globalPercent()).c_str());

        if (m_inLevel) {
            auto pl = PlayLayer::get();
            int ov = pl ? levelOverride(pl->m_level) : 0;
            m_levelLabel->setString(
                ov > 0 ? fmt::format("This level: {}%", ov).c_str()
                       : fmt::format("This level: default").c_str()
            );
        } else {
            m_levelLabel->setString("This level: open from a level");
            m_levelLabel->setScale(0.4f);
        }

        m_keyLabel->setString(fmt::format("Key: {}", keysToString(getKeys())).c_str());
    }

    void onEnabled(CCObject*) {
        // The toggler reports its previous state inside the callback.
        bool now = !m_enabledToggle->isToggled();
        Mod::get()->setSettingValue<bool>("enabled", now);
    }

    void onDefault(CCObject* sender) {
        int delta = static_cast<CCNode*>(sender)->getTag();
        int value = std::clamp(globalPercent() + delta, 1, 100);
        Mod::get()->setSettingValue<int64_t>("percent", static_cast<int64_t>(value));
        this->refresh();
    }

    void onLevel(CCObject* sender) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto key = levelKey(pl->m_level);
        if (key.empty()) return;

        int tag = static_cast<CCNode*>(sender)->getTag();
        if (tag == RESET_TAG) {
            Mod::get()->setSavedValue<int>(key, 0);
        } else {
            int value = std::clamp(targetPercent(pl->m_level) + tag, 1, 100);
            Mod::get()->setSavedValue<int>(key, value);
        }
        this->refresh();
    }

    void onRecord(CCObject*) {
        KeyRecordPopup::create([ref = Ref<AutoDeafenPopup>(this)]() {
            ref->refresh();
        })->show();
    }

    void onTest(CCObject*) {
        sendCombo();
        Notification::create("Keybind sent", NotificationIcon::Success, 1.f)->show();
    }

public:
    static AutoDeafenPopup* create() {
        auto ret = new AutoDeafenPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// -------------------------------------------------------------------
// Gameplay
// -------------------------------------------------------------------
class $modify(AutoDeafenPlayLayer, PlayLayer) {
    struct Fields {
        bool deafened = false;
    };

    // Only acts in normal mode and without start positions.
    bool shouldAct() {
        if (!Mod::get()->getSettingValue<bool>("enabled")) return false;
        if (m_isPracticeMode) return false;
        if (m_startPosObject) return false;
        return true;
    }

    void doDeafen() {
        if (m_fields->deafened) return;
        m_fields->deafened = true;
        sendCombo();
    }

    void doUndeafen() {
        if (!m_fields->deafened) return;
        m_fields->deafened = false;
        sendCombo();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!shouldAct()) {
            this->doUndeafen();
            return;
        }

        if (m_fields->deafened) return;
        if (m_player1 && m_player1->m_isDead) return;

        if (this->getCurrentPercentInt() >= targetPercent(m_level)) {
            this->doDeafen();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (m_player1 && m_player1->m_isDead) this->doUndeafen();
    }

    void resetLevel() {
        this->doUndeafen();
        PlayLayer::resetLevel();
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        this->doUndeafen();
    }

    void onQuit() {
        this->doUndeafen();
        PlayLayer::onQuit();
    }
};

// Round button in the pause menu (right column) that opens the mod menu.
class $modify(AutoDeafenPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto label = CCLabelBMFont::create("AD", "bigFont.fnt");
        label->setScale(0.6f);
        auto spr = CircleButtonSprite::create(label, CircleBaseColor::DarkPurple, CircleBaseSize::Medium);
        auto btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(AutoDeafenPauseLayer::onAutoDeafenMenu)
        );
        btn->setID("autodeafen-button"_spr);

        if (auto rightMenu = this->getChildByID("right-button-menu")) {
            rightMenu->addChild(btn);
            rightMenu->updateLayout();
        } else {
            auto ownMenu = CCMenu::create();
            auto win = CCDirector::sharedDirector()->getWinSize();
            ownMenu->setPosition({win.width - 30.f, win.height / 2.f});
            btn->setPosition({0.f, 0.f});
            ownMenu->addChild(btn);
            this->addChild(ownMenu);
        }
    }

    void onAutoDeafenMenu(CCObject*) {
        AutoDeafenPopup::create()->show();
    }
};

// Buttons of the "Discord Keybind" setting in Geode's mod settings.
$on_mod(Loaded) {
    ButtonSettingPressedEventV3(Mod::get(), "keybind").listen([](std::string_view buttonKey) {
        if (buttonKey == "record") {
            KeyRecordPopup::create()->show();
        }
        else if (buttonKey == "test") {
            sendCombo();
            Notification::create("Keybind sent", NotificationIcon::Success, 1.f)->show();
        }
        else if (buttonKey == "menu") {
            AutoDeafenPopup::create()->show();
        }
    }).leak();
}

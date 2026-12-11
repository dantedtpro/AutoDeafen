#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/loader/ModEvent.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/SliderNode.hpp>
#include <Geode/ui/TextInput.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

using namespace geode::prelude;

namespace {
    constexpr int RESET_TAG = 1000;

    // Set to true when a value changes in the menu, so the level re-checks it.
    bool g_settingsDirty = false;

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

    // -1 = this level has no custom percentage (uses the default).
    //  0-100 = the level's own percentage (0 never deafens).
    int levelOverride(GJGameLevel* level) {
        auto key = levelKey(level);
        if (key.empty()) return -1;
        return Mod::get()->getSavedValue<int>(key + "-pct", -1);
    }

    // Per-level checkbox state, stored as "<level key>-sw":
    //   0 = follows the Default checkbox, 1 = forced on, 2 = forced off.
    int levelSwitch(GJGameLevel* level) {
        auto key = levelKey(level);
        if (key.empty()) return 0;
        int sw = Mod::get()->getSavedValue<int>(key + "-sw", 0);
        // Older versions saved a plain "-off" flag.
        if (sw == 0 && Mod::get()->getSavedValue<bool>(key + "-off", false)) sw = 2;
        return sw;
    }

    void setLevelSwitch(GJGameLevel* level, int sw) {
        auto key = levelKey(level);
        if (key.empty()) return;
        Mod::get()->setSavedValue<int>(key + "-sw", sw);
        Mod::get()->setSavedValue<bool>(key + "-off", false);
    }

    // Is the mod active for this level? A level that was switched on by hand
    // works even if the Default checkbox is off.
    bool levelActive(GJGameLevel* level) {
        int sw = levelSwitch(level);
        if (sw == 1) return true;
        if (sw == 2) return false;
        return Mod::get()->getSettingValue<bool>("enabled");
    }

    int globalPercent() {
        return static_cast<int>(Mod::get()->getSettingValue<int64_t>("percent"));
    }

    int targetPercent(GJGameLevel* level) {
        int ov = levelOverride(level);
        return ov >= 0 ? ov : globalPercent();
    }

    // The Default checkbox is switched off by itself when the Default slider hits 0.
    // That only affects levels that use the default: levels with their own
    // percentage keep working.
    bool defaultOff() {
        return Mod::get()->getSavedValue<bool>("default-off", false);
    }

    // Percentage that is really used while playing (0 = never deafens).
    int effectivePercent(GJGameLevel* level) {
        int ov = levelOverride(level);
        if (ov >= 0) return ov;
        return defaultOff() ? 0 : globalPercent();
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
    CCMenuItemToggler* m_levelToggle = nullptr;
    // A slider + its text box + the "%" sign.
    struct PercentControl {
        SliderNode* slider = nullptr;
        TextInput* input = nullptr;
        CCLabelBMFont* pct = nullptr;
    };
    PercentControl m_defaultCtl;
    PercentControl m_levelCtl;
    CCLabelBMFont* m_levelStatus = nullptr;
    CCMenuItemSpriteExtra* m_resetBtn = nullptr;
    CCLabelBMFont* m_keyValue = nullptr;
    bool m_inLevel = false;

    static constexpr float NAME_Y = 72.f;
    static constexpr float INPUT_Y = 46.f;
    static constexpr float SLIDER_Y = 16.f;
    static constexpr float STATUS_Y = -12.f;
    static constexpr float ENABLED_Y = -48.f;
    static constexpr float KEY_Y = -84.f;
    static constexpr float LEFT_X = -185.f;
    static constexpr float BLOCK_X = 100.f;

    CCMenuItemSpriteExtra* addBtn(char const* text, int tag, SEL_MenuHandler cb, CCPoint pos) {
        auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", 0.8f);
        spr->setScale(0.5f);
        auto item = CCMenuItemSpriteExtra::create(spr, this, cb);
        item->setTag(tag);
        m_buttonMenu->addChildAtPosition(item, Anchor::Center, pos);
        return item;
    }

    void addName(std::string const& text, CCPoint pos, bool leftAligned, float maxWidth = 150.f) {
        auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        label->setScale(0.45f);
        // Long level names are shrunk to fit above their slider.
        float w = label->getContentSize().width * 0.45f;
        if (w > maxWidth && w > 0.f) label->setScale(0.45f * maxWidth / w);
        if (leftAligned) label->setAnchorPoint({0.f, 0.5f});
        m_mainLayer->addChildAtPosition(label, Anchor::Center, pos);
    }

    // Sets the text and shrinks it if it doesn't fit in maxWidth.
    static void setFitted(CCLabelBMFont* label, std::string const& text, float baseScale, float maxWidth) {
        label->setString(text.c_str());
        label->setScale(baseScale);
        float w = label->getContentSize().width * baseScale;
        if (w > maxWidth && w > 0.f) label->setScale(baseScale * maxWidth / w);
    }

    // Text box on top + slider below. Dragging the slider updates the text,
    // and typing in the text box moves the slider.
    void addPercentControl(float cx, int value, PercentControl& ctl, std::function<void(int)> onChange) {
        ctl.slider = SliderNode::create([onChange = std::move(onChange)](SliderNode*, float v) {
            onChange(std::clamp(static_cast<int>(std::lround(v)), 0, 100));
        });
        ctl.slider->setContentSize({150.f, 10.f});
        ctl.slider->setMin(0.f);
        ctl.slider->setMax(100.f);
        ctl.slider->setSnapStep(1.f);

        ctl.input = TextInput::create(64.f, "50", "bigFont.fnt");
        ctl.input->setAlignment(Label::Alignment::Center);
        ctl.input->setMaxCharCount(3);
        ctl.slider->linkTextInput(ctl.input, 0);

        ctl.pct = CCLabelBMFont::create("%", "bigFont.fnt");
        ctl.pct->setScale(0.5f);

        ctl.slider->setValue(static_cast<float>(value));

        m_mainLayer->addChildAtPosition(ctl.input, Anchor::Center, {cx - 8.f, INPUT_Y});
        m_mainLayer->addChildAtPosition(ctl.pct, Anchor::Center, {cx + 34.f, INPUT_Y});
        m_mainLayer->addChildAtPosition(ctl.slider, Anchor::Center, {cx, INPUT_Y - 30.f});
    }

    bool init() {
        if (!Popup::init(420.f, 236.f)) return false;
        this->setTitle("AutoDeafen");

        m_inLevel = PlayLayer::get() != nullptr;

        // Default (centered when it's the only column, i.e. outside a level)
        float defaultX = m_inLevel ? -BLOCK_X : 0.f;
        this->addName("Default", {defaultX, NAME_Y}, false);
        this->addPercentControl(defaultX, globalPercent(), m_defaultCtl, [this](int v) {
            this->onDefaultChanged(v);
        });

        // This level
        if (m_inLevel) {
            auto pl = PlayLayer::get();
            std::string levelName = pl->m_level ? std::string(pl->m_level->m_levelName) : std::string();
            if (levelName.empty()) levelName = "This level";
            this->addName(levelName, {BLOCK_X, NAME_Y}, false);
            this->addPercentControl(BLOCK_X, targetPercent(pl->m_level), m_levelCtl, [this](int v) {
                this->onLevelChanged(v);
            });

            m_levelStatus = CCLabelBMFont::create("Using the default", "chatFont.fnt");
            m_levelStatus->setScale(0.6f);
            m_levelStatus->setOpacity(170);
            m_mainLayer->addChildAtPosition(m_levelStatus, Anchor::Center, {BLOCK_X, STATUS_Y});

            m_resetBtn = this->addBtn("Reset", 0, menu_selector(AutoDeafenPopup::onReset), {BLOCK_X, STATUS_Y});
            this->refreshLevelStatus();
        }

        // Enabled: one checkbox under each slider
        // (left = everything, right = only this level)
        this->addName("Enabled", {LEFT_X, ENABLED_Y}, true);
        m_enabledToggle = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(AutoDeafenPopup::onEnabled), 0.55f
        );
        m_enabledToggle->toggle(Mod::get()->getSettingValue<bool>("enabled") && !defaultOff());
        m_buttonMenu->addChildAtPosition(m_enabledToggle, Anchor::Center, {defaultX, ENABLED_Y});

        if (m_inLevel) {
            m_levelToggle = CCMenuItemToggler::createWithStandardSprites(
                this, menu_selector(AutoDeafenPopup::onLevelEnabled), 0.55f
            );
            m_buttonMenu->addChildAtPosition(m_levelToggle, Anchor::Center, {BLOCK_X, ENABLED_Y});
            this->refreshLevelToggle();
        }

        // Key
        this->addName("Key", {LEFT_X, KEY_Y}, true);
        m_keyValue = CCLabelBMFont::create("", "goldFont.fnt");
        m_mainLayer->addChildAtPosition(m_keyValue, Anchor::Center, {-40.f, KEY_Y});
        this->addBtn("Record", 0, menu_selector(AutoDeafenPopup::onRecord), {60.f, KEY_Y});
        this->addBtn("Test", 0, menu_selector(AutoDeafenPopup::onTest), {115.f, KEY_Y});
        this->refreshKey();

        return true;
    }

    void refreshKey() {
        setFitted(m_keyValue, keysToString(getKeys()), 0.45f, 110.f);
    }

    void refreshLevelStatus() {
        auto pl = PlayLayer::get();
        bool custom = pl && levelOverride(pl->m_level) >= 0;
        if (m_levelStatus) m_levelStatus->setVisible(!custom);
        if (m_resetBtn) {
            m_resetBtn->setVisible(custom);
            m_resetBtn->setEnabled(custom);
        }
    }

    void onDefaultChanged(int value) {
        Mod::get()->setSettingValue<int64_t>("percent", static_cast<int64_t>(value));
        g_settingsDirty = true;

        // A level without its own percentage follows the default.
        auto pl = PlayLayer::get();
        if (m_levelCtl.slider && pl && levelOverride(pl->m_level) < 0) {
            m_levelCtl.slider->setValue(static_cast<float>(value));
        }

        // 0 unchecks the Default checkbox by itself. The level checkbox is NOT
        // touched, so a level with its own percentage keeps working.
        if (value == 0) {
            Mod::get()->setSavedValue<bool>("default-off", true);
            if (m_enabledToggle) m_enabledToggle->toggle(false);
        }
    }

    void onLevelChanged(int value) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto key = levelKey(pl->m_level);
        if (key.empty()) return;
        Mod::get()->setSavedValue<int>(key + "-pct", value);
        if (value == 0) setLevelSwitch(pl->m_level, 2);
        g_settingsDirty = true;
        this->refreshLevelStatus();
        if (value == 0) this->refreshLevelToggle();
    }

    void onReset(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto key = levelKey(pl->m_level);
        if (key.empty()) return;
        Mod::get()->setSavedValue<int>(key + "-pct", -1);
        g_settingsDirty = true;
        if (m_levelCtl.slider) {
            m_levelCtl.slider->setValue(static_cast<float>(globalPercent()));
        }
        this->refreshLevelStatus();
    }

    // The level checkbox follows the global one: if everything is off,
    // it shows as off and can't be touched. When everything is back on,
    // it returns to whatever this level had saved.
    void refreshLevelToggle() {
        if (!m_levelToggle) return;
        auto pl = PlayLayer::get();
        m_levelToggle->setEnabled(true);
        m_levelToggle->toggle(pl && levelActive(pl->m_level));
    }

    void onEnabled(CCObject*) {
        // The toggler reports its previous state inside the callback.
        bool now = !m_enabledToggle->isToggled();
        Mod::get()->setSettingValue<bool>("enabled", now);
        if (now) Mod::get()->setSavedValue<bool>("default-off", false);
        if (!now) {
            // Switching Default off also switches this level off, unless the level
            // was forced on by hand: then it follows Default again, so it goes off too.
            auto pl = PlayLayer::get();
            if (pl && levelSwitch(pl->m_level) == 1) setLevelSwitch(pl->m_level, 0);
        }
        g_settingsDirty = true;
        this->refreshLevelToggle();
    }

    void onLevelEnabled(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto key = levelKey(pl->m_level);
        if (key.empty()) return;
        bool now = !m_levelToggle->isToggled();
        bool defaultOn = Mod::get()->getSettingValue<bool>("enabled");
        // On: follow Default if it's on, otherwise force it on by itself.
        // Off: force it off.
        setLevelSwitch(pl->m_level, now ? (defaultOn ? 0 : 1) : 2);
        g_settingsDirty = true;
    }

    void onRecord(CCObject*) {
        KeyRecordPopup::create([ref = Ref<AutoDeafenPopup>(this)]() {
            ref->refreshKey();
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
        int lastPercent = -1;
    };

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

        // Cheap checks every frame (plain variable reads).
        if (m_isPracticeMode || m_startPosObject) {
            this->doUndeafen();
            return;
        }

        if (g_settingsDirty) {
            g_settingsDirty = false;
            m_fields->lastPercent = -1;
        }

        // Everything else only runs when the percentage actually changes
        // (about once per percent instead of every frame).
        int percent = this->getCurrentPercentInt();
        if (percent == m_fields->lastPercent) return;
        m_fields->lastPercent = percent;

        if (!levelActive(m_level)) {
            this->doUndeafen();
            return;
        }

        if (m_fields->deafened) return;
        if (m_player1 && m_player1->m_isDead) return;

        int target = effectivePercent(m_level);
        if (target > 0 && percent >= target) {
            this->doDeafen();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (m_player1 && m_player1->m_isDead) this->doUndeafen();
    }

    void resetLevel() {
        this->doUndeafen();
        m_fields->lastPercent = -1;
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
// It has the size of the settings (gear) button and goes in the first free slot
// below it, skipping the buttons that are already there.
class $modify(AutoDeafenPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        // Discord logo (resources/discord-logo.png); falls back to "AD" if it's missing.
        CCNode* icon = CCSprite::create("discord-logo.png"_spr);
        if (!icon) {
            auto label = CCLabelBMFont::create("AD", "bigFont.fnt");
            label->setScale(0.6f);
            icon = label;
        }
        auto spr = CircleButtonSprite::create(icon, CircleBaseColor::Blue, CircleBaseSize::Medium);
        auto btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(AutoDeafenPauseLayer::onAutoDeafenMenu)
        );
        btn->setID("autodeafen-button"_spr);
        btn->setVisible(false); // shown once it has its place

        auto ownMenu = CCMenu::create();
        ownMenu->setID("autodeafen-menu"_spr);
        ownMenu->setPosition({0.f, 0.f});
        ownMenu->addChild(btn);
        this->addChild(ownMenu);

        // Other mods may still be adding their buttons, so the place is
        // chosen on the next frame, when the right column is complete.
        this->scheduleOnce(schedule_selector(AutoDeafenPauseLayer::placeAutoDeafenButton), 0.f);
    }

    void placeAutoDeafenButton(float) {
        auto ownMenu = this->getChildByID("autodeafen-menu"_spr);
        if (!ownMenu) return;
        auto btn = ownMenu->getChildByID("autodeafen-button"_spr);
        if (!btn) return;

        auto win = CCDirector::sharedDirector()->getWinSize();

        // Every visible button of the right column, in this layer's coordinates.
        struct Item { CCPoint pos; CCSize size; };
        std::vector<Item> items;
        for (CCNode* menu : this->getChildrenExt()) {
            if (menu == ownMenu || !typeinfo_cast<CCMenu*>(menu)) continue;
            for (CCNode* node : menu->getChildrenExt()) {
                if (!node->isVisible()) continue;
                auto cs = node->getContentSize();
                if (cs.width <= 0.f || cs.height <= 0.f) continue;
                auto pos = this->convertToNodeSpace(menu->convertToWorldSpace(node->getPosition()));
                if (pos.x < win.width * 0.75f) continue; // right column only
                float sc = node->getScale() * menu->getScale();
                items.push_back({pos, {cs.width * sc, cs.height * sc}});
            }
        }

        // Nothing to copy from: simple fallback on the right edge.
        if (items.empty()) {
            btn->setScale(0.7f);
            btn->setPosition({win.width - 30.f, win.height / 2.f});
            btn->setVisible(true);
            return;
        }

        // The reference is the top button of the column: the settings (gear) button.
        auto ref = *std::max_element(items.begin(), items.end(), [](Item const& a, Item const& b) {
            return a.pos.y < b.pos.y;
        });

        std::vector<float> ys;
        for (auto const& it : items) {
            if (std::abs(it.pos.x - ref.pos.x) < ref.size.width * 0.75f) ys.push_back(it.pos.y);
        }
        std::sort(ys.begin(), ys.end(), std::greater<float>());

        // Distance between two neighbouring buttons of the column.
        float step = ref.size.height * 1.15f;
        for (size_t i = 1; i < ys.size(); i++) {
            float d = ys[i - 1] - ys[i];
            if (d > 5.f) { step = d; break; }
        }

        // First empty slot below the gear.
        float y = ref.pos.y - step;
        for (int i = 0; i < 10; i++) {
            bool taken = false;
            for (float oy : ys) {
                if (std::abs(oy - y) < step * 0.5f) { taken = true; break; }
            }
            if (!taken) break;
            y -= step;
        }

        float baseWidth = std::max(btn->getContentSize().width, 1.f);
        btn->setScale(std::clamp(ref.size.width / baseWidth, 0.3f, 1.5f));
        btn->setPosition({ref.pos.x, y});
        btn->setVisible(true);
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

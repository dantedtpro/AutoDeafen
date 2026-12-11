#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/loader/ModEvent.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/ui/NineSlice.hpp>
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

    // Per-level checkbox state, stored as "<level key>-sw": 2 = off, anything else = on.
    // It does not depend on the Default checkbox in any way.
    int levelSwitch(GJGameLevel* level) {
        auto key = levelKey(level);
        if (key.empty()) return 1;
        int sw = Mod::get()->getSavedValue<int>(key + "-sw", 0);
        // Older versions saved a plain "-off" flag.
        if (sw == 0 && Mod::get()->getSavedValue<bool>(key + "-off", false)) sw = 2;
        return sw == 2 ? 2 : 1;
    }

    void setLevelSwitch(GJGameLevel* level, int sw) {
        auto key = levelKey(level);
        if (key.empty()) return;
        Mod::get()->setSavedValue<int>(key + "-sw", sw);
        Mod::get()->setSavedValue<bool>(key + "-off", false);
    }

    // Is the checkbox of this level on?
    bool levelActive(GJGameLevel* level) {
        return levelSwitch(level) != 2;
    }

    int globalPercent() {
        return static_cast<int>(Mod::get()->getSettingValue<int64_t>("percent"));
    }

    int targetPercent(GJGameLevel* level) {
        int ov = levelOverride(level);
        return ov >= 0 ? ov : globalPercent();
    }

    // The Default checkbox is switched off by itself when the Default slider hits 0.
    // The Default checkbox only decides if the default percentage is used: levels
    // with their own percentage are not affected by it.
    bool defaultOff() {
        return Mod::get()->getSavedValue<bool>("default-off", false);
    }

    // Percentage that is really used while playing (0 = never deafens).
    int effectivePercent(GJGameLevel* level) {
        int ov = levelOverride(level);
        if (ov >= 0) return ov;
        if (defaultOff() || !Mod::get()->getSettingValue<bool>("enabled")) return 0;
        return globalPercent();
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
        m_mainLayer->addChildAtPosition(hint, Anchor::Center, {0.f, 36.f});

        auto sub = CCLabelBMFont::create("Press your Discord deafen combination, then release it", "chatFont.fnt");
        sub->setScale(0.65f);
        sub->setOpacity(170);
        m_mainLayer->addChildAtPosition(sub, Anchor::Center, {0.f, 14.f});

        // The pressed keys are shown on a dark pill.
        auto pill = NineSlice::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        pill->setColor({0, 0, 0});
        pill->setOpacity(110);
        pill->setContentSize({240.f, 36.f});
        m_mainLayer->addChildAtPosition(pill, Anchor::Center, {0.f, -24.f});

        m_keysLabel = CCLabelBMFont::create("...", "bigFont.fnt");
        m_keysLabel->setScale(0.6f);
        m_mainLayer->addChildAtPosition(m_keysLabel, Anchor::Center, {0.f, -24.f});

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
            this->showKeys(keysToString(m_pressed));
        }
        else if (m_seenAny) {
            m_done = true;
            setKeys(sortedKeys(m_pressed));
            this->showKeys(fmt::format("Saved: {}", keysToString(m_pressed)));
            this->unschedule(schedule_selector(KeyRecordPopup::poll));
            this->scheduleOnce(schedule_selector(KeyRecordPopup::finish), 0.8f);
        }
    }

    // Shows text on the pill, shrinking it if it is too wide.
    void showKeys(std::string const& text) {
        m_keysLabel->setString(text.c_str());
        m_keysLabel->setScale(0.6f);
        float w = m_keysLabel->getContentSize().width * 0.6f;
        if (w > 220.f && w > 0.f) m_keysLabel->setScale(0.6f * 220.f / w);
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
    CCMenuItemToggler* m_pauseToggle = nullptr;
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

    // Layout (the origin is the center of the popup).
    static constexpr float CARD_W = 456.f;
    static constexpr float LABEL_X = -216.f;       // left edge of the row names
    static constexpr float COL_DEFAULT_X = -55.f;  // Default column when a level column exists
    static constexpr float COL_ALONE_X = 35.f;     // Default column when it is alone
    static constexpr float COL_LEVEL_X = 126.f;    // level column
    static constexpr float NAME_Y = 80.f;
    static constexpr float INPUT_Y = 52.f;
    static constexpr float SLIDER_Y = 26.f;
    static constexpr float STATUS_Y = 4.f;
    static constexpr float ENABLED_Y = -20.f;
    static constexpr float KEY_Y = -62.f;
    static constexpr float PAUSE_Y = -98.f;
    static constexpr float RIGHT_X = 196.f;        // right edge controls (checkbox / buttons)

    CCMenuItemSpriteExtra* addBtn(char const* text, int tag, SEL_MenuHandler cb, CCPoint pos) {
        auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", 0.8f);
        spr->setScale(0.5f);
        auto item = CCMenuItemSpriteExtra::create(spr, this, cb);
        item->setTag(tag);
        m_buttonMenu->addChildAtPosition(item, Anchor::Center, pos);
        return item;
    }

    // Dark rounded panel used to group things. Add panels before the content
    // that goes on top of them.
    void addPanel(CCPoint center, CCSize size, GLubyte opacity) {
        auto panel = NineSlice::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        panel->setColor({0, 0, 0});
        panel->setOpacity(opacity);
        panel->setContentSize(size);
        m_mainLayer->addChildAtPosition(panel, Anchor::Center, center);
    }

    // Gold title of a column. Long level names are shrunk to fit.
    void addHeader(std::string const& text, CCPoint pos, float maxWidth = 160.f) {
        auto label = CCLabelBMFont::create(text.c_str(), "goldFont.fnt");
        label->setScale(0.55f);
        float w = label->getContentSize().width * 0.55f;
        if (w > maxWidth && w > 0.f) label->setScale(0.55f * maxWidth / w);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, pos);
    }

    // Name of a row, on the left.
    void addRowLabel(char const* text, CCPoint pos) {
        auto label = CCLabelBMFont::create(text, "bigFont.fnt");
        label->setScale(0.4f);
        label->setAnchorPoint({0.f, 0.5f});
        m_mainLayer->addChildAtPosition(label, Anchor::Center, pos);
    }

    CCMenuItemToggler* addCheckbox(SEL_MenuHandler cb, CCPoint pos) {
        auto toggler = CCMenuItemToggler::createWithStandardSprites(this, cb, 0.55f);
        m_buttonMenu->addChildAtPosition(toggler, Anchor::Center, pos);
        return toggler;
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
        m_mainLayer->addChildAtPosition(ctl.slider, Anchor::Center, {cx, SLIDER_Y});
    }

    bool init() {
        if (!Popup::init(480.f, 270.f)) return false;
        this->setTitle("AutoDeafen");

        m_inLevel = PlayLayer::get() != nullptr;

        // Dark panels first, so everything else is drawn on top of them:
        // one for the percentages, one for the key and the options.
        this->addPanel({0.f, 29.f}, {CARD_W, 130.f}, 90);
        this->addPanel({0.f, -81.f}, {CARD_W, 74.f}, 90);

        // ---- Column: Default (centered in the free space when it is alone)
        float defaultX = m_inLevel ? COL_DEFAULT_X : COL_ALONE_X;
        this->addHeader("Default", {defaultX, NAME_Y});
        this->addPercentControl(defaultX, globalPercent(), m_defaultCtl, [this](int v) {
            this->onDefaultChanged(v);
        });

        // ---- Column: the level that is being played
        if (m_inLevel) {
            auto pl = PlayLayer::get();
            std::string levelName = pl->m_level ? std::string(pl->m_level->m_levelName) : std::string();
            if (levelName.empty()) levelName = "This level";
            this->addHeader(levelName, {COL_LEVEL_X, NAME_Y});
            this->addPercentControl(COL_LEVEL_X, targetPercent(pl->m_level), m_levelCtl, [this](int v) {
                this->onLevelChanged(v);
            });

            m_levelStatus = CCLabelBMFont::create("Using the default", "chatFont.fnt");
            m_levelStatus->setScale(0.6f);
            m_levelStatus->setOpacity(150);
            m_mainLayer->addChildAtPosition(m_levelStatus, Anchor::Center, {COL_LEVEL_X, STATUS_Y});

            m_resetBtn = this->addBtn("Reset", 0, menu_selector(AutoDeafenPopup::onReset), {COL_LEVEL_X, STATUS_Y});
            this->refreshLevelStatus();
        }

        // ---- Row: Enabled (one checkbox under each slider)
        this->addRowLabel("Enabled", {LABEL_X, ENABLED_Y});
        m_enabledToggle = this->addCheckbox(menu_selector(AutoDeafenPopup::onEnabled), {defaultX, ENABLED_Y});
        m_enabledToggle->toggle(Mod::get()->getSettingValue<bool>("enabled") && !defaultOff());

        if (m_inLevel) {
            m_levelToggle = this->addCheckbox(menu_selector(AutoDeafenPopup::onLevelEnabled), {COL_LEVEL_X, ENABLED_Y});
            this->refreshLevelToggle();
        }

        // ---- Row: Key (shown on a small dark pill)
        this->addRowLabel("Key", {LABEL_X, KEY_Y});
        this->addPanel({-100.f, KEY_Y}, {150.f, 24.f}, 110);
        m_keyValue = CCLabelBMFont::create("", "goldFont.fnt");
        m_mainLayer->addChildAtPosition(m_keyValue, Anchor::Center, {-100.f, KEY_Y});
        this->addBtn("Record", 0, menu_selector(AutoDeafenPopup::onRecord), {95.f, KEY_Y});
        this->addBtn("Test", 0, menu_selector(AutoDeafenPopup::onTest), {160.f, KEY_Y});
        this->refreshKey();

        // ---- Row: Undeafen when paused
        this->addRowLabel("Undeafen when paused", {LABEL_X, PAUSE_Y});
        m_pauseToggle = this->addCheckbox(menu_selector(AutoDeafenPopup::onPauseToggle), {RIGHT_X, PAUSE_Y});
        m_pauseToggle->toggle(Mod::get()->getSettingValue<bool>("undeafen-on-pause"));

        return true;
    }

    void refreshKey() {
        setFitted(m_keyValue, keysToString(getKeys()), 0.45f, 136.f);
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

    // The level checkbox shows the level's own state (independent of Default).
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
        g_settingsDirty = true;
    }

    void onLevelEnabled(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        auto key = levelKey(pl->m_level);
        if (key.empty()) return;
        bool now = !m_levelToggle->isToggled();
        setLevelSwitch(pl->m_level, now ? 1 : 2);
        g_settingsDirty = true;
    }

    void onPauseToggle(CCObject*) {
        bool now = !m_pauseToggle->isToggled();
        Mod::get()->setSettingValue<bool>("undeafen-on-pause", now);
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
        bool pausedUndeafened = false; // undeafened by the pause, deafen again on resume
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

        // Paused (and undeafened by the pause): nothing to do until it is resumed.
        if (m_fields->pausedUndeafened) return;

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

    // Pausing: undeafen so you can talk, and remember to deafen again on resume.
    void pauseGame(bool unfocused) {
        PlayLayer::pauseGame(unfocused);
        if (m_fields->deafened && Mod::get()->getSettingValue<bool>("undeafen-on-pause")) {
            this->doUndeafen();
            m_fields->pausedUndeafened = true;
        }
    }

    void resume() {
        PlayLayer::resume();
        if (m_fields->pausedUndeafened) {
            m_fields->pausedUndeafened = false;
            // Check again right away: it deafens if you are still past the percentage.
            m_fields->lastPercent = -1;
        }
    }

    void resetLevel() {
        this->doUndeafen();
        m_fields->pausedUndeafened = false;
        m_fields->lastPercent = -1;
        PlayLayer::resetLevel();
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        this->doUndeafen();
    }

    void onQuit() {
        m_fields->pausedUndeafened = false;
        this->doUndeafen();
        PlayLayer::onQuit();
    }
};

// Round button in the pause menu that opens the mod menu.
// It goes in the right column, with exactly the size of the settings (gear)
// button, in the first free place below the buttons that are already there.
class $modify(AutoDeafenPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto rightMenu = this->getChildByID("right-button-menu");

        // Reference: the top visible button of the column (the gear).
        CCNode* ref = nullptr;
        if (rightMenu) {
            for (CCNode* node : rightMenu->getChildrenExt()) {
                if (!node->isVisible()) continue;
                auto cs = node->getContentSize();
                if (cs.width <= 0.f || cs.height <= 0.f) continue;
                if (!ref || node->getPositionY() > ref->getPositionY()) ref = node;
            }
        }

        // Our button gets exactly the footprint (size + scale) of the gear, so the
        // column treats both the same: same size, same alignment, same spacing.
        CCSize footprint = ref ? ref->getContentSize() : CCSize{40.f, 40.f};
        float scale = ref ? ref->getScale() : 0.8f;

        // Discord logo (resources/discord-logo.png); falls back to "AD" if it's missing.
        CCNode* icon = CCSprite::create("discord-logo.png"_spr);
        if (!icon) {
            auto label = CCLabelBMFont::create("AD", "bigFont.fnt");
            label->setScale(0.6f);
            icon = label;
        }
        auto circle = CircleButtonSprite::create(icon, CircleBaseColor::Blue, CircleBaseSize::Medium);
        circle->setAnchorPoint({0.5f, 0.5f});
        circle->setScale(footprint.width / std::max(circle->getContentSize().width, 1.f));
        circle->setPosition({footprint.width / 2.f, footprint.height / 2.f});

        auto holder = CCNode::create();
        holder->setContentSize(footprint);
        holder->addChild(circle);

        auto btn = CCMenuItemSpriteExtra::create(
            holder, this, menu_selector(AutoDeafenPauseLayer::onAutoDeafenMenu)
        );
        btn->setScale(scale);
        btn->setID("autodeafen-button"_spr);

        if (!rightMenu) {
            auto ownMenu = CCMenu::create();
            auto win = CCDirector::sharedDirector()->getWinSize();
            ownMenu->setPosition({0.f, 0.f});
            btn->setPosition({win.width - 30.f, win.height / 2.f});
            ownMenu->addChild(btn);
            this->addChild(ownMenu);
            return;
        }

        rightMenu->addChild(btn);
        rightMenu->updateLayout();
        if (!ref) return;

        // Same vertical line as the gear.
        btn->setPositionX(ref->getPositionX());

        // Where the buttons that were already there are (same coordinates as ours).
        std::vector<float> ys;
        for (CCNode* node : rightMenu->getChildrenExt()) {
            if (node == btn || !node->isVisible()) continue;
            auto cs = node->getContentSize();
            if (cs.width <= 0.f || cs.height <= 0.f) continue;
            ys.push_back(node->getPositionY());
        }
        if (ys.empty()) return;
        std::sort(ys.begin(), ys.end(), std::greater<float>());

        // Distance between two neighbouring buttons of the column.
        float step = footprint.height * scale * 1.15f;
        for (size_t i = 1; i < ys.size(); i++) {
            float d = ys[i - 1] - ys[i];
            if (d > 1.f) { step = d; break; }
        }

        // First free place: right below the last button. If the column left
        // empty room above ours (a hidden slot), move up to close it.
        float expectedY = ys.back() - step;
        if (!rightMenu->getLayout() || btn->getPositionY() < expectedY - step * 0.5f) {
            btn->setPositionY(expectedY);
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

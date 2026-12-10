#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <cctype>
#include <thread>
#include <vector>

#ifdef GEODE_IS_WINDOWS
#include <windows.h>
#endif

using namespace geode::prelude;

namespace {
    constexpr int RESET_TAG = 1000;

    int parseKey(std::string const& s) {
        if (s.empty()) return 0;
        std::string up = s;
        std::transform(up.begin(), up.end(), up.begin(),
                       [](unsigned char c) { return std::toupper(c); });

        if (up.size() == 1) return up[0];

        if (up[0] == 'F' && up.size() <= 3) {
            int n = std::atoi(up.c_str() + 1);
            if (n >= 1 && n <= 12) return 0x6F + n;
        }
        return 0;
    }

    void sendCombo() {
#ifdef GEODE_IS_WINDOWS
        auto mod = Mod::get();
        std::vector<WORD> keys;
        if (mod->getSettingValue<bool>("ctrl"))  keys.push_back(VK_CONTROL);
        if (mod->getSettingValue<bool>("shift")) keys.push_back(VK_SHIFT);
        if (mod->getSettingValue<bool>("alt"))   keys.push_back(VK_MENU);

        int main = parseKey(mod->getSettingValue<std::string>("key"));
        if (main == 0) return;
        keys.push_back(static_cast<WORD>(main));

        std::thread([keys]() {
            auto send = [](WORD vk, bool up) {
                INPUT in{};
                in.type = INPUT_KEYBOARD;
                in.ki.wVk = vk;
                in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
                SendInput(1, &in, sizeof(INPUT));
            };
            for (auto k : keys) { send(k, false); Sleep(15); }
            Sleep(40);
            for (auto it = keys.rbegin(); it != keys.rend(); ++it) { send(*it, true); Sleep(15); }
        }).detach();
#endif
    }

    // Unique key per level (online ID, or name for local levels).
    std::string levelKey(GJGameLevel* level) {
        if (!level) return "";
        int id = level->m_levelID.value();
        if (id > 0) return fmt::format("level-{}", id);
        return fmt::format("local-{}", std::string(level->m_levelName));
    }

    // 0 = no custom percentage (use the default).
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

// Pause menu buttons to set the percentage of THIS level.
class $modify(AutoDeafenPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto pl = PlayLayer::get();
        if (!pl) return;

        auto label = CCLabelBMFont::create("", "bigFont.fnt");
        label->setID("autodeafen-label"_spr);
        label->setScale(0.4f);
        label->setAnchorPoint({0.f, 0.5f});
        label->setPosition({12.f, 48.f});
        this->addChild(label);

        auto menu = CCMenu::create();
        menu->setID("autodeafen-menu"_spr);
        menu->setPosition({0.f, 0.f});

        struct Btn { char const* text; int tag; float x; };
        std::vector<Btn> btns = {
            {"-5", -5, 28.f}, {"-1", -1, 62.f},
            {"+1", 1, 96.f},  {"+5", 5, 130.f},
            {"Reset", RESET_TAG, 182.f}
        };

        for (auto const& b : btns) {
            auto spr = ButtonSprite::create(b.text);
            spr->setScale(0.6f);
            auto item = CCMenuItemSpriteExtra::create(
                spr, this, menu_selector(AutoDeafenPauseLayer::onAutoDeafenAdjust)
            );
            item->setTag(b.tag);
            item->setPosition({b.x, 22.f});
            menu->addChild(item);
        }

        this->addChild(menu);
        this->refreshAutoDeafenLabel();
    }

    void onAutoDeafenAdjust(CCObject* sender) {
        auto pl = PlayLayer::get();
        auto node = typeinfo_cast<CCNode*>(sender);
        if (!pl || !node) return;

        auto key = levelKey(pl->m_level);
        if (key.empty()) return;

        int tag = node->getTag();
        if (tag == RESET_TAG) {
            Mod::get()->setSavedValue<int>(key, 0);
        } else {
            int cur = targetPercent(pl->m_level);
            cur = std::clamp(cur + tag, 1, 100);
            Mod::get()->setSavedValue<int>(key, cur);
        }
        this->refreshAutoDeafenLabel();
    }

    void refreshAutoDeafenLabel() {
        auto pl = PlayLayer::get();
        auto label = typeinfo_cast<CCLabelBMFont*>(
            this->getChildByID("autodeafen-label"_spr)
        );
        if (!pl || !label) return;

        bool custom = levelOverride(pl->m_level) > 0;
        label->setString(
            fmt::format("AutoDeafen: {}% ({})",
                        targetPercent(pl->m_level),
                        custom ? "this level" : "default").c_str()
        );
    }
};

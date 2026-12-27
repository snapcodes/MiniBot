#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CheckpointObject.hpp>
#include <algorithm>
#include <vector>

using namespace geode::prelude;

enum class Mode { Off, Record, Play };
struct Input { int frame; int button; bool p1; bool down; };

static Mode s_mode = Mode::Off;
static std::vector<Input> s_macro;
static size_t s_next = 0;
static int s_frame = 0;
static int s_level = 0;
static bool s_injecting = false;
static bool s_resetting = false;
static bool s_held[2][4] = {};     // what the finger is doing
static bool s_gameHeld[2][4] = {}; // what the game was last told

static void send(GJBaseGameLayer* layer, bool down, int button, bool p1) {
    s_injecting = true;
    layer->handleButton(down, button, p1);
    s_injecting = false;
}

static void releaseAll(GJBaseGameLayer* layer) {
    for (int p = 0; p < 2; p++)
        for (int b = 1; b < 4; b++)
            if (s_gameHeld[p][b]) send(layer, false, b, p == 0);
}

class $modify(BotBaseLayer, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool p1) {
        bool valid = button >= 1 && button < 4;
        bool inLevel = static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this;
        if (valid && inLevel) {
            int p = p1 ? 0 : 1;
            if (!s_injecting && !s_resetting) {
                s_held[p][button] = down;
                if (s_mode == Mode::Play) return; // ignore taps during playback
            }
            s_gameHeld[p][button] = down;
            bool dead = m_player1 && m_player1->m_isDead;
            if (s_mode == Mode::Record && !s_resetting && !dead)
                s_macro.push_back({s_frame, button, p1, down});
        }
        GJBaseGameLayer::handleButton(down, button, p1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            s_frame = m_gameState.m_currentProgress;
            if (s_mode == Mode::Play) {
                while (s_next < s_macro.size() && s_macro[s_next].frame <= s_frame) {
                    auto in = s_macro[s_next++];
                    send(this, in.down, in.button, in.p1);
                }
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

// Practice fix: keep exact physics values with every checkpoint
struct PlayerState {
    bool saved = false;
    CCPoint pos;
    float rot = 0;
    double yVel = 0;
    double xVel = 0;
    bool ground = false;

    void save(PlayerObject* p) {
        if (!p) return;
        saved = true;
        pos = p->m_position;
        rot = p->getRotation();
        yVel = p->m_yVelocity;
        xVel = p->m_platformerXVelocity;
        ground = p->m_isOnGround;
    }
    void load(PlayerObject* p) const {
        if (!p || !saved) return;
        p->m_position = pos;
        p->setPosition(pos);
        p->setRotation(rot);
        p->m_yVelocity = yVel;
        p->m_platformerXVelocity = xVel;
        p->m_isOnGround = ground;
    }
};

class $modify(BotCheckpoint, CheckpointObject) {
    struct Fields { PlayerState p1, p2; };
};

class $modify(BotPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        s_mode = Mode::Off;
        s_frame = 0;
        std::fill(&s_held[0][0], &s_held[0][0] + 8, false);
        std::fill(&s_gameHeld[0][0], &s_gameHeld[0][0] + 8, false);
        return PlayLayer::init(level, useReplay, dontCreateObjects);
    }

    void storeCheckpoint(CheckpointObject* cp) {
        if (cp) {
            auto fields = static_cast<BotCheckpoint*>(cp)->m_fields.self();
            fields->p1.save(m_player1);
            fields->p2.save(m_player2);
        }
        PlayLayer::storeCheckpoint(cp);
    }

    void loadFromCheckpoint(CheckpointObject* cp) {
        PlayLayer::loadFromCheckpoint(cp);
        if (!cp || s_mode == Mode::Off) return;
        auto fields = static_cast<BotCheckpoint*>(cp)->m_fields.self();
        fields->p1.load(m_player1);
        fields->p2.load(m_player2);
    }

    void resetLevel() {
        s_resetting = true;
        PlayLayer::resetLevel();
        s_resetting = false;
        s_frame = m_gameState.m_currentProgress;
        if (s_mode == Mode::Off) return;

        auto it = std::lower_bound(s_macro.begin(), s_macro.end(), s_frame,
            [](Input const& in, int frame) { return in.frame < frame; });
        s_next = it - s_macro.begin();

        // Recording: forget everything after the respawn point
        if (s_mode == Mode::Record) s_macro.erase(it, s_macro.end());

        bool state[2][4] = {};
        for (size_t i = 0; i < s_next; i++)
            state[s_macro[i].p1 ? 0 : 1][s_macro[i].button] = s_macro[i].down;

        for (int p = 0; p < 2; p++) {
            for (int b = 1; b < 4; b++) {
                if (s_mode == Mode::Play) {
                    send(this, state[p][b], b, p == 0);
                } else {
                    // match the macro to the finger
                    if (state[p][b] || s_gameHeld[p][b]) send(this, false, b, p == 0);
                    if (s_held[p][b]) send(this, true, b, p == 0);
                }
            }
        }
    }

    void levelComplete() {
        if (s_mode == Mode::Record) Notification::create("Macro recorded")->show();
        s_mode = Mode::Off; // so "play again" can't wipe the macro
        PlayLayer::levelComplete();
    }

    void onQuit() {
        s_mode = Mode::Off;
        PlayLayer::onQuit();
    }
};

class BotPopup : public geode::Popup {
    PauseLayer* m_pause = nullptr;

    bool init(PauseLayer* pause) {
        if (!Popup::init(260.f, 150.f)) return false;
        m_pause = pause;
        this->setTitle("Mini Bot");

        char const* state = s_mode == Mode::Record ? "Recording"
            : s_mode == Mode::Play ? "Playing" : "Off";
        auto text = fmt::format("Status: {}  |  Inputs: {}", state, s_macro.size());
        auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        label->limitLabelWidth(230.f, 0.45f, 0.1f);
        label->setPosition({130.f, 90.f});
        m_mainLayer->addChild(label);

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        auto add = [&](char const* name, char const* bg, SEL_MenuHandler fn, float x) {
            auto spr = ButtonSprite::create(name, "bigFont.fnt", bg, 0.8f);
            spr->setScale(0.75f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, fn);
            btn->setPosition({x, 45.f});
            menu->addChild(btn);
        };
        add("Record", "GJ_button_06.png", menu_selector(BotPopup::onRec), 55.f);
        add("Play", "GJ_button_01.png", menu_selector(BotPopup::onPlay), 140.f);
        add("Off", "GJ_button_04.png", menu_selector(BotPopup::onOff), 210.f);
        m_mainLayer->addChild(menu);
        return true;
    }

    void onRec(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        s_macro.clear();
        s_level = pl->m_level->m_levelID.value();
        s_mode = Mode::Record;
        this->closeAndRestart();
    }

    void onPlay(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        if (s_macro.empty() || s_level != pl->m_level->m_levelID.value()) {
            Notification::create("No macro for this level")->show();
            return;
        }
        s_mode = Mode::Play;
        this->closeAndRestart();
    }

    void onOff(CCObject*) {
        s_mode = Mode::Off;
        if (auto pl = PlayLayer::get()) releaseAll(pl);
        Notification::create("Bot off")->show();
        this->onClose(nullptr);
    }

    void closeAndRestart() {
        auto pause = m_pause; // this popup is gone after onClose
        this->onClose(nullptr);
        pause->onRestartFull(nullptr);
    }

public:
    static BotPopup* create(PauseLayer* pause) {
        auto ret = new BotPopup();
        if (ret->init(pause)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto pl = PlayLayer::get();
        if (!pl || pl->m_hasCompletedLevel) return;

        auto spr = ButtonSprite::create("BOT", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        spr->setScale(0.8f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotPauseLayer::onBot));
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        btn->setPosition({45.f, CCDirector::get()->getWinSize().height / 2});
        menu->addChild(btn);
        this->addChild(menu, 100);
    }

    void onBot(CCObject*) {
        if (auto popup = BotPopup::create(this)) popup->show();
    }
};

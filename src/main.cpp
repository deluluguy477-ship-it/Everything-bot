#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <fstream>

#include "search.hpp"

using namespace geode::prelude;

struct Input { int tick; bool down; int button; bool p1; };
enum class Mode { Off, Record, Play, Auto };

static Mode s_mode = Mode::Off;
static std::vector<Input> s_inputs;
static size_t s_next = 0;
static bool s_injecting = false;
static bool s_used = false; // any tool touched this attempt
static float s_speed = 1.f;
static bool s_frameMode = false, s_noclip = false;
static int s_steps = 0;
static Search s_search;
static bool s_restart = false;
static int s_attempts = 0;

static bool replaying() { return s_mode == Mode::Play || s_mode == Mode::Auto; }

static bool cheating() { return s_mode != Mode::Off || s_speed != 1.f || s_frameMode || s_noclip; }
static void setPitch(float p) {
    FMOD::ChannelGroup* group = nullptr;
    FMODAudioEngine::sharedEngine()->m_system->getMasterChannelGroup(&group);
    if (group) group->setPitch(p);
}

static auto macroPath(GJGameLevel* level) {
    return Mod::get()->getSaveDir() / fmt::format("{}_{}.txt",
        level->m_levelID.value(), static_cast<int>(level->m_levelType));
}
static void save(GJGameLevel* level) {
    std::ofstream out(macroPath(level));
    for (auto& i : s_inputs)
        out << i.tick << ' ' << i.down << ' ' << i.button << ' ' << i.p1 << '\n';
}
static void load(GJGameLevel* level) {
    s_inputs.clear();
    std::ifstream in(macroPath(level));
    Input i;
    while (in >> i.tick >> i.down >> i.button >> i.p1) s_inputs.push_back(i);
}

class BotOverlay : public CCLayer {
    struct Button { CCRect rect; std::function<void()> fn; };
    std::vector<Button> m_buttons;
    CCNode* m_panel = nullptr;
    CCDrawNode* m_bubble = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_frames = nullptr;
    CCPoint m_start;
    bool m_dragging = false, m_moved = false;

    static void box(CCDrawNode* d, CCRect r, ccColor4F fill) {
        CCPoint v[4] = {{r.getMinX(), r.getMinY()}, {r.getMaxX(), r.getMinY()},
                        {r.getMaxX(), r.getMaxY()}, {r.getMinX(), r.getMaxY()}};
        d->drawPolygon(v, 4, fill, 1.f, {1.f, .5f, 0.f, 1.f});
    }
    void label(CCNode* parent, char const* text, CCPoint pos, float scale) {
        auto l = CCLabelBMFont::create(text, "bigFont.fnt");
        l->setScale(scale);
        l->setPosition(pos);
        l->setColor({255, 140, 0});
        parent->addChild(l, 1);
    }
    void button(CCDrawNode* bg, char const* text, float x, float y, float w, std::function<void()> fn) {
        CCRect r{x, y, w, 30.f};
        box(bg, r, {.12f, .12f, .12f, 1.f});
        label(m_panel, text, {x + w / 2, y + 15.f}, .4f);
        m_buttons.push_back({r, fn});
    }
    static void record() {
        auto pl = PlayLayer::get();
        s_mode = Mode::Record;
        s_inputs.clear();
        s_used = true;
        pl->resetLevelFromStart();
    }
    static void play() {
        auto pl = PlayLayer::get();
        if (s_mode == Mode::Record) save(pl->m_level);
        load(pl->m_level);
        s_mode = Mode::Play;
        s_used = true;
        pl->resetLevelFromStart();
    }
    static void autoPlay() {
        auto pl = PlayLayer::get();
        if (pl->m_isPracticeMode || pl->m_level->isPlatformer()) {
            Notification::create("Use normal mode on a non-platformer level", NotificationIcon::Error)->show();
            return;
        }
        s_search.reset();
        s_inputs.clear();
        s_attempts = 0;
        s_noclip = s_frameMode = false;
        s_mode = Mode::Auto;
        s_used = true;
        pl->resetLevelFromStart();
    }
    static void speed(float change) {
        s_speed = std::clamp(std::round((s_speed + change) * 10.f) / 10.f, .1f, 2.f);
        setPitch(s_speed);
        if (s_speed != 1.f) s_used = true;
    }

public:
    static BotOverlay* create() {
        auto ret = new BotOverlay();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
    bool init() override {
        if (!CCLayer::init()) return false;
        auto win = CCDirector::get()->getWinSize();

        m_panel = CCNode::create();
        m_panel->setPosition({win.width / 2 - 110.f, win.height / 2 - 118.f});
        m_panel->setVisible(false);
        this->addChild(m_panel);
        auto bg = CCDrawNode::create();
        m_panel->addChild(bg);
        box(bg, {0.f, 0.f, 220.f, 236.f}, {0.f, 0.f, 0.f, .9f});
        label(m_panel, "EVERYTHING BOT", {110.f, 221.f}, .5f);
        button(bg, "Auto Pathfind", 10, 176, 200, [] { autoPlay(); });

        button(bg, "Rec", 10, 140, 62, [] { record(); });
        button(bg, "Play", 79, 140, 62, [] { play(); });
        button(bg, "Stop", 148, 140, 62, [] {
            if (s_mode == Mode::Record) save(PlayLayer::get()->m_level);
            s_mode = Mode::Off;
        });
        button(bg, "Speed -", 10, 104, 62, [] { speed(-.1f); });
        button(bg, "1x", 79, 104, 62, [] { speed(1.f - s_speed); });
        button(bg, "Speed +", 148, 104, 62, [] { speed(.1f); });
        button(bg, "Freeze", 10, 68, 97, [] {
            s_frameMode = !s_frameMode;
            s_steps = 0;
            if (s_frameMode) s_used = true;
        });
        button(bg, "Step >", 113, 68, 97, [] { if (s_frameMode) s_steps++; });
        button(bg, "Noclip", 10, 32, 97, [] {
            s_noclip = !s_noclip;
            if (s_noclip) s_used = true;
        });
        button(bg, "Restart", 113, 32, 97, [] { PlayLayer::get()->resetLevelFromStart(); });

        m_status = CCLabelBMFont::create("", "chatFont.fnt");
        m_status->setPosition({110.f, 16.f});
        m_status->setScale(.6f);
        m_panel->addChild(m_status, 1);

        m_bubble = CCDrawNode::create();
        m_bubble->drawDot({0, 0}, 20.f, {1.f, .5f, 0.f, 1.f});
        m_bubble->drawDot({0, 0}, 17.f, {0.f, 0.f, 0.f, 1.f});
        label(m_bubble, "BOT", {0, 0}, .35f);
        m_bubble->setPosition({30.f, win.height / 2});
        this->addChild(m_bubble, 2);

        m_frames = CCLabelBMFont::create("Frame: 0", "bigFont.fnt");
        m_frames->setPosition({win.width / 2, win.height - 28.f});
        m_frames->setScale(.4f);
        m_frames->setColor({255, 140, 0});
        this->addChild(m_frames, 1);

        this->setTouchEnabled(true);
        this->scheduleUpdate();
        return true;
    }
    void update(float) override {
        auto pl = PlayLayer::get();
        if (!pl) return;
        if (s_restart) {
            s_restart = false;
            if (s_mode == Mode::Auto) pl->resetLevelFromStart();
        }
        m_frames->setString(fmt::format("Frame: {}",
            static_cast<int>(pl->m_gameState.m_currentProgress)).c_str());
        char const* mode = s_mode == Mode::Record ? "REC" : s_mode == Mode::Play ? "PLAY" : s_mode == Mode::Auto ? "AUTO" : "OFF";
        m_status->setString(fmt::format("{} | {:.1f}x | try {} | {} inputs{}{}", mode, s_speed,
            s_attempts, s_inputs.size(),
            s_frameMode ? " | FROZEN" : "", s_noclip ? " | NOCLIP" : "").c_str());
    }
    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -600, true);
    }
    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        auto scene = CCDirector::get()->getRunningScene();
        if (scene->getChildByType<PauseLayer>(0)) return false;
        auto pos = touch->getLocation();
        if (ccpDistance(pos, m_bubble->getPosition()) < 24.f) {
            m_dragging = true;
            m_moved = false;
            m_start = pos;
            return true;
        }
        if (!m_panel->isVisible()) return false;
        auto local = m_panel->convertToNodeSpace(pos);
        for (auto& b : m_buttons)
            if (b.rect.containsPoint(local)) { b.fn(); return true; }
        return CCRect{0, 0, 220, 236}.containsPoint(local);
    }
    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_dragging) return;
        auto pos = touch->getLocation();
        if (ccpDistance(pos, m_start) > 8.f) m_moved = true;
        if (m_moved) m_bubble->setPosition(pos);
    }
    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (m_dragging && !m_moved) m_panel->setVisible(!m_panel->isVisible());
        m_dragging = false;
    }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_dragging = false; }
};

class $modify(CCScheduler) {
    void update(float dt) {
        CCScheduler::update(PlayLayer::get() ? dt * s_speed : dt);
    }
};

class $modify(GJBaseGameLayer) {
    void update(float dt) {
        if (s_frameMode && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            if (s_steps <= 0) return;
            s_steps--;
            dt = 1.f / 240.f;
        }
        GJBaseGameLayer::update(dt);
    }

    void handleButton(bool down, int button, bool p1) {
        auto pl = PlayLayer::get();
        if (static_cast<GJBaseGameLayer*>(pl) == this) {
            if (replaying() && !s_injecting) return; // ignore taps
            if (s_mode == Mode::Record)
                s_inputs.push_back({static_cast<int>(m_gameState.m_currentProgress), down, button, p1});
        }
        GJBaseGameLayer::handleButton(down, button, p1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (s_mode == Mode::Auto && s_restart) return;
        if (replaying() && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            int now = static_cast<int>(m_gameState.m_currentProgress);
            while (s_next < s_inputs.size() && s_inputs[s_next].tick <= now) {
                auto i = s_inputs[s_next++];
                s_injecting = true;
                this->handleButton(i.down, i.button, i.p1);
                s_injecting = false;
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        s_mode = Mode::Off;
        s_used = false;
        s_next = 0;
        s_steps = 0;
        s_restart = false;
        s_speed = 1.f;
        s_frameMode = s_noclip = false;
        load(level);
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        this->addChild(BotOverlay::create(), 1000);
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        int now = static_cast<int>(m_gameState.m_currentProgress);
        // drop inputs after the respawn point (practice checkpoints work)
        if (s_mode == Mode::Record)
            std::erase_if(s_inputs, [now](Input const& i) { return i.tick >= now; });
        s_next = 0;
        while (s_next < s_inputs.size() && s_inputs[s_next].tick < now) s_next++;
        s_used = cheating();
        if (replaying()) { // start with the button released
            s_injecting = true;
            this->handleButton(false, 1, true);
            s_injecting = false;
        }
    }

    // Safe mode: treat bot attempts like test mode so nothing counts
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (s_noclip && object != m_anticheatSpike) return;
        if (s_mode == Mode::Auto && object != m_anticheatSpike) {
            if (s_restart) return;
            s_attempts++;
            if (s_search.next(static_cast<int>(m_gameState.m_currentProgress))) {
                s_inputs.clear();
                bool down = false;
                for (int t : s_search.toggles)
                    s_inputs.push_back({t, down = !down, 1, true});
                s_restart = true;
                return;
            }
            s_mode = Mode::Off;
            Notification::create("Pathfinder got stuck", NotificationIcon::Error)->show();
        }
        bool old = m_isTestMode;
        if (s_used) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = old;
    }

    void levelComplete() {
        if (s_mode == Mode::Record || s_mode == Mode::Auto) save(m_level);
        s_mode = Mode::Off;
        if (s_used) m_isTestMode = true;
        PlayLayer::levelComplete();
    }

    void onQuit() {
        if (s_mode == Mode::Record) save(m_level);
        s_mode = Mode::Off;
        s_speed = 1.f;
        setPitch(1.f);
        PlayLayer::onQuit();
    }
};


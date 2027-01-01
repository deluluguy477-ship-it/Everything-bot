#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <fstream>

#include "search.hpp"

using namespace geode::prelude;

#include "window.hpp"
enum class Mode { Off, Record, Play, Auto, Analyze };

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
static Analyzer s_analyzer;
static bool s_hud = true, s_held = false;

static bool replaying() { return s_mode == Mode::Play || s_mode == Mode::Auto || s_mode == Mode::Analyze; }

static void nextTrial(bool survived) {
    s_attempts++;
    if (s_analyzer.report(survived)) {
        s_inputs = s_analyzer.trial;
        s_restart = true;
    } else {
        s_inputs = s_analyzer.base;
        s_mode = Mode::Off;
        Notification::create("Frame windows done", NotificationIcon::Success)->show();
    }
}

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
    struct Button { CCRect rect; std::function<void()> fn; CCLabelBMFont* text; };
    std::vector<Button> m_buttons;
    CCNode* m_panel = nullptr;
    CCNode* m_bubble = nullptr;
    CCLabelBMFont *m_status, *m_frames, *m_window, *m_info, *m_speed, *m_jump;
    CCPoint m_start;
    bool m_dragging = false, m_moved = false;
    float m_fps = 60.f;

    static void glass(CCDrawNode* d, CCRect r, float rad, ccColor4F fill) {
        std::vector<CCPoint> v;
        CCPoint c[4] = {{r.getMaxX() - rad, r.getMaxY() - rad}, {r.getMinX() + rad, r.getMaxY() - rad},
                        {r.getMinX() + rad, r.getMinY() + rad}, {r.getMaxX() - rad, r.getMinY() + rad}};
        for (int q = 0; q < 4; q++)
            for (int i = 0; i <= 6; i++) {
                float a = (q + i / 6.f) * 1.5707963f;
                v.push_back({c[q].x + rad * std::cos(a), c[q].y + rad * std::sin(a)});
            }
        d->drawPolygon(v.data(), v.size(), fill, .6f, {1.f, .7f, .4f, .55f});
        d->drawSegment({r.getMinX() + rad, r.getMaxY() - 2}, {r.getMaxX() - rad, r.getMaxY() - 2},
                       .7f, {1.f, 1.f, 1.f, .35f});
    }
    static CCLabelBMFont* label(CCNode* parent, char const* text, CCPoint pos, float scale) {
        auto l = CCLabelBMFont::create(text, "bigFont.fnt");
        l->setScale(scale);
        l->setPosition(pos);
        parent->addChild(l, 2);
        return l;
    }
    void button(CCDrawNode* bg, char const* text, float x, float y, float w, std::function<void()> fn) {
        CCRect r{x, y, w, 30.f};
        glass(bg, r, 10.f, {1.f, .55f, .1f, .22f});
        m_buttons.push_back({r, fn, label(m_panel, text, {x + w / 2, y + 15.f}, .35f)});
    }
    static void begin(Mode mode) {
        auto pl = PlayLayer::get();
        if (s_mode == Mode::Record) save(pl->m_level);
        s_mode = Mode::Off;
        s_held = false;
        if (mode == Mode::Record || mode == Mode::Auto) s_analyzer.results.clear();
        if (mode == Mode::Record) s_inputs.clear();
        else if (mode != Mode::Auto) {
            load(pl->m_level);
            if (s_inputs.empty()) {
                Notification::create("Record a macro first", NotificationIcon::Error)->show();
                return;
            }
        }
        if (mode == Mode::Auto || mode == Mode::Analyze) {
            if (pl->m_isPracticeMode || pl->m_level->isPlatformer()) {
                Notification::create("Needs normal mode, no platformer", NotificationIcon::Error)->show();
                return;
            }
            s_noclip = s_frameMode = false;
            s_attempts = 0;
        }
        if (mode == Mode::Auto) { s_search.reset(); s_inputs.clear(); }
        if (mode == Mode::Analyze) {
            if (!s_analyzer.start(s_inputs)) return;
            s_inputs = s_analyzer.trial;
        }
        s_mode = mode;
        s_used = true;
        pl->resetLevelFromStart();
    }
    static void speed(float value) {
        s_speed = std::clamp(std::round(value * 10.f) / 10.f, .1f, 3.f);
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
        m_panel->setContentSize({220.f, 236.f});
        m_panel->setAnchorPoint({.5f, .5f});
        m_panel->setPosition({win.width / 2, win.height / 2});
        m_panel->setVisible(false);
        this->addChild(m_panel, 3);
        auto bg = CCDrawNode::create();
        m_panel->addChild(bg);
        glass(bg, {0.f, 0.f, 220.f, 236.f}, 18.f, {.05f, .04f, .06f, .72f});
        label(m_panel, "EVERYTHING BOT", {110.f, 221.f}, .45f)->setColor({255, 150, 40});

        button(bg, "Pathfind", 10, 176, 97, [] { begin(Mode::Auto); });
        button(bg, "Windows", 113, 176, 97, [] { begin(Mode::Analyze); });
        button(bg, "Rec", 10, 140, 62, [] { begin(Mode::Record); });
        button(bg, "Play", 79, 140, 62, [] { begin(Mode::Play); });
        button(bg, "Stop", 148, 140, 62, [] {
            if (s_mode == Mode::Record) save(PlayLayer::get()->m_level);
            s_mode = Mode::Off;
        });
        button(bg, "-", 10, 104, 62, [] { speed(s_speed - .1f); });
        button(bg, "1.0x", 79, 104, 62, [] { speed(1.f); });
        m_speed = m_buttons.back().text;
        button(bg, "+", 148, 104, 62, [] { speed(s_speed + .1f); });
        button(bg, "Freeze", 10, 68, 62, [] {
            s_frameMode = !s_frameMode;
            s_steps = 0;
            if (s_frameMode) s_used = true;
        });
        button(bg, "Step", 79, 68, 62, [] { if (s_frameMode) s_steps++; });
        button(bg, "Jump", 148, 68, 62, [] {
            if (!s_frameMode || replaying()) return;
            s_held = !s_held;
            PlayLayer::get()->handleButton(s_held, 1, true);
        });
        m_jump = m_buttons.back().text;
        button(bg, "Noclip", 10, 32, 62, [] {
            s_noclip = !s_noclip;
            if (s_noclip) s_used = true;
        });
        button(bg, "Restart", 79, 32, 62, [] { PlayLayer::get()->resetLevelFromStart(); });
        button(bg, "HUD", 148, 32, 62, [] { s_hud = !s_hud; });
        m_status = label(m_panel, "", {110.f, 16.f}, .25f);

        m_frames = label(this, "", {win.width / 2, win.height - 28.f}, .4f);
        m_info = label(this, "", {win.width - 70.f, 16.f}, .25f);
        m_window = label(this, "", {win.width - 70.f, win.height - 50.f}, .55f);

        m_bubble = CCNode::create();
        auto orb = CCDrawNode::create();
        orb->drawDot({0, 0}, 21.f, {1.f, .55f, .1f, .35f});
        orb->drawDot({0, 0}, 17.f, {.06f, .05f, .08f, .8f});
        orb->drawDot({-6, 7}, 4.f, {1.f, 1.f, 1.f, .3f});
        m_bubble->addChild(orb);
        label(m_bubble, "BOT", {0, 0}, .35f)->setColor({255, 150, 40});
        m_bubble->setPosition({30.f, win.height / 2});
        m_bubble->runAction(CCRepeatForever::create(CCSequence::create(
            CCScaleTo::create(.9f, 1.08f), CCScaleTo::create(.9f, 1.f), nullptr)));
        this->addChild(m_bubble, 4);

        this->setTouchEnabled(true);
        this->scheduleUpdate();
        return true;
    }
    void update(float dt) override {
        auto pl = PlayLayer::get();
        if (!pl) return;
        if (s_restart) {
            s_restart = false;
            if (s_mode == Mode::Auto || s_mode == Mode::Analyze) pl->resetLevelFromStart();
        }
        if (dt > 0) m_fps += (s_speed / dt - m_fps) * .05f;
        int now = static_cast<int>(pl->m_gameState.m_currentProgress);
        m_frames->setString(fmt::format("Frame {}", now).c_str());
        m_speed->setString(fmt::format("{:.1f}x", s_speed).c_str());
        m_jump->setString(s_held ? "Release" : "Jump");
        char const* names[] = {"OFF", "REC", "PLAY", "AUTO", "SCAN"};
        m_status->setString(fmt::format("{} | try {} | {} inputs{}{}", names[static_cast<int>(s_mode)],
            s_attempts, s_inputs.size(), s_frameMode ? " | FROZEN" : "", s_noclip ? " | NOCLIP" : "").c_str());

        bool down = false;
        for (auto& i : s_inputs) if (i.tick <= now) down = i.down;
        m_info->setString(fmt::format("{:.0f} FPS  {}", m_fps, down ? "[HOLD]" : "[ - ]").c_str());

        // window of the latest click reached
        Analyzer::Result const* r = nullptr;
        for (auto& x : s_analyzer.results) if (x.tick <= now + 30) r = &x;
        if (r && s_mode != Mode::Analyze) {
            m_window->setString(r->ok ? fmt::format("{}f  -{} +{}", r->size(), r->early, r->late).c_str() : "desync");
            m_window->setColor(r->size() <= 2 ? ccColor3B{255, 70, 70} :
                r->size() <= 5 ? ccColor3B{255, 200, 40} : ccColor3B{90, 255, 120});
        } else m_window->setString("");
        m_frames->setVisible(s_hud);
        m_info->setVisible(s_hud);
        m_window->setVisible(s_hud);
    }
    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -600, true);
    }
    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        auto scene = CCDirector::get()->getRunningScene();
        if (scene->getChildByType<PauseLayer>(0)) return false;
        auto pos = touch->getLocation();
        if (!m_dragging && ccpDistance(pos, m_bubble->getPosition()) < 24.f) {
            m_dragging = true;
            m_moved = false;
            m_start = pos;
            return true;
        }
        if (!m_panel->isVisible()) return false;
        auto local = m_panel->convertToNodeSpace(pos);
        for (auto& b : m_buttons)
            if (b.rect.containsPoint(local)) {
                b.text->stopAllActions();
                b.text->setScale(.45f);
                b.text->runAction(CCScaleTo::create(.2f, .35f));
                b.fn();
                return true;
            }
        return CCRect{0, 0, 220, 236}.containsPoint(local);
    }
    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto pos = touch->getLocation();
        if (!m_dragging || ccpDistance(touch->getStartLocation(), m_start) > 1.f) return;
        if (ccpDistance(pos, m_start) > 8.f) m_moved = true;
        if (m_moved) m_bubble->setPosition(pos);
    }
    void ccTouchEnded(CCTouch* touch, CCEvent*) override {
        if (!m_dragging || ccpDistance(touch->getStartLocation(), m_start) > 1.f) return;
        m_dragging = false;
        if (m_moved) return;
        m_panel->setVisible(!m_panel->isVisible());
        m_panel->setScale(.7f);
        m_panel->runAction(CCEaseBackOut::create(CCScaleTo::create(.25f, 1.f)));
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
            dt = 1.f / 240.f + .00001f; // margin so one step never rounds to zero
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
        if (s_restart) return;
        if (s_mode == Mode::Analyze && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this
            && static_cast<int>(m_gameState.m_currentProgress) >= s_analyzer.goal) {
            nextTrial(true);
            return;
        }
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
        s_frameMode = s_noclip = s_held = false;
        s_analyzer.results.clear();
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
        if (s_mode == Mode::Analyze && object != m_anticheatSpike) {
            if (!s_restart) nextTrial(false);
            if (s_mode == Mode::Analyze) return;
        }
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
        if (s_mode == Mode::Analyze) {
            nextTrial(true); // reached the end, so this timing survives
            if (s_mode == Mode::Analyze) return;
        }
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


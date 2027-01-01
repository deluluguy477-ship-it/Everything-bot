#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <fstream>
#include <sstream>

#include "search.hpp"

using namespace geode::prelude;

struct Input { int tick; bool down; int button; bool p1; int frame = 0; };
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
// Render/update-frame telemetry for the input-window display. This is not an
// Antic-compatible hitbox-window solver; it measures spacing between recorded
// input transitions using the game's update callback as the frame clock.
static int s_frameCounter = 0;
static int s_lastInputFrame = -1;
static int s_lastWindowFrames = -1;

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
        out << i.tick << ' ' << i.down << ' ' << i.button << ' ' << i.p1 << ' ' << i.frame << '\n';
}
static void load(GJGameLevel* level) {
    s_inputs.clear();
    std::ifstream in(macroPath(level));
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream row(line);
        Input i{};
        if (!(row >> i.tick >> i.down >> i.button >> i.p1)) continue;
        // Older recordings have four columns; newer ones also store the
        // update-frame index used by the input-gap telemetry.
        if (!(row >> i.frame)) i.frame = 0;
        s_inputs.push_back(i);
    }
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
        // Layered translucent shapes create a lightweight glass-like surface.
        d->drawPolygon(v, 4, fill, 1.f, {.68f, .88f, 1.f, .72f});
    }
    void label(CCNode* parent, char const* text, CCPoint pos, float scale) {
        auto l = CCLabelBMFont::create(text, "bigFont.fnt");
        l->setScale(scale);
        l->setPosition(pos);
        l->setColor({222, 241, 255});
        parent->addChild(l, 2);
    }
    void button(CCDrawNode* bg, char const* text, float x, float y, float w, std::function<void()> fn) {
        CCRect r{x, y, w, 30.f};
        box(bg, r, {.22f, .34f, .43f, .30f});
        // A narrow upper highlight gives each control a glass edge.
        CCPoint hi[2] = {{x + 5.f, y + 27.f}, {x + w - 5.f, y + 27.f}};
        bg->drawSegment(hi[0], hi[1], 1.f, {.82f, .94f, 1.f, .42f});
        label(m_panel, text, {x + w / 2, y + 15.f}, .4f);
        m_buttons.push_back({r, fn});
    }
    static void record() {
        auto pl = PlayLayer::get();
        s_mode = Mode::Record;
        s_inputs.clear();
        s_lastInputFrame = s_lastWindowFrames = -1;
        s_frameCounter = 0;
        s_used = true;
        pl->resetLevelFromStart();
    }
    static void play() {
        auto pl = PlayLayer::get();
        if (s_mode == Mode::Record) save(pl->m_level);
        load(pl->m_level);
        s_next = 0;
        s_lastInputFrame = s_lastWindowFrames = -1;
        s_frameCounter = 0;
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
        s_frameCounter = 0;
        s_lastInputFrame = s_lastWindowFrames = -1;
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
        box(bg, {0.f, 0.f, 220.f, 236.f}, {.035f, .075f, .11f, .78f});
        // Inner pane and header sheen make the panel read as layered glass.
        box(bg, {4.f, 4.f, 212.f, 228.f}, {.20f, .36f, .48f, .08f});
        CCPoint headerLine[2] = {{12.f, 207.f}, {208.f, 207.f}};
        bg->drawSegment(headerLine[0], headerLine[1], 1.2f, {.72f, .91f, 1.f, .55f});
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
        m_bubble->drawDot({0, 0}, 22.f, {.55f, .82f, 1.f, .18f});
        m_bubble->drawDot({0, 0}, 19.f, {.18f, .34f, .46f, .78f});
        m_bubble->drawDot({0, 0}, 16.f, {.055f, .12f, .17f, .88f});
        m_bubble->drawSegment({-11.f, 10.f}, {10.f, 10.f}, 1.f, {.9f, .97f, 1.f, .72f});
        label(m_bubble, "BOT", {0, 0}, .35f);
        m_bubble->setPosition({30.f, win.height / 2});
        this->addChild(m_bubble, 2);

        // This value is level progress, not a frame count. Keep the label honest;
        // the requested Antic/NaN-style frame-window analyzer is a separate feature.
        m_frames = CCLabelBMFont::create("Progress: 0%", "bigFont.fnt");
        m_frames->setPosition({win.width / 2, win.height - 28.f});
        m_frames->setScale(.4f);
        m_frames->setColor({205, 235, 255});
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
        auto gap = s_lastWindowFrames < 0 ? std::string("--") : fmt::format("{}f", s_lastWindowFrames);
        m_frames->setString(fmt::format("INPUT GAP: {}", gap).c_str());
        char const* mode = s_mode == Mode::Record ? "REC" : s_mode == Mode::Play ? "PLAY" : s_mode == Mode::Auto ? "AUTO" : "OFF";
        m_status->setString(fmt::format("{}  |  SPEED {:.1f}x  |  TRY {}  |  {} INPUTS{}{}",
            mode, s_speed, s_attempts, s_inputs.size(),
            s_frameMode ? "  |  FROZEN" : "", s_noclip ? "  |  NOCLIP" : "").c_str());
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
        bool isPlayLayer = static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this;
        if (s_frameMode && isPlayLayer) {
            if (s_steps <= 0) return;
            s_steps--;
            dt = 1.f / 240.f;
        }
        if (isPlayLayer) ++s_frameCounter;
        GJBaseGameLayer::update(dt);
    }

    void handleButton(bool down, int button, bool p1) {
        auto pl = PlayLayer::get();
        if (static_cast<GJBaseGameLayer*>(pl) == this) {
            if (replaying() && !s_injecting) return; // ignore taps
            if (s_mode == Mode::Record) {
                if (s_lastInputFrame >= 0) s_lastWindowFrames = s_frameCounter - s_lastInputFrame;
                s_lastInputFrame = s_frameCounter;
                s_inputs.push_back({static_cast<int>(m_gameState.m_currentProgress), down, button, p1, s_frameCounter});
            }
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
        s_frameCounter = 0;
        s_lastInputFrame = s_lastWindowFrames = -1;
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
        s_frameCounter = 0;
        s_lastInputFrame = s_lastWindowFrames = -1;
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
                    s_inputs.push_back({t, down = !down, 1, true, 0});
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
        s_frameMode = false;
        s_steps = 0;
        s_frameCounter = 0;
        s_lastInputFrame = s_lastWindowFrames = -1;
        setPitch(1.f);
        PlayLayer::onQuit();
    }
};


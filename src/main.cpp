#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

using namespace geode::prelude;

static int opt(std::string const& k, int d) { return Mod::get()->getSavedValue<int>(k, d); }
static void put(std::string const& k, int v) { Mod::get()->setSavedValue<int>(k, v); }

// unposted levels have no ID, so use the name
static std::string levelKey(GJGameLevel* l) {
    int id = l->m_levelID.value();
    return id ? std::to_string(id) : "local:" + std::string(l->m_levelName);
}

static ccColor3B const THEMES[5] = {{255,138,30}, {166,108,255}, {37,201,232}, {255,77,109}, {245,197,66}};
static char const* SOUNDS[3] = {"crystal01.ogg", "gold02.ogg", "highscoreGet02.ogg"};
static int s_streak = 0;

static void sound(char const* file) { FMODAudioEngine::sharedEngine()->playEffect(file); }

class $modify(EMPlay, PlayLayer) {
    struct Fields {
        int best = 0;
        bool bestDone = false, targetDone = false;
        float gold = 0.f;
        CCDrawNode* flame = nullptr;
    };
    bool normal() { return !m_isPracticeMode && !m_isTestMode; }

    void setupHasCompleted() {
        s_streak = 0;
        PlayLayer::setupHasCompleted();
        m_fields->best = std::max<int>(m_level->m_normalPercent.value(), opt("best:" + levelKey(m_level), 0));
    }
    void resetLevel() {
        PlayLayer::resetLevel();
        m_fields->bestDone = m_fields->targetDone = false;
    }
    void goldBar() {
        if (!opt("gold", 1) || !m_progressFill) return;
        m_fields->gold = 2.5f;
        m_progressFill->setColor({255, 205, 40});
    }
    void check(int pct) {
        if (!normal()) return;
        auto f = m_fields.self();
        int target = opt("target:" + levelKey(m_level), 0);
        if (target && !f->targetDone && pct >= target) {
            f->targetDone = true;
            s_streak++;
            if (opt("targetOn", 1)) { sound("achievement_01.ogg"); goldBar(); }
        }
        if (f->best > 0 && !f->bestDone && pct > f->best) {
            f->bestDone = true;
            if (opt("bestOn", 1)) { sound(SOUNDS[opt("sound", 0) % 3]); goldBar(); }
        }
    }
    void remember(int pct) {
        if (!normal() || pct <= m_fields->best) return;
        m_fields->best = pct;
        put("best:" + levelKey(m_level), pct);
    }
    void drawFlame() {
        auto f = m_fields.self();
        if (!m_player1 || !m_player1->getParent()) return;
        if (!f->flame) {
            f->flame = CCDrawNode::create();
            m_player1->getParent()->addChild(f->flame, m_player1->getZOrder() - 1);
        }
        f->flame->clear();
        if (!opt("flame", 1) || s_streak < 1 || m_player1->m_isDead) return;
        float size = 7.f + std::min(s_streak, 8) * 1.5f;
        float flicker = 1.f + CCRANDOM_0_1() * .25f;
        auto p = m_player1->getPosition();
        for (int i = 0; i < 4; i++) {
            CCPoint at{p.x - i * size * .7f, p.y + i * 1.5f * flicker};
            f->flame->drawDot(at, size * (1.f - i * .2f) * flicker, {1.f, .25f + i * .1f, 0.f, .55f - i * .1f});
        }
        f->flame->drawDot(p, size * .6f, {1.f, .85f, .2f, .6f});
    }
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (m_player1 && !m_player1->m_isDead) check(this->getCurrentPercentInt());
        if (m_fields->gold > 0.f) {
            m_fields->gold -= dt;
            if (m_fields->gold <= 0.f && m_progressFill) m_progressFill->setColor({255, 255, 255});
        }
        drawFlame();
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (object != m_anticheatSpike && player && !player->m_isDead) {
            if (normal() && !m_fields->targetDone) s_streak = 0;
            remember(this->getCurrentPercentInt());
        }
        PlayLayer::destroyPlayer(player, object);
    }
    void levelComplete() {
        check(100);
        remember(100);
        PlayLayer::levelComplete();
    }
};

// floating bubble + menu, only inside the pause menu
class EverythingUI : public CCLayer {
    struct Hit { CCRect rect; std::function<void()> fn; };
    std::vector<Hit> m_hits;
    CCNode* m_panel = nullptr;
    CCNode* m_bubble = nullptr;
    CCPoint m_start;
    int m_tab = 0;
    bool m_drag = false, m_moved = false;

    static ccColor4F tint(float a) {
        auto c = THEMES[opt("theme", 0) % 5];
        return {c.r / 255.f, c.g / 255.f, c.b / 255.f, a};
    }
    static void rounded(CCDrawNode* d, CCRect r, float rad, ccColor4F fill, ccColor4F edge) {
        std::vector<CCPoint> v;
        CCPoint c[4] = {{r.getMaxX() - rad, r.getMaxY() - rad}, {r.getMinX() + rad, r.getMaxY() - rad},
                        {r.getMinX() + rad, r.getMinY() + rad}, {r.getMaxX() - rad, r.getMinY() + rad}};
        for (int q = 0; q < 4; q++)
            for (int i = 0; i <= 6; i++) {
                float a = (q + i / 6.f) * 1.5707963f;
                v.push_back({c[q].x + rad * std::cos(a), c[q].y + rad * std::sin(a)});
            }
        d->drawPolygon(v.data(), v.size(), fill, .7f, edge);
    }
    void text(std::string const& s, float x, float y, float scale) {
        auto l = CCLabelBMFont::create(s.c_str(), "bigFont.fnt");
        l->setPosition({x, y});
        l->setScale(scale);
        m_panel->addChild(l, 2);
    }
    void button(CCDrawNode* d, std::string const& s, CCRect r, bool on, std::function<void()> fn) {
        rounded(d, {r.origin.x + 1, r.origin.y - 3, r.size.width, r.size.height}, 9.f, {0, 0, 0, .35f}, {0, 0, 0, 0});
        rounded(d, r, 9.f, on ? tint(.85f) : ccColor4F{.2f, .18f, .23f, .95f}, tint(.8f));
        d->drawSegment({r.getMinX() + 9, r.getMaxY() - 3}, {r.getMaxX() - 9, r.getMaxY() - 3}, 1.f, {1, 1, 1, .25f});
        text(s, r.getMidX(), r.getMidY(), .35f);
        m_hits.push_back({r, fn});
    }
    void toggle(CCDrawNode* d, char const* name, char const* key, float y) {
        bool on = opt(key, 1);
        button(d, fmt::format("{}: {}", name, on ? "ON" : "OFF"), {20, y, 240, 28}, on,
               [this, key, on] { put(key, !on); build(); });
    }
    void build() {
        m_hits.clear();
        m_panel->removeAllChildren();
        auto d = CCDrawNode::create();
        m_panel->addChild(d);
        float alpha = opt("alpha", 90) / 100.f;
        rounded(d, {0, 0, 280, 250}, 20.f, {.07f, .05f, .09f, alpha}, tint(1.f));
        rounded(d, {6, 190, 268, 54}, 16.f, tint(.16f), {0, 0, 0, 0});
        text("EVERYTHING MOD", 140, 230, .5f);
        char const* tabs[3] = {"Cheer", "Style", "Bot"};
        for (int i = 0; i < 3; i++)
            button(d, tabs[i], {20.f + i * 82, 192, 76, 24}, m_tab == i, [this, i] { m_tab = i; build(); });

        auto pl = PlayLayer::get();
        if (m_tab == 0 && pl) {
            auto key = "target:" + levelKey(pl->m_level);
            int target = opt(key, 0);
            int best = std::max<int>(pl->m_level->m_normalPercent.value(), opt("best:" + levelKey(pl->m_level), 0));
            text(fmt::format("Best {}%   Target {}", best, target ? fmt::format("{}%", target) : "off"), 140, 174, .4f);
            int steps[4] = {-5, -1, 1, 5};
            for (int i = 0; i < 4; i++) {
                int s = steps[i];
                button(d, fmt::format("{:+}", s), {20.f + i * 61, 134, 55, 26}, false,
                       [this, key, target, s] { put(key, std::clamp(target + s, 0, 100)); build(); });
            }
            toggle(d, "Target cheer", "targetOn", 100);
            toggle(d, "Best cheer", "bestOn", 68);
            button(d, fmt::format("Best sound {}", opt("sound", 0) + 1), {20, 36, 240, 28}, false, [this] {
                put("sound", (opt("sound", 0) + 1) % 3);
                sound(SOUNDS[opt("sound", 0)]);
                build();
            });
            toggle(d, "Gold bar", "gold", 4);
        } else if (m_tab == 1) {
            text("Theme color", 140, 174, .4f);
            char const* names[5] = {"Orange", "Purple", "Cyan", "Red", "Gold"};
            button(d, names[opt("theme", 0) % 5], {20, 134, 240, 28}, true,
                   [this] { put("theme", (opt("theme", 0) + 1) % 5); build(); refreshBubble(); });
            button(d, fmt::format("Panel solid {}%", opt("alpha", 90)), {20, 100, 240, 28}, false,
                   [this] { put("alpha", opt("alpha", 90) >= 100 ? 50 : opt("alpha", 90) + 10); build(); });
            button(d, fmt::format("Menu size {}%", opt("size", 100)), {20, 68, 240, 28}, false, [this] {
                put("size", opt("size", 100) >= 110 ? 80 : opt("size", 100) + 10);
                m_panel->setScale(opt("size", 100) / 100.f);
                build();
            });
            toggle(d, "Streak flame", "flame", 36);
        } else {
            text("Bot: IN PROGRESS", 140, 160, .5f);
            bool on = opt("bot", 0);
            button(d, on ? "Bot: ON" : "Bot: OFF", {70, 110, 140, 32}, on, [this, on] {
                put("bot", !on);
                Notification::create("The bot arrives in a later update", NotificationIcon::Info)->show();
                build();
            });
        }
    }
    void refreshBubble() {
        m_bubble->removeAllChildren();
        auto d = CCDrawNode::create();
        d->drawDot({2, -3}, 22.f, {0, 0, 0, .35f});
        d->drawDot({0, 0}, 22.f, tint(1.f));
        d->drawDot({0, 0}, 17.f, {.08f, .06f, .1f, 1.f});
        d->drawDot({-7, 8}, 4.f, {1, 1, 1, .35f});
        m_bubble->addChild(d);
        auto l = CCLabelBMFont::create("EM", "bigFont.fnt");
        l->setScale(.45f);
        m_bubble->addChild(l);
    }

public:
    static EverythingUI* create() {
        auto ret = new EverythingUI();
        if (ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
    bool init() override {
        if (!CCLayer::init()) return false;
        auto win = CCDirector::get()->getWinSize();
        m_panel = CCNode::create();
        m_panel->setContentSize({280, 250});
        m_panel->setAnchorPoint({.5f, .5f});
        m_panel->setPosition({win.width / 2, win.height / 2});
        m_panel->setVisible(false);
        this->addChild(m_panel);
        m_bubble = CCNode::create();
        m_bubble->setPosition({float(opt("bx", 40)), float(opt("by", 60))});
        this->addChild(m_bubble, 2);
        refreshBubble();
        this->setTouchEnabled(true);
        return true;
    }
    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -600, true);
    }
    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        auto pos = touch->getLocation();
        if (ccpDistance(pos, m_bubble->getPosition()) < 26.f) {
            m_drag = true;
            m_moved = false;
            m_start = pos;
            return true;
        }
        if (!m_panel->isVisible()) return false;
        auto local = m_panel->convertToNodeSpace(pos);
        for (auto& h : m_hits)
            if (h.rect.containsPoint(local)) {
                auto fn = h.fn; // build() replaces the list
                fn();
                break;
            }
        return true; // block the pause buttons behind the menu
    }
    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_drag) return;
        auto pos = touch->getLocation();
        if (ccpDistance(pos, m_start) > 8.f) m_moved = true;
        if (m_moved) m_bubble->setPosition(pos);
    }
    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (!m_drag) return;
        m_drag = false;
        if (m_moved) {
            put("bx", int(m_bubble->getPositionX()));
            put("by", int(m_bubble->getPositionY()));
            return;
        }
        m_panel->setVisible(!m_panel->isVisible());
        if (!m_panel->isVisible()) return;
        build();
        float size = opt("size", 100) / 100.f;
        m_panel->setScale(size * .7f);
        m_panel->runAction(CCEaseBackOut::create(CCScaleTo::create(.25f, size)));
    }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_drag = false; }
};

class $modify(PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        this->addChild(EverythingUI::create(), 100);
    }
};

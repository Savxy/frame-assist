#include <Geode/Geode.hpp>
#include <Geode/modify/CCTouchDispatcher.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <map>
#include <sstream>

using namespace geode::prelude;

struct Click {
    int tick;
    int button;
    bool down;
    bool p1;
};

struct State {
    std::vector<Click> clicks;
    std::string mode = "Apagado";
    std::string key;
    size_t next = 0;
    int tick = 0;
    int resume = 0;
    bool idle = true;
    bool inStep = false;
    bool injecting = false;
    bool frozen = false;
    double slow = 0;
    std::chrono::steady_clock::time_point tap{};
};

static State st;

static bool isActive(GJBaseGameLayer* layer) {
    return !st.idle && st.mode != "Apagado" && layer == PlayLayer::get();
}

static void saveMacro() {
    auto data = std::to_string(st.resume);
    for (auto const& c : st.clicks)
        data += fmt::format(";{} {} {:d} {:d}", c.tick, c.button, c.down, c.p1);

    Mod::get()->setSavedValue<std::string>(st.key, data);
}

static void loadMacro() {
    st.clicks.clear();
    st.resume = 0;

    std::istringstream in(
        Mod::get()->getSavedValue<std::string>(st.key)
    );

    if (!(in >> st.resume))
        return;

    char sep;
    Click c;

    while (in >> sep >> c.tick >> c.button >> c.down >> c.p1)
        st.clicks.push_back(c);
}

static void trimMacro() {
    std::erase_if(st.clicks, [](Click const& c) {
        return c.tick >= st.resume;
    });
}

// Congela también el audio para que la música no se desfase al esperar
static void setFrozen(bool value) {
    if (st.frozen == value)
        return;

    st.frozen = value;

    FMOD::ChannelGroup* master = nullptr;
    FMODAudioEngine::sharedEngine()->m_system->getMasterChannelGroup(&master);

    if (master)
        master->setPaused(value);
}

static void inject(GJBaseGameLayer* layer, Click const& c) {
    st.injecting = true;
    layer->handleButton(c.down, c.button, c.p1);
    st.injecting = false;
}

static void handOver(GJBaseGameLayer* layer) {
    std::map<std::pair<int, bool>, bool> held;

    for (auto const& c : st.clicks)
        held[{c.button, c.p1}] = c.down;

    for (auto const& [k, down] : held) {
        if (!down)
            continue;

        Click c{st.tick, k.first, false, k.second};
        inject(layer, c);
        st.clicks.push_back(c);
    }

    Notification::create("Tu turno!")->show();
}

static int nextJumpTick() {
    for (size_t i = st.next; i < st.clicks.size(); i++) {
        auto const& c = st.clicks[i];

        if (c.tick >= st.resume)
            break;

        if (c.down && c.button == 1 && c.tick > st.tick)
            return c.tick;
    }

    return 0;
}

static bool hasTap() {
    auto window = std::chrono::milliseconds(
        Mod::get()->getSettingValue<int64_t>("early-ms")
    );

    return std::chrono::steady_clock::now() - st.tap <= window;
}

class $modify(FAGame, GJBaseGameLayer) {
    void update(float dt) {
        bool wait = false;

        if (isActive(this)) {
            if (st.mode == "Asistido") {
                int gate = nextJumpTick();
                wait = gate && gate - st.tick <= 1 && !hasTap();
            }

            if (st.mode == "Grabar" && st.tick >= st.resume) {
                // Solo avanzar cuando haya al menos un tick completo
                st.slow += dt * Mod::get()->getSettingValue<double>("speed");

                if (st.slow < 1.0 / 240.0)
                    return;

                dt = static_cast<float>(st.slow);
                st.slow = 0;
            }
        }

        setFrozen(wait);

        if (!wait)
            GJBaseGameLayer::update(dt);
    }

    double getModifiedDelta(float dt) {
        double result = GJBaseGameLayer::getModifiedDelta(dt);

        if (!isActive(this) || st.mode != "Asistido")
            return result;

        int gate = nextJumpTick();

        if (!gate)
            return result;

        // Sin toque: no pasar del tick anterior al click
        int allowed = gate - st.tick - (hasTap() ? 0 : 1);
        double step = std::max(m_gameState.m_timeWarp, 1.f) / 240.0;

        return std::min(result, std::max(allowed, 1) * step);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!isActive(this) || isHalfTick || dt <= 0.f)
            return GJBaseGameLayer::processCommands(
                dt, isHalfTick, isLastTick
            );

        st.tick++;

        while (st.next < st.clicks.size() &&
               st.clicks[st.next].tick <= st.tick) {

            Click c = st.clicks[st.next++];

            if (c.tick != st.tick || c.tick >= st.resume)
                continue;

            inject(this, c);

            if (c.down && c.button == 1)
                st.tap = {};
        }

        if (st.mode == "Grabar" && st.tick == st.resume)
            handOver(this);

        st.inStep = true;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        st.inStep = false;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (!st.injecting && isActive(this)) {
            int at = st.inStep ? st.tick : st.tick + 1;

            if (at < st.resume)
                return;

            if (st.mode == "Grabar")
                st.clicks.push_back({at, button, down, isPlayer1});
        }

        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

class $modify(FAPlay, PlayLayer) {
    // CORREGIDO: Geode para GD 2.2091 utiliza dos argumentos.
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        st.idle = true;
        st.mode = "Apagado";

        st.key = fmt::format(
            "macro-{}-{}",
            level->m_levelID.value(),
            level->m_levelName
        );

        loadMacro();

        if (Mod::get()->getSettingValue<bool>("reset")) {
            st.clicks.clear();
            st.resume = 0;
            saveMacro();
            Mod::get()->setSettingValue<bool>("reset", false);
        }

        // CORREGIDO: llamada con los dos argumentos correctos.
        return PlayLayer::init(level, dontCreateObjects);
    }

    void resetLevel() {
        st.idle = true;
        setFrozen(false);

        PlayLayer::resetLevel();

        st.mode = m_isPracticeMode
            ? std::string("Apagado")
            : Mod::get()->getSettingValue<std::string>("mode");

        if (st.mode == "Grabar")
            trimMacro();

        st.next = 0;
        st.tick = 0;
        st.tap = {};
        st.slow = 0;
        st.idle = false;

        if (st.mode != "Apagado")
            m_isTestMode = true; // Safe mode: no guarda récords

        if ((st.mode == "Asistido" || st.mode == "Auto") &&
            st.clicks.empty()) {
            Notification::create(
                "Primero usa el modo Grabar"
            )->show();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);

        if (st.idle || object == m_anticheatSpike || !player->m_isDead)
            return;

        st.idle = true;
        setFrozen(false);

        if (st.mode == "Grabar") {
            auto back = Mod::get()->getSettingValue<double>("rewind-s");

            st.resume = std::max(
                0,
                st.tick - static_cast<int>(back * 240)
            );

            trimMacro();
            saveMacro();
        }
    }

    void levelComplete() {
        if (st.mode != "Apagado")
            m_isTestMode = true;

        if (st.mode == "Grabar" && !st.idle) {
            st.resume = INT_MAX;
            saveMacro();
        }

        st.idle = true;
        setFrozen(false);

        PlayLayer::levelComplete();
    }

    void pauseGame(bool unfocused) {
        setFrozen(false);
        PlayLayer::pauseGame(unfocused);
    }

    void onQuit() {
        if (st.mode == "Grabar")
            saveMacro();

        st.idle = true;
        setFrozen(false);

        PlayLayer::onQuit();
    }
};

// Detecta toques aunque el juego esté congelado
class $modify(FATouch, CCTouchDispatcher) {
    void touches(CCSet* items, CCEvent* event, unsigned int type) {
        if (type == 0 && !st.idle)
            st.tap = std::chrono::steady_clock::now();

        CCTouchDispatcher::touches(items, event, type);
    }
};

class $modify(FAPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto mode = Mod::get()->getSettingValue<std::string>("mode");
        auto sprite = ButtonSprite::create(mode.c_str());

        sprite->setScale(0.6f);

        auto button = CCMenuItemSpriteExtra::create(
            sprite,
            this,
            menu_selector(FAPause::onAssistMode)
        );

        auto menu = CCMenu::create();
        menu->addChild(button);
        menu->setPosition({55.f, 22.f});

        this->addChild(menu, 20);
    }

    void onAssistMode(CCObject*) {
        std::array<std::string, 4> modes{
            "Apagado",
            "Grabar",
            "Asistido",
            "Auto"
        };

        auto current = Mod::get()->getSettingValue<std::string>("mode");
        auto it = std::find(modes.begin(), modes.end(), current);

        auto chosen = it == modes.end()
            ? modes[0]
            : modes[(it - modes.begin() + 1) % 4];

        Mod::get()->setSettingValue<std::string>("mode", chosen);

        Notification::create(
            "Modo: " + chosen + " (reinicia el nivel)"
        )->show();
    }
};

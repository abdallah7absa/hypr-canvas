// hypr-canvas entry point: lifecycle, config values, events, Lua functions and the
// `hyprctl canvas ...` command.
#include "globals.hpp"

#include <sstream>

using namespace hc;

namespace hc {
    void effectsInit();
    void effectsDestroy();
    void audioInit();
    void audioDestroy();
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

namespace {
    std::vector<CHyprSignalListener> s_listeners;
    SP<IPC::Socket1::SCommand>       s_cmd;

    struct SCfgValues {
        SP<Config::Values::CFloatValue>  gridSpacing, dotRadius, lightRadius, lightStrength, minZoom, maxZoom, snapDistance, snapGap, volume;
        SP<Config::Values::CBoolValue>   flyOnClick, swipePan, terminateConfirm, sound, followFocus;
        SP<Config::Values::CStringValue> claudeCmd;
    } V;

    void readConfig() {
        auto f = [](const SP<Config::Values::CFloatValue>& v, double& out) {
            if (v)
                out = v->value();
        };
        auto b = [](const SP<Config::Values::CBoolValue>& v, bool& out) {
            if (v)
                out = v->value();
        };
        f(V.gridSpacing, cfg.gridSpacing);
        f(V.dotRadius, cfg.dotRadius);
        f(V.lightRadius, cfg.lightRadius);
        f(V.lightStrength, cfg.lightStrength);
        f(V.minZoom, cfg.minZoom);
        f(V.maxZoom, cfg.maxZoom);
        f(V.snapDistance, cfg.snapDistance);
        f(V.snapGap, cfg.snapGap);
        f(V.volume, cfg.volume);
        b(V.flyOnClick, cfg.flyOnClick);
        b(V.swipePan, cfg.swipePan);
        b(V.terminateConfirm, cfg.terminateConfirm);
        b(V.sound, cfg.sound);
        b(V.followFocus, cfg.followFocus);
        if (V.claudeCmd)
            cfg.claudeCmd = V.claudeCmd->value();
        cfg.gridSpacing = std::clamp(cfg.gridSpacing, 8.0, 200.0);
        cfg.minZoom     = std::clamp(cfg.minZoom, 0.01, 1.0);
        cfg.maxZoom     = std::clamp(cfg.maxZoom, 1.0, 8.0);
    }

    template <typename T, typename D>
    SP<T> addValue(const char* name, const char* desc, D def) {
        auto v = makeShared<T>(name, desc, def);
        if (!HyprlandAPI::addConfigValueV2(PHANDLE, v))
            log(std::string("config value failed: ") + name);
        return v;
    }

    PHLWORKSPACE targetWorkspace() {
        PHLMONITOR m = State::monitorState()->query().vec(g->cursor).run();
        if (!m)
            m = Desktop::focusState()->monitor();
        if (!m)
            return nullptr;
        if (m->m_activeSpecialWorkspace)
            return nullptr;
        return m->m_activeWorkspace;
    }

    SCanvas* targetCanvas(bool mustBeActive = true) {
        auto ws = targetWorkspace();
        if (!ws)
            return nullptr;
        auto c = canvasFor(ws);
        if (!c || (mustBeActive && !c->active))
            return nullptr;
        return c;
    }

    std::string stateJson() {
        std::ostringstream o;
        o << "{\"canvases\":[";
        bool first = true;
        for (auto& c : g->canvases) {
            if (!first)
                o << ",";
            first = false;
            o << "{\"ws\":\"" << c->wsName << "\",\"active\":" << (c->active ? "true" : "false") << ",\"zoom\":" << c->zoom << ",\"cam\":[" << c->cam.x << "," << c->cam.y
              << "],\"overview\":" << (c->overview ? "true" : "false") << ",\"transition\":" << c->transition << ",\"windows\":[";
            bool fw = true;
            for (auto& cw : c->wins) {
                auto w = cw.w.lock();
                if (!w)
                    continue;
                if (!fw)
                    o << ",";
                fw          = false;
                const auto b = canvasBoxOf(c.get(), w);
                o << "{\"title\":\"" << w->metadata().title().substr(0, 40) << "\",\"box\":[" << b.x << "," << b.y << "," << b.w << "," << b.h << "],\"kill\":" << cw.kill
                  << "}";
            }
            o << "]}";
        }
        o << "],\"cursor\":[" << g->cursor.x << "," << g->cursor.y << "],\"wb\":" << (wbActive() ? "true" : "false") << ",\"sel\":" << g_sel.state
          << ",\"terminate\":" << (terminateActive() ? "true" : "false") << "}";
        return o.str();
    }
}

namespace hc {
    // run a named command; shared by hyprctl and the Lua functions
    std::string runCommand(const std::string& raw) {
        if (!g)
            return "not loaded";
        std::istringstream in(raw);
        std::string        cmd;
        in >> cmd;
        if (cmd == "canvas")
            in >> cmd;

        if (cmd == "toggle" || cmd == "on" || cmd == "off") {
            auto ws = targetWorkspace();
            if (!ws)
                return "no workspace";
            std::optional<bool> want;
            if (cmd == "on")
                want = true;
            else if (cmd == "off")
                want = false;
            canvasToggle(ws, want);
            return "ok";
        }
        if (cmd == "fit" || cmd == "overview") {
            auto c = targetCanvas();
            if (!c)
                return "not a canvas";
            canvasFit(c, true);
            return "ok";
        }
        if (cmd == "zoom_in" || cmd == "zoom_out" || cmd == "zoom_reset" || cmd == "zoom") {
            auto c = targetCanvas();
            if (!c)
                return "not a canvas";
            const auto m = canvasMonitor(c);
            const Vector2D anchor = m && m->logicalBox().containsPoint(g->cursor) ? g->cursor : monCenter(m);
            if (cmd == "zoom_in")
                canvasZoomAt(c, anchor, 1.35, true);
            else if (cmd == "zoom_out")
                canvasZoomAt(c, anchor, 1.0 / 1.35, true);
            else if (cmd == "zoom_reset") {
                c->overview = false;
                canvasSetZoom(c, 1.0, anchor, true);
            } else {
                double z = 1.0;
                in >> z;
                canvasSetZoom(c, z, anchor, true);
            }
            return "ok";
        }
        if (cmd == "whiteboard" || cmd == "wb") {
            auto c = targetCanvas();
            if (!c) {
                notify("The whiteboard lives on the canvas: switch this workspace to canvas mode first (Super+E)");
                return "not a canvas";
            }
            wbToggle(c);
            return "ok";
        }
        if (cmd == "select") {
            selectBegin();
            return "ok";
        }
        if (cmd == "terminate" || cmd == "kill" || cmd == "closeall") {
            auto c = targetCanvas();
            if (!c) {
                notify("Killing mode works on the canvas: switch this workspace to canvas mode first (Super+E)");
                return "not a canvas";
            }
            terminateArm(c);
            return "ok";
        }
        if (cmd == "fly") {
            auto c = targetCanvas();
            if (!c)
                return "not a canvas";
            double x = 0, y = 0, z = 1;
            in >> x >> y >> z;
            canvasFlyTo(c, {x, y}, z);
            return "ok";
        }
        if (cmd == "pan") {
            auto c = targetCanvas();
            if (!c)
                return "not a canvas";
            double x = 0, y = 0;
            in >> x >> y;
            canvasPanBy(c, {x, y});
            return "ok";
        }
        if (cmd == "theme") {
            themeLoad(true);
            return theme.name;
        }
        if (cmd == "sound") {
            std::string mode = "toggle";
            in >> mode;
            audioSetMode(mode);
            return cfg.sound ? "sound on" : "sound off";
        }
        if (cmd == "state")
            return stateJson();
        return "unknown command. try: toggle on off fit zoom_in zoom_out zoom_reset zoom <z> whiteboard select terminate fly <x> <y> <z> pan <dx> <dy> sound theme state";
    }
}

static int luaRun(lua_State* L, const char* cmd) {
    std::string c = cmd;
    if (lua_gettop(L) >= 1 && lua_isstring(L, 1)) {
        c += " ";
        c += lua_tostring(L, 1);
    }
    runCommand(c);
    return 0;
}
static int luaToggle(lua_State* L) {
    return luaRun(L, "toggle");
}
static int luaFit(lua_State* L) {
    return luaRun(L, "fit");
}
static int luaZoomIn(lua_State* L) {
    return luaRun(L, "zoom_in");
}
static int luaZoomOut(lua_State* L) {
    return luaRun(L, "zoom_out");
}
static int luaZoomReset(lua_State* L) {
    return luaRun(L, "zoom_reset");
}
static int luaWhiteboard(lua_State* L) {
    return luaRun(L, "whiteboard");
}
static int luaSelect(lua_State* L) {
    return luaRun(L, "select");
}
static int luaTerminate(lua_State* L) {
    return luaRun(L, "terminate");
}
static int luaCmd(lua_State* L) {
    const char* s = lua_gettop(L) >= 1 && lua_isstring(L, 1) ? lua_tostring(L, 1) : "";
    const auto  r = runCommand(s);
    lua_pushstring(L, r.c_str());
    return 1;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != std::string{__hyprland_api_get_client_hash()}) {
        HyprlandAPI::addNotification(handle, "[hypr-canvas] built for a different Hyprland version: rebuild it (run load.sh, or hyprpm update)", CHyprColor{1.0, 0.3, 0.3, 1.0},
                                     8000);
        throw std::runtime_error("hypr-canvas: version mismatch");
    }

    g = new SState();
    log("---- hypr-canvas loading");
    themeLoad(true);
    mainQueueInit();

    V.gridSpacing   = addValue<Config::Values::CFloatValue>("plugin:canvas:grid_spacing", "dot spacing in px at 100% zoom", 26.0);
    V.dotRadius     = addValue<Config::Values::CFloatValue>("plugin:canvas:dot_radius", "dot radius in px", 1.15);
    V.lightRadius   = addValue<Config::Values::CFloatValue>("plugin:canvas:light_radius", "cursor light radius in px", 300.0);
    V.lightStrength = addValue<Config::Values::CFloatValue>("plugin:canvas:light_strength", "cursor light strength", 1.0);
    V.minZoom       = addValue<Config::Values::CFloatValue>("plugin:canvas:min_zoom", "smallest zoom", 0.04);
    V.maxZoom       = addValue<Config::Values::CFloatValue>("plugin:canvas:max_zoom", "largest zoom", 3.0);
    V.snapDistance  = addValue<Config::Values::CFloatValue>("plugin:canvas:snap_distance", "snap distance in screen px", 12.0);
    V.snapGap       = addValue<Config::Values::CFloatValue>("plugin:canvas:snap_gap", "gap kept when snapping next to a window", 16.0);
    V.volume        = addValue<Config::Values::CFloatValue>("plugin:canvas:volume", "sound volume 0-1", 0.55);
    V.flyOnClick    = addValue<Config::Values::CBoolValue>("plugin:canvas:fly_on_click", "clicking a window while zoomed out flies to it", true);
    V.swipePan      = addValue<Config::Values::CBoolValue>("plugin:canvas:swipe_pan", "3-finger swipe pans while zoomed out", true);
    V.terminateConfirm   = addValue<Config::Values::CBoolValue>("plugin:canvas:terminate_confirm", "close-all needs a second press", true);
    V.sound         = addValue<Config::Values::CBoolValue>("plugin:canvas:sound", "play sounds", true);
    V.followFocus   = addValue<Config::Values::CBoolValue>("plugin:canvas:follow_focus", "pan to windows focused from the keyboard", true);
    V.claudeCmd     = addValue<Config::Values::CStringValue>("plugin:canvas:claude_command", "command used to start Claude Code", std::string{"claude"});

    renderInit();
    inputInit();
    effectsInit();
    audioInit();
    wbInit();

    auto& ev = Event::bus()->m_events;
    s_listeners.push_back(ev.window.openEarly.listen([](PHLWINDOW w) { canvasOnWindowOpenEarly(w); }));
    s_listeners.push_back(ev.window.open.listen([](PHLWINDOW w) { canvasOnWindowOpen(w); }));
    s_listeners.push_back(ev.window.close.listen([](PHLWINDOW w) { canvasOnWindowClose(w); }));
    s_listeners.push_back(ev.window.destroy.listen([](PHLWINDOWREF w) {
        if (!g)
            return;
        for (auto& c : g->canvases)
            c->prune();
    }));
    s_listeners.push_back(ev.window.active.listen([](PHLWINDOW w, Desktop::eFocusReason r) {
        if (r & Desktop::FOCUS_REASON_CLICK)
            return;
        canvasOnFocus(w);
    }));
    s_listeners.push_back(ev.window.moveToWorkspace.listen([](PHLWINDOW w, PHLWORKSPACE ws) { canvasOnWindowMoveToWorkspace(w, ws); }));
    s_listeners.push_back(ev.config.reloaded.listen([] {
        readConfig();
        themeLoad(true);
    }));
    s_listeners.push_back(ev.workspace.active.listen([](PHLWORKSPACE ws) {
        canvasRebindWorkspace(ws); // a recreated workspace gets its canvas back
        // leaving a canvas: drop transient modes
        if (g_sel.state)
            selectCancel();
        inputClearHover();
    }));
    s_listeners.push_back(g_layoutManager->dragController()->m_events.motion.listen([] { canvasOnDragMotion(); }));
    s_listeners.push_back(g_layoutManager->dragController()->m_events.ended.listen([] { canvasOnDragEnd(); }));

    HyprlandAPI::addLuaFunction(handle, "canvas", "toggle", luaToggle);
    HyprlandAPI::addLuaFunction(handle, "canvas", "fit", luaFit);
    HyprlandAPI::addLuaFunction(handle, "canvas", "zoom_in", luaZoomIn);
    HyprlandAPI::addLuaFunction(handle, "canvas", "zoom_out", luaZoomOut);
    HyprlandAPI::addLuaFunction(handle, "canvas", "zoom_reset", luaZoomReset);
    HyprlandAPI::addLuaFunction(handle, "canvas", "whiteboard", luaWhiteboard);
    HyprlandAPI::addLuaFunction(handle, "canvas", "select", luaSelect);
    HyprlandAPI::addLuaFunction(handle, "canvas", "terminate", luaTerminate);
    HyprlandAPI::addLuaFunction(handle, "canvas", "cmd", luaCmd);

    s_cmd = HyprlandAPI::registerHyprCtlCommand(handle, {"canvas", IPC::Socket1::COMMAND_MATCH_PREFIX, [](const IPC::Socket1::SRequest& req) {
                                                             return IPC::Socket1::SResponse{runCommand(req.command)};
                                                         }});

    HyprlandAPI::reloadConfig();
    readConfig();
    log("loaded");
    return {"hypr-canvas", "Infinite canvas with a lit dot grid, whiteboard, region actions and a killing mode", "abdallah7absa", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    if (!g)
        return;
    log("unloading");
    audioStopAll();
    selectCancel();
    wbDestroy();
    uiDestroy();
    effectsDestroy();
    audioDestroy();
    inputDestroy();
    canvasCleanupAll();
    g->unloading = true;
    removeAllTransformers();
    renderDestroy();
    s_listeners.clear();
    if (s_cmd) {
        HyprlandAPI::unregisterHyprCtlCommand(PHANDLE, s_cmd);
        s_cmd.reset();
    }
    glDestroy();
    waitWorkers(3.0); // screenshot / synthesis threads must leave our code before we're unmapped
    mainQueueDestroy();
    for (auto& m : State::monitorState()->monitors())
        g_pHyprRenderer->damageMonitor(m);
    delete g;
    g = nullptr;
}

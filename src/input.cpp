// Input routing: navigation (pan, zoom, inertia, pinch), window interaction while zoomed,
// region selection, and dispatch to the whiteboard and UI layers.
#include "globals.hpp"

namespace hc {

    // ------------------------------------------------------------------ helpers
    uint32_t mods() {
        if (!g_pInputManager)
            return 0;
        return sc<uint32_t>(sc<uint8_t>(g_pInputManager->getModsFromAllKBs()));
    }

    static std::string s_cursorShape;
    void setCursorShape(const std::string& name) {
        if (name == s_cursorShape)
            return;
        s_cursorShape = name;
        if (name.empty())
            Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
        else
            Pointer::Cursor::overrideController->setOverride(name, Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
    }
    void clearCursorShape() {
        setCursorShape("");
    }

    static PHLMONITOR monitorAt(const Vector2D& p) {
        return State::monitorState()->query().vec(p).run();
    }

    // a layer surface (bar, launcher, notifications) is under the cursor
    bool pointerOverLayer(const Vector2D& p);
    static bool overLayer(const Vector2D& p) {
        return pointerOverLayer(p);
    }
    bool pointerOverLayer(const Vector2D& p) {
        const auto m = monitorAt(p);
        if (!m)
            return false;
        Vector2D coords;
        PHLLS    found;
        for (int l : {3, 2}) {
            if (Desktop::viewState()->hitTest().layerSurfaceAt(p, &m->m_layerSurfaceLayers[l], &coords, &found))
                return true;
        }
        return false;
    }

    // topmost canvas window whose *visual* (zoomed) box contains p
    static PHLWINDOW windowAtScreen(SCanvas* c, const Vector2D& p, int* edges = nullptr) {
        const auto& all = Desktop::windowState()->windows();
        for (auto it = all.rbegin(); it != all.rend(); ++it) {
            const auto& w = *it;
            SCanvas*    wc = nullptr;
            if (!isCanvasWindow(w, &wc) || wc != c)
                continue;
            if (auto cw = c->find(w); cw && cw->kill)
                continue;
            const CBox sb   = screenBoxOfCanvas(c, canvasBoxOf(c, w));
            const double m  = 7.0;
            if (!sb.copy().expand(m).containsPoint(p))
                continue;
            if (edges) {
                *edges = 0;
                if (p.x < sb.x + m)
                    *edges |= Layout::CORNER_LEFT;
                else if (p.x > sb.x + sb.w - m)
                    *edges |= Layout::CORNER_RIGHT;
                if (p.y < sb.y + m)
                    *edges |= Layout::CORNER_TOP;
                else if (p.y > sb.y + sb.h - m)
                    *edges |= Layout::CORNER_BOTTOM;
                // large enough windows only get edge handles on the outer band
                if (sb.w < 60 || sb.h < 40)
                    *edges = 0;
            }
            return w;
        }
        return nullptr;
    }

    static std::string edgeCursor(int e) {
        using namespace Layout;
        if (e == CORNER_TOPLEFT || e == CORNER_BOTTOMRIGHT)
            return "nwse-resize";
        if (e == CORNER_TOPRIGHT || e == CORNER_BOTTOMLEFT)
            return "nesw-resize";
        if (e & (CORNER_LEFT | CORNER_RIGHT))
            return "ew-resize";
        if (e & (CORNER_TOP | CORNER_BOTTOM))
            return "ns-resize";
        return "";
    }

    // ------------------------------------------------------------------ gesture state
    enum eGesture : uint8_t {
        G_NONE,
        G_PAN,
        G_WIN_PRESS,
        G_WIN_MOVE,
        G_WIN_RESIZE,
        G_SELECT,
    };
    struct SGesture {
        eGesture     g      = G_NONE;
        SCanvas*     c      = nullptr;
        uint32_t     button = 0;
        Vector2D     pressPos, lastPos;
        double       pressT = 0;
        PHLWINDOWREF win;
        CBox         startBox;
        int          edges = 0;
        std::deque<std::pair<double, Vector2D>> samples;
    };
    static SGesture s_g;
    static double   s_lastClickT = 0;
    static Vector2D s_lastClickPos;
    static PHLWINDOWREF s_hover;

    // pinch
    static bool     s_pinching = false;
    static double   s_pinchZoom0 = 1;
    static SCanvas* s_pinchC = nullptr;
    static bool     s_swiping = false;
    static SCanvas* s_swipeC = nullptr;

    bool inputOwnsMouse() {
        return s_g.g != G_NONE || g_sel.state != 0 || s_pinching;
    }

    static void setHover(SCanvas* c, PHLWINDOW w) {
        if (s_hover.lock() == w)
            return;
        if (auto old = s_hover.lock()) {
            for (auto& cu : g->canvases) {
                if (auto cw = cu->find(old))
                    cw->hoverGoal = 0;
            }
        }
        s_hover = w;
        if (w && c) {
            auto& cw     = c->ensure(w);
            cw.hoverGoal = 1;
        }
        if (auto m = canvasMonitor(c))
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    void inputClearHover() {
        setHover(nullptr, nullptr);
    }

    // ------------------------------------------------------------------ selection
    CBox selRect() {
        const double x0 = std::min(g_sel.a.x, g_sel.b.x), y0 = std::min(g_sel.a.y, g_sel.b.y);
        const double x1 = std::max(g_sel.a.x, g_sel.b.x), y1 = std::max(g_sel.a.y, g_sel.b.y);
        return CBox{x0, y0, x1 - x0, y1 - y0};
    }

    static void damageAll() {
        for (auto& m : State::monitorState()->monitors()) {
            g_pHyprRenderer->damageMonitor(m);
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    static void selMarkWindows() {
        // highlight windows covered by the selection
        const CBox R = selRect();
        g_sel.wins.clear();
        for (auto& cu : g->canvases) {
            for (auto& cw : cu->wins)
                cw.selectedGoal = 0;
        }
        const auto m = g_sel.mon.lock();
        auto       c = activeCanvasOn(m);
        for (auto& w : Desktop::windowState()->windows()) {
            if (!w->mapped() || w->isHidden() || !w->m_workspace || !m || w->m_workspace != m->m_activeWorkspace)
                continue;
            CBox sb;
            if (c && isCanvasWindow(w))
                sb = screenBoxOfCanvas(c, canvasBoxOf(c, w));
            else
                sb = CBox{w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT), w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)};
            const CBox inter = sb.intersection(R);
            if (inter.empty())
                continue;
            const double cover = (inter.w * inter.h) / std::max(1.0, sb.w * sb.h);
            if (cover < 0.25 && !(R.containsPoint(sb.middle())))
                continue;
            g_sel.wins.push_back(w);
            if (c && isCanvasWindow(w))
                c->ensure(w).selectedGoal = 1;
        }
    }

    void selectBegin() {
        if (g_sel.state != 0) {
            selectCancel();
            return;
        }
        uiHideTooltip();
        g_sel       = {};
        g_sel.state = 1;
        g_sel.mon   = monitorAt(g->cursor);
        g_sel.t0    = now();
        setCursorShape("crosshair");
        uiHint("Drag to select a region  ·  click a window to pick it  ·  Esc to cancel", 3.5);
        damageAll();
    }

    void selectCancel() {
        if (g_sel.state == 0)
            return;
        for (auto& cu : g->canvases) {
            for (auto& cw : cu->wins)
                cw.selectedGoal = 0;
        }
        g_sel = {};
        uiHideTooltip();
        clearCursorShape();
        damageAll();
    }

    bool selectActive() {
        return g_sel.state != 0;
    }

    static void selectFinish() {
        CBox R = selRect();
        if (R.w < 6 && R.h < 6) {
            // a click: select the window under the cursor
            const auto m = monitorAt(g_sel.a);
            auto       c = activeCanvasOn(m);
            PHLWINDOW  w;
            if (c && navMode(c))
                w = windowAtScreen(c, g_sel.a);
            else
                w = Desktop::viewState()->hitTest().windowAt(g_sel.a, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
            if (!w) {
                selectCancel();
                return;
            }
            CBox sb = (c && isCanvasWindow(w)) ? screenBoxOfCanvas(c, canvasBoxOf(c, w)) :
                                                 CBox{w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT), w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)};
            g_sel.a = sb.pos();
            g_sel.b = sb.pos() + sb.size();
            R       = selRect();
        }
        // keep the selection on its monitor
        if (const auto m = g_sel.mon.lock()) {
            const CBox mb = m->logicalBox();
            R             = R.intersection(mb);
            g_sel.a       = R.pos();
            g_sel.b       = R.pos() + R.size();
        }
        g_sel.state = 3;
        g_sel.doneT = now();
        selMarkWindows();
        clearCursorShape();
        std::vector<PHLWINDOW> ws;
        for (auto& w : g_sel.wins) {
            if (auto l = w.lock())
                ws.push_back(l);
        }
        uiShowSelectionTooltip(g_sel.mon.lock(), R, ws);
        audioPlayClick(1.4);
        damageAll();
    }

    // ------------------------------------------------------------------ event handlers
    static void onMouseMove(const Vector2D& pos, Event::SCallbackInfo& info) {
        if (!g || g->unloading)
            return;
        const Vector2D old = g->cursor;
        g->cursor          = pos;
        onCursorMoved(old, pos);

        if (uiMouseMove(pos)) {
            info.cancelled = true;
            return;
        }

        if (g_sel.state == 1 || g_sel.state == 2) {
            if (g_sel.state == 2) {
                g_sel.b = pos;
                selMarkWindows();
            }
            setCursorShape("crosshair");
            damageAll();
            info.cancelled = true;
            return;
        }

        if (wbActive() && wbMouseMove(pos)) {
            info.cancelled = true;
            return;
        }

        SCanvas* c = s_g.c ? s_g.c : cursorCanvas();

        switch (s_g.g) {
            case G_PAN: {
                const Vector2D d = pos - s_g.lastPos;
                s_g.lastPos      = pos;
                canvasPanBy(s_g.c, d);
                s_g.samples.emplace_back(now(), pos);
                while (s_g.samples.size() > 2 && now() - s_g.samples.front().first > 0.09)
                    s_g.samples.pop_front();
                setCursorShape("grabbing");
                info.cancelled = true;
                return;
            }
            case G_WIN_PRESS: {
                if (vlen(pos - s_g.pressPos) > 5) {
                    auto w = s_g.win.lock();
                    if (!w) {
                        s_g.g = G_NONE;
                        break;
                    }
                    s_g.g        = G_WIN_MOVE;
                    s_g.startBox = canvasBoxOf(s_g.c, w);
                    Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_CLICK);
                    Desktop::windowState()->raise(w);
                }
                info.cancelled = true;
                return;
            }
            case G_WIN_MOVE: {
                auto w = s_g.win.lock();
                if (!w || !s_g.c) {
                    s_g.g = G_NONE;
                    break;
                }
                const Vector2D d   = screenToCanvas(s_g.c, pos) - screenToCanvas(s_g.c, s_g.pressPos);
                CBox           raw = s_g.startBox.copy().translate(d);
                CBox           box = (mods() & MOD_SHIFT) ? raw : snapMove(s_g.c, w, raw, true);
                if (mods() & MOD_SHIFT)
                    g_guides.clear();
                canvasMoveWindowCanvas(s_g.c, w, box.round(), false);
                setCursorShape("grabbing");
                info.cancelled = true;
                return;
            }
            case G_WIN_RESIZE: {
                auto w = s_g.win.lock();
                if (!w || !s_g.c) {
                    s_g.g = G_NONE;
                    break;
                }
                const Vector2D d   = screenToCanvas(s_g.c, pos) - screenToCanvas(s_g.c, s_g.pressPos);
                CBox           b   = s_g.startBox;
                const int      e   = s_g.edges;
                if (e & Layout::CORNER_LEFT) {
                    b.x += d.x;
                    b.w -= d.x;
                } else if (e & Layout::CORNER_RIGHT)
                    b.w += d.x;
                if (e & Layout::CORNER_TOP) {
                    b.y += d.y;
                    b.h -= d.y;
                } else if (e & Layout::CORNER_BOTTOM)
                    b.h += d.y;
                if (b.w < 160) {
                    if (e & Layout::CORNER_LEFT)
                        b.x -= 160 - b.w;
                    b.w = 160;
                }
                if (b.h < 100) {
                    if (e & Layout::CORNER_TOP)
                        b.y -= 100 - b.h;
                    b.h = 100;
                }
                if (!(mods() & MOD_SHIFT))
                    b = snapResize(s_g.c, w, b, s_g.startBox, true);
                canvasMoveWindowCanvas(s_g.c, w, b.round(), true);
                info.cancelled = true;
                return;
            }
            default: break;
        }

        // hover feedback while zoomed
        if (c && navMode(c) && !overLayer(pos)) {
            int        edges = 0;
            const auto w     = windowAtScreen(c, pos, &edges);
            setHover(c, w);
            if (w && edges && std::abs(c->zoom) > 0.25)
                setCursorShape(edgeCursor(edges));
            else
                setCursorShape(w ? "pointer" : "grab");
            info.cancelled = true;
            return;
        }
        if (s_hover.lock())
            setHover(nullptr, nullptr);
        if (!s_cursorShape.empty() && s_g.g == G_NONE && g_sel.state == 0 && !wbActive())
            clearCursorShape();
    }

    static void beginPan(SCanvas* c, const Vector2D& pos, uint32_t button) {
        s_g          = {};
        s_g.g        = G_PAN;
        s_g.c        = c;
        s_g.button   = button;
        s_g.pressPos = s_g.lastPos = pos;
        s_g.pressT                 = now();
        s_g.samples.emplace_back(now(), pos);
        c->inertia       = false;
        c->flight.active = false;
        c->springing     = false;
        setCursorShape("grabbing");
    }

    static void endPan() {
        SCanvas* c = s_g.c;
        if (c && s_g.samples.size() >= 2) {
            const auto& [t0, p0] = s_g.samples.front();
            const auto& [t1, p1] = s_g.samples.back();
            const double dt      = t1 - t0;
            if (dt > 0.008 && now() - t1 < 0.06) {
                const Vector2D v = (p1 - p0) / dt; // screen px/s
                if (vlen(v) > 260) {
                    c->velocity = -v / effZoom(c);
                    c->inertia  = true;
                    if (auto m = canvasMonitor(c))
                        m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
                }
            }
        }
        s_g = {};
        clearCursorShape();
    }

    static void onMouseButton(const IPointer::SButtonEvent& e, Event::SCallbackInfo& info) {
        if (!g || g->unloading)
            return;
        const bool     pressed = e.state == WL_POINTER_BUTTON_STATE_PRESSED;
        const Vector2D pos     = g->cursor;
        constexpr uint32_t BTN_L = 272, BTN_R = 273, BTN_M = 274;

        if (uiMouseButton(e.button, pressed)) {
            info.cancelled = true;
            return;
        }

        // region selection owns the pointer
        if (g_sel.state == 1 || g_sel.state == 2) {
            if (e.button == BTN_R || (e.button != BTN_L && pressed)) {
                if (pressed)
                    selectCancel();
            } else if (e.button == BTN_L) {
                if (pressed && g_sel.state == 1) {
                    g_sel.state = 2;
                    g_sel.a = g_sel.b = pos;
                    g_sel.mon         = monitorAt(pos);
                } else if (!pressed && g_sel.state == 2) {
                    g_sel.b = pos;
                    selectFinish();
                }
            }
            info.cancelled = true;
            return;
        }
        if (g_sel.state == 3 && pressed) {
            // clicking elsewhere dismisses the selection (the tooltip already took its own clicks)
            selectCancel();
        }

        if (wbActive() && wbMouseButton(e.button, pressed)) {
            info.cancelled = true;
            return;
        }

        // finishing an ongoing gesture
        if (!pressed && s_g.g != G_NONE && e.button == s_g.button) {
            const auto g0 = s_g.g;
            if (g0 == G_PAN) {
                const bool click = vlen(pos - s_g.pressPos) < 4 && now() - s_g.pressT < 0.35;
                SCanvas*   c     = s_g.c;
                endPan();
                if (click && c && e.button == BTN_L) {
                    // double click on empty canvas: toggle between overview and 100%
                    if (now() - s_lastClickT < 0.38 && vlen(pos - s_lastClickPos) < 10) {
                        if (std::abs(c->zoom - 1.0) > 0.01)
                            canvasSetZoom(c, 1.0, pos, true);
                        else
                            canvasFit(c, false);
                        s_lastClickT = 0;
                    } else {
                        s_lastClickT   = now();
                        s_lastClickPos = pos;
                    }
                }
            } else if (g0 == G_WIN_PRESS) {
                auto     w = s_g.win.lock();
                SCanvas* c = s_g.c;
                s_g        = {};
                if (w && c) {
                    if (cfg.flyOnClick)
                        canvasFocusWindow(c, w, true);
                    else {
                        Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_CLICK);
                        Desktop::windowState()->raise(w);
                    }
                    addRipple(canvasMonitor(c), pos - canvasMonitor(c)->m_position, theme.accent, 90, 0.55);
                }
            } else if (g0 == G_WIN_MOVE || g0 == G_WIN_RESIZE) {
                auto     w = s_g.win.lock();
                SCanvas* c = s_g.c;
                s_g        = {};
                g_guidesT  = now();
                if (w && c)
                    canvasMoveWindowCanvas(c, w, canvasBoxOf(c, w), true);
            }
            info.cancelled = true;
            return;
        }
        if (!pressed)
            return;

        SCanvas* c = cursorCanvas();
        if (!c || !c->active || overLayer(pos))
            return;

        const bool nav   = navMode(c);
        const bool super = mods() & MOD_META;

        if (nav) {
            if (e.button == BTN_L) {
                int        edges = 0;
                const auto w     = windowAtScreen(c, pos, &edges);
                if (w) {
                    s_g          = {};
                    s_g.c        = c;
                    s_g.button   = e.button;
                    s_g.pressPos = s_g.lastPos = pos;
                    s_g.pressT                 = now();
                    s_g.win                    = w;
                    if (edges && c->zoom > 0.25) {
                        s_g.g        = G_WIN_RESIZE;
                        s_g.edges    = edges;
                        s_g.startBox = canvasBoxOf(c, w);
                        Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_CLICK);
                    } else
                        s_g.g = super ? G_WIN_MOVE : G_WIN_PRESS;
                    if (s_g.g == G_WIN_MOVE) {
                        s_g.startBox = canvasBoxOf(c, w);
                        Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_CLICK);
                        Desktop::windowState()->raise(w);
                    }
                } else
                    beginPan(c, pos, e.button);
                info.cancelled = true;
            } else if (e.button == BTN_M) {
                beginPan(c, pos, e.button);
                info.cancelled = true;
            } else if (e.button == BTN_R) {
                // right click while zoomed: back to 100% around the cursor
                canvasSetZoom(c, 1.0, pos, true);
                info.cancelled = true;
            }
            return;
        }

        // 100% zoom: the canvas only takes clicks that land on empty space
        const auto under = Desktop::viewState()->hitTest().windowAt(pos, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
        if ((e.button == BTN_L || e.button == BTN_M) && !under) {
            beginPan(c, pos, e.button);
            info.cancelled = true;
        } else if (e.button == BTN_M && super) {
            beginPan(c, pos, e.button);
            info.cancelled = true;
        }
    }

    static void onAxis(const IPointer::SAxisEvent& e, Event::SCallbackInfo& info) {
        if (!g || g->unloading)
            return;
        const Vector2D pos = g->cursor;
        if (g_sel.state == 1 || g_sel.state == 2) {
            info.cancelled = true;
            return;
        }
        if (wbActive() && wbAxis(e)) {
            info.cancelled = true;
            return;
        }
        SCanvas* c = cursorCanvas();
        if (!c || !c->active || overLayer(pos))
            return;
        const uint32_t M      = mods();
        const bool     super  = M & MOD_META;
        const bool     ctrl   = M & MOD_CTRL;
        const bool     finger = e.source == WL_POINTER_AXIS_SOURCE_FINGER || e.source == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
        const bool     nav    = navMode(c);
        bool           onBg   = false;
        if (!nav && !super)
            onBg = !Desktop::viewState()->hitTest().windowAt(pos, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
        if (!nav && !super && !onBg)
            return; // let the app scroll

        if (finger && !super && !ctrl) {
            Vector2D d = e.axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? Vector2D{0.0, e.delta} : Vector2D{e.delta, 0.0};
            canvasPanBy(c, -d * 1.6);
            info.cancelled = true;
            return;
        }
        if (e.axis != WL_POINTER_AXIS_VERTICAL_SCROLL) {
            info.cancelled = true;
            return;
        }
        double factor;
        if (finger)
            factor = std::exp(-e.delta * 0.012);
        else {
            const double notches = e.deltaDiscrete != 0 ? e.deltaDiscrete / 120.0 : e.delta / 15.0;
            factor               = std::pow(1.18, -notches);
        }
        canvasZoomAt(c, pos, factor, !finger);
        info.cancelled = true;
    }

    static void onPinchBegin(const IPointer::SPinchBeginEvent& e, Event::SCallbackInfo& info) {
        SCanvas* c = cursorCanvas();
        if (!c || !c->active || overLayer(g->cursor))
            return;
        s_pinching       = true;
        s_pinchC         = c;
        s_pinchZoom0     = c->zoom;
        c->flight.active = false;
        c->springing     = false;
        c->inertia       = false;
        info.cancelled   = true;
    }
    static void onPinchUpdate(const IPointer::SPinchUpdateEvent& e, Event::SCallbackInfo& info) {
        if (!s_pinching || !s_pinchC)
            return;
        canvasPanBy(s_pinchC, e.delta);
        double z = s_pinchZoom0 * e.scale;
        if (std::abs(z - 1.0) < 0.035)
            z = 1.0;
        canvasSetZoom(s_pinchC, z, g->cursor, false);
        info.cancelled = true;
    }
    static void onPinchEnd(const IPointer::SPinchEndEvent& e, Event::SCallbackInfo& info) {
        if (!s_pinching)
            return;
        s_pinching = false;
        s_pinchC   = nullptr;
        info.cancelled = true;
    }
    static void onSwipeBegin(const IPointer::SSwipeBeginEvent& e, Event::SCallbackInfo& info) {
        SCanvas* c = cursorCanvas();
        if (!cfg.swipePan || !c || !navMode(c) || e.fingers != 3)
            return;
        s_swiping      = true;
        s_swipeC       = c;
        info.cancelled = true;
    }
    static void onSwipeUpdate(const IPointer::SSwipeUpdateEvent& e, Event::SCallbackInfo& info) {
        if (!s_swiping || !s_swipeC)
            return;
        canvasPanBy(s_swipeC, e.delta * 1.5);
        info.cancelled = true;
    }
    static void onSwipeEnd(const IPointer::SSwipeEndEvent& e, Event::SCallbackInfo& info) {
        if (!s_swiping)
            return;
        s_swiping      = false;
        s_swipeC       = nullptr;
        info.cancelled = true;
    }

    static void onKey(const IKeyboard::SKeyEvent& e, Event::SCallbackInfo& info) {
        if (!g || g->unloading)
            return;
        const bool         pressed = e.state == WL_KEYBOARD_KEY_STATE_PRESSED;
        if (uiKey(e.keycode, pressed)) {
            info.cancelled = true;
            return;
        }
        if (g_sel.state != 0 && e.keycode == KEY_ESC) {
            if (pressed)
                selectCancel();
            info.cancelled = true;
            return;
        }
        if (terminateArmed() && e.keycode == KEY_ESC) {
            if (pressed)
                terminateDisarm();
            info.cancelled = true;
            return;
        }
        if (wbActive() && wbKey(e.keycode, pressed)) {
            info.cancelled = true;
            return;
        }
        // Esc while zoomed out returns to the previous view
        if (pressed && e.keycode == KEY_ESC && !(mods() & (MOD_META | MOD_CTRL | MOD_ALT))) {
            SCanvas* c = cursorCanvas();
            if (c && c->overview) {
                canvasFit(c, true);
                info.cancelled = true;
            }
        }
    }

    // ------------------------------------------------------------------ keyboard text helpers
    static SP<IKeyboard> activeKeyboard() {
        if (!g_pSeatManager)
            return nullptr;
        return g_pSeatManager->m_keyboard.lock();
    }

    std::string keyToUtf8(uint32_t keycode) {
        auto kb = activeKeyboard();
        if (!kb || !kb->m_xkbState)
            return "";
        char buf[64] = {0};
        const int n  = xkb_state_key_get_utf8(kb->m_xkbState, keycode + 8, buf, sizeof(buf));
        if (n <= 0)
            return "";
        std::string s(buf, std::min<int>(n, 63));
        // drop control characters
        if (s.size() == 1 && (unsigned char)s[0] < 0x20)
            return "";
        if (s.size() == 1 && s[0] == 0x7f)
            return "";
        return s;
    }

    uint32_t keyToSym(uint32_t keycode) {
        auto kb = activeKeyboard();
        if (!kb || !kb->m_xkbState)
            return 0;
        return xkb_state_key_get_one_sym(kb->m_xkbState, keycode + 8);
    }

    // ------------------------------------------------------------------ init
    static std::vector<CHyprSignalListener> s_listeners;

    void inputInit() {
        auto& ev = Event::bus()->m_events;
        s_listeners.push_back(ev.input.mouse.move.listen([](Vector2D p, Event::SCallbackInfo& info) { onMouseMove(p, info); }));
        s_listeners.push_back(ev.input.mouse.button.listen([](IPointer::SButtonEvent e, Event::SCallbackInfo& info) { onMouseButton(e, info); }));
        s_listeners.push_back(ev.input.mouse.axis.listen([](IPointer::SAxisEvent e, Event::SCallbackInfo& info) { onAxis(e, info); }));
        s_listeners.push_back(ev.input.keyboard.key.listen([](IKeyboard::SKeyEvent e, Event::SCallbackInfo& info) { onKey(e, info); }));
        s_listeners.push_back(ev.gesture.pinch.begin.listen([](IPointer::SPinchBeginEvent e, Event::SCallbackInfo& info) { onPinchBegin(e, info); }));
        s_listeners.push_back(ev.gesture.pinch.update.listen([](IPointer::SPinchUpdateEvent e, Event::SCallbackInfo& info) { onPinchUpdate(e, info); }));
        s_listeners.push_back(ev.gesture.pinch.end.listen([](IPointer::SPinchEndEvent e, Event::SCallbackInfo& info) { onPinchEnd(e, info); }));
        s_listeners.push_back(ev.gesture.swipe.begin.listen([](IPointer::SSwipeBeginEvent e, Event::SCallbackInfo& info) { onSwipeBegin(e, info); }));
        s_listeners.push_back(ev.gesture.swipe.update.listen([](IPointer::SSwipeUpdateEvent e, Event::SCallbackInfo& info) { onSwipeUpdate(e, info); }));
        s_listeners.push_back(ev.gesture.swipe.end.listen([](IPointer::SSwipeEndEvent e, Event::SCallbackInfo& info) { onSwipeEnd(e, info); }));
        if (g_pInputManager)
            g->cursor = g_pInputManager->getMouseCoordsInternal();
    }

    void inputDestroy() {
        s_listeners.clear();
        clearCursorShape();
        s_g = {};
        g_sel = {};
        s_hover.reset();
    }

    // drop any references into a canvas that is about to go away
    void inputForgetCanvas(SCanvas* c) {
        if (s_g.c == c)
            s_g = {};
        if (s_pinchC == c) {
            s_pinchC   = nullptr;
            s_pinching = false;
        }
        if (s_swipeC == c) {
            s_swipeC  = nullptr;
            s_swiping = false;
        }
    }
}

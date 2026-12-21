// Canvas core: per-workspace camera, the floating algorithm that owns canvas windows,
// switching between tiling and canvas, placement, snapping and camera moves.
#include "globals.hpp"

using namespace Layout;

namespace hc {

    // ------------------------------------------------------------------ bookkeeping
    SCanvasWin* SCanvas::find(PHLWINDOW w) {
        for (auto& cw : wins) {
            if (cw.w.lock() == w)
                return &cw;
        }
        return nullptr;
    }

    SCanvasWin& SCanvas::ensure(PHLWINDOW w) {
        if (auto p = find(w))
            return *p;
        auto& cw = wins.emplace_back();
        cw.w     = w;
        return cw;
    }

    void SCanvas::prune() {
        std::erase_if(wins, [](const SCanvasWin& cw) { return cw.w.expired() && cw.kill == 0; });
    }

    SCanvas* canvasFor(PHLWORKSPACE ws, bool create) {
        if (!ws || !g)
            return nullptr;
        for (auto& c : g->canvases) {
            if (c->ws.lock() == ws)
                return c.get();
        }
        if (!create)
            return nullptr;
        auto& c  = g->canvases.emplace_back(makeUnique<SCanvas>());
        c->ws    = ws;
        c->wsName = ws->addressableName();
        return c.get();
    }

    SCanvas* canvasForWindow(PHLWINDOW w) {
        if (!w || !w->m_workspace)
            return nullptr;
        return canvasFor(w->m_workspace);
    }

    SCanvas* activeCanvasOn(PHLMONITOR m) {
        if (!m || !m->m_activeWorkspace)
            return nullptr;
        if (m->m_activeSpecialWorkspace)
            return nullptr;
        auto c = canvasFor(m->m_activeWorkspace);
        if (c && (c->active || c->transition != 0))
            return c;
        return nullptr;
    }

    SCanvas* cursorCanvas() {
        const auto m = State::monitorState()->query().vec(g_pInputManager->getMouseCoordsInternal()).run();
        return activeCanvasOn(m);
    }

    PHLMONITOR canvasMonitor(SCanvas* c) {
        if (!c)
            return nullptr;
        auto ws = c->ws.lock();
        return ws ? ws->m_monitor.lock() : nullptr;
    }

    Vector2D monCenter(PHLMONITOR m) {
        return m ? m->m_position + m->m_size / 2.0 : Vector2D{};
    }

    bool isCanvasWindow(PHLWINDOW w, SCanvas** out) {
        if (!w || !w->mapped() || w->isHidden() || !w->m_workspace)
            return false;
        auto c = canvasFor(w->m_workspace);
        if (!c || !c->active)
            return false;
        if (!w->isFloating() || (w->m_state & Desktop::View::WINDOW_STATE_PINNED))
            return false;
        if (Fullscreen::controller()->isFullscreen(w))
            return false;
        if (out)
            *out = c;
        return true;
    }

    double effZoom(SCanvas* c) {
        return c ? c->zoom * (1.0 + c->breath) : 1.0;
    }

    Vector2D screenToCanvas(SCanvas* c, const Vector2D& s) {
        const auto m = canvasMonitor(c);
        return c->cam + (s - monCenter(m) - c->shakeOffset) / effZoom(c);
    }

    Vector2D canvasToScreen(SCanvas* c, const Vector2D& p) {
        const auto m = canvasMonitor(c);
        return monCenter(m) + (p - c->cam) * effZoom(c) + c->shakeOffset;
    }

    Vector2D screenToLogical(SCanvas* c, const Vector2D& s) {
        // the logical (zoom-1) position under a screen point
        const auto m = canvasMonitor(c);
        return screenToCanvas(c, s) - c->camApplied + monCenter(m);
    }

    CBox canvasBoxOf(SCanvas* c, PHLWINDOW w) {
        const auto m   = canvasMonitor(c);
        auto       box = w->layoutTarget() ? w->layoutTarget()->position() : CBox{w->position(Desktop::View::IGeometric::GEOMETRIC_GOAL), w->size(Desktop::View::IGeometric::GEOMETRIC_GOAL)};
        return box.translate(c->camApplied - monCenter(m));
    }

    CBox screenBoxOfCanvas(SCanvas* c, const CBox& cb) {
        const auto tl = canvasToScreen(c, cb.pos());
        const auto z  = effZoom(c);
        return CBox{tl, cb.size() * z};
    }

    bool navMode(SCanvas* c) {
        if (!c || !c->active)
            return false;
        return std::abs(c->zoom - 1.0) > 0.0015 || c->flight.active || c->transition != 0 || std::abs(c->breath) > 1e-4;
    }

    std::vector<PHLWINDOW> canvasWindows(SCanvas* c, bool includeKilled) {
        std::vector<PHLWINDOW> out;
        auto                   ws = c->ws.lock();
        if (!ws)
            return out;
        for (auto& w : Desktop::windowState()->windows()) {
            if (w->m_workspace != ws || !w->mapped() || w->isHidden())
                continue;
            if (!w->isFloating() || (w->m_state & Desktop::View::WINDOW_STATE_PINNED))
                continue;
            if (Fullscreen::controller()->isFullscreen(w))
                continue;
            if (!includeKilled) {
                if (auto cw = c->find(w); cw && cw->kill)
                    continue;
            }
            out.push_back(w);
        }
        return out;
    }

    void canvasMoveWindowCanvas(SCanvas* c, PHLWINDOW w, const CBox& cb, bool configure) {
        const auto m = canvasMonitor(c);
        auto       t = w->layoutTarget();
        if (!t || !m)
            return;
        const CBox logical = cb.copy().translate(monCenter(m) - c->camApplied);
        const bool sizeChanged = std::abs(logical.w - t->position().w) > 0.5 || std::abs(logical.h - t->position().h) > 0.5;
        t->setPositionGlobal(logical, (configure || sizeChanged) ? TARGET_UPDATE_NONE : TARGET_UPDATE_NO_CLIENT_CONFIGURE);
        t->warpPositionSize();
    }

    static void animateWindowTo(SCanvas* c, PHLWINDOW w, const CBox& cb) {
        // let Hyprland animate it with the user's own window curve
        const auto m = canvasMonitor(c);
        auto       t = w->layoutTarget();
        if (!t || !m)
            return;
        t->setPositionGlobal(cb.copy().translate(monCenter(m) - c->camApplied));
    }

    // ------------------------------------------------------------------ floating algorithm for canvas workspaces
    static CBox findFreeSpot(SCanvas* c, const Vector2D& size, const Vector2D& prefer, PHLWINDOW ignore, double gap);

    class CCanvasFloatingAlgo : public IFloatingAlgorithm {
      public:
        CCanvasFloatingAlgo() = default;
        virtual ~CCanvasFloatingAlgo() = default;

        virtual void newTarget(SP<ITarget> target) override {
            const auto W = target->window();
            if (!W || !(W->m_state & Desktop::View::WINDOW_STATE_FIRST_MAP)) {
                // moved over from another algorithm: keep where it is
                return;
            }
            placeNew(target);
        }

        virtual void movedTarget(SP<ITarget> target, std::optional<Vector2D> focalPoint) override {
            if (g_layoutManager->dragController()->target() == target)
                return;
            auto       box = target->position();
            const auto ws  = m_parent->space()->workspace();
            auto       c   = canvasFor(ws);
            const auto m   = ws ? ws->m_monitor.lock() : nullptr;
            if (box.w < 5 || box.h < 5) {
                const auto D = target->desiredGeometry();
                box.w        = D ? D->size.x : 800;
                box.h        = D ? D->size.y : 560;
            }
            // came from elsewhere (another workspace / monitor): drop it near the camera
            if (m && c && !box.overlaps(m->logicalBox().expand(-20)) && c->transition == 0) {
                const auto cb = findFreeSpot(c, box.size(), c->cam, target->window(), cfg.snapGap);
                box           = cb.copy().translate(monCenter(m) - c->camApplied);
            }
            target->setPositionGlobal(box);
        }

        virtual void removeTarget(SP<ITarget> target) override {
            target->rememberFloatingSize(target->position().size());
        }

        virtual void resizeTarget(const Vector2D& Δ, SP<ITarget> target, eRectCorner corner) override {
            auto pos = target->position();
            if (corner == CORNER_NONE) {
                pos.w += Δ.x;
                pos.h += Δ.y;
                pos.translate(-Δ / 2.F);
            } else {
                if (edgeLeft(corner)) {
                    pos.x += Δ.x;
                    pos.w -= Δ.x;
                } else if (edgeRight(corner))
                    pos.w += Δ.x;
                if (edgeTop(corner)) {
                    pos.y += Δ.y;
                    pos.h -= Δ.y;
                } else if (edgeBottom(corner))
                    pos.h += Δ.y;
            }
            pos.w = std::max(pos.w, 40.0);
            pos.h = std::max(pos.h, 30.0);
            target->setPositionGlobal(pos);
            if (g_layoutManager->dragController()->target() == target)
                target->warpPositionSize();
        }

        virtual void moveTarget(const Vector2D& Δ, SP<ITarget> target) override {
            auto pos = target->position();
            pos.translate(Δ);
            target->setPositionGlobal(pos);
            if (g_layoutManager->dragController()->target() == target)
                target->warpPositionSize();
            else if (auto c = canvasFor(m_parent->space()->workspace()); c && target->window())
                canvasEnsureVisible(c, target->window());
        }

        virtual void setTargetGeom(const CBox& geom, SP<ITarget> target) override {
            target->setPositionGlobal(geom);
        }

        virtual void swapTargets(SP<ITarget> a, SP<ITarget> b) override {
            const auto A = a->position(), B = b->position();
            a->setPositionGlobal(CBox{B.middle() - A.size() / 2.0, A.size()});
            b->setPositionGlobal(CBox{A.middle() - B.size() / 2.0, B.size()});
        }

        virtual void moveTargetInDirection(SP<ITarget> t, Math::eDirection dir, bool silent) override {
            auto box  = t->position();
            const double step = 120;
            switch (dir) {
                case Math::DIRECTION_LEFT: box.x -= step; break;
                case Math::DIRECTION_RIGHT: box.x += step; break;
                case Math::DIRECTION_UP: box.y -= step; break;
                case Math::DIRECTION_DOWN: box.y += step; break;
                default: break;
            }
            t->setPositionGlobal(box);
            if (auto c = canvasFor(m_parent->space()->workspace()); c && t->window())
                canvasEnsureVisible(c, t->window());
        }

        virtual void recenter(SP<ITarget> t) override {
            const auto ws = m_parent->space()->workspace();
            const auto m  = ws ? ws->m_monitor.lock() : nullptr;
            if (!m)
                return;
            auto box = t->position();
            t->setPositionGlobal(CBox{m->logicalBoxMinusReserved().middle() - box.size() / 2.0, box.size()});
        }

        virtual void recalculate(eRecalculateReason reason) override {
            ;
        }

      private:
        void placeNew(SP<ITarget> target) {
            const auto W        = target->window();
            const auto ws       = m_parent->space()->workspace();
            const auto m        = ws->m_monitor.lock();
            auto       c        = canvasFor(ws);
            const auto WORKAREA = m_parent->space()->workArea(true);
            const auto DESIRED  = target->desiredGeometry();

            if (!DESIRED && DESIRED.error() == GEOMETRY_INVALID_DESIRED) {
                W->setHidden(true);
                return;
            }

            Vector2D size = DESIRED ? DESIRED->size : Vector2D{0, 0};
            const bool dialog = W->suggestsFloat(true) && size.x > 5 && size.y > 5;
            // apps that remember a maximized/tiled size would open as a wall on the canvas:
            // treat a near-workarea request like no request at all
            const bool wall = !dialog && size.x >= WORKAREA.w * 0.9 && size.y >= WORKAREA.h * 0.9;
            if (wall || size.x < 5 || size.y < 5 || (!dialog && (size.x < 260 || size.y < 160))) {
                // a roomy default that suits terminals, browsers and editors alike
                const double w = std::round(std::min(1280.0, WORKAREA.w * 0.62));
                const double h = std::round(std::min(820.0, WORKAREA.h * 0.66));
                size           = {w, h};
            }
            size.x = std::min(size.x, WORKAREA.w);
            size.y = std::min(size.y, WORKAREA.h);

            W->sizeAnimation()->setValueAndWarp(size);

            CBox box;
            bool posSet = false;
            if (W->m_ruleApplicator->static_.size) {
                if (const auto COMPUTED = W->calculateExpression(*W->m_ruleApplicator->static_.size)) {
                    size = *COMPUTED;
                    W->sizeAnimation()->setValueAndWarp(size);
                }
            }
            if (W->m_ruleApplicator->static_.position) {
                if (const auto COMPUTED = W->calculateExpression(*W->m_ruleApplicator->static_.position)) {
                    box    = CBox{*COMPUTED + m->m_position, size};
                    posSet = true;
                }
            }
            if (!posSet && W->m_ruleApplicator->static_.center.value_or(false)) {
                box    = CBox{WORKAREA.middle() - size / 2.0, size};
                posSet = true;
            }
            if (!posSet && DESIRED && DESIRED->pos) {
                box    = CBox{*DESIRED->pos, size};
                posSet = true;
            }

            if (!posSet && c) {
                // pending placement requested by the plugin (e.g. Claude next to a selection)
                if (g_pendingPlacement && g_pendingPlacementWs.lock() == ws && now() - g_pendingPlacementT < 12.0) {
                    // the requester picked the size too (static rules still win)
                    const CBox want = *g_pendingPlacement;
                    if (!W->m_ruleApplicator->static_.size && want.w > 50 && want.h > 50) {
                        size = {std::min(want.w, WORKAREA.w), std::min(want.h, WORKAREA.h)};
                        W->sizeAnimation()->setValueAndWarp(size);
                    }
                    const auto cb = findFreeSpot(c, size, want.middle(), W, cfg.snapGap);
                    box           = cb.copy().translate(monCenter(m) - c->camApplied);
                    g_pendingPlacement.reset();
                } else if (dialog) {
                    // dialogs center on whatever is focused
                    const auto F = Desktop::focusState()->window();
                    Vector2D   ctr = F && F->m_workspace == ws ? F->layoutTarget()->position().middle() : WORKAREA.middle();
                    box            = CBox{ctr - size / 2.0, size};
                } else {
                    // next to the focused window, or in the middle of the view
                    const auto F      = Desktop::focusState()->window();
                    Vector2D   prefer = c->cam;
                    if (F && F->m_workspace == ws && F->isFloating())
                        prefer = canvasBoxOf(c, F).middle() + Vector2D{canvasBoxOf(c, F).w * 0.5 + size.x * 0.5, 0.0};
                    const auto cb = findFreeSpot(c, size, prefer, W, cfg.snapGap);
                    box           = cb.copy().translate(monCenter(m) - c->camApplied);
                }
                posSet = true;
            }
            if (!posSet)
                box = CBox{WORKAREA.middle() - size / 2.0, size};

            box.round();
            target->setPositionGlobal(box);

            if (const auto WTARGET = dynamicPointerCast<CWindowTarget>(target)) {
                const auto TRAITS = W->backend().traits();
                if (TRAITS.suggestsNoBorder || (W->backend().isX11() && TRAITS.overrideRedirect))
                    W->finishAnimation();
                if (!TRAITS.overrideRedirect)
                    Desktop::windowState()->raise(W);
                else
                    W->acknowledgeClientGeometry(W->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL));
            }

            if (c) {
                auto& cw       = c->ensure(W);
                cw.nativeFloat = dialog;
                cw.spawnT0     = now();
            }
        }
    };

    static void installCanvasAlgo(PHLWORKSPACE ws) {
        if (!ws || !ws->space() || !ws->space()->algorithm())
            return;
        auto algo = ws->space()->algorithm();
        if (dynamic_cast<CCanvasFloatingAlgo*>(algo->floatingAlgo().get()))
            return;
        algo->updateFloatingAlgo(makeUnique<CCanvasFloatingAlgo>());
    }

    static void restoreDefaultAlgo(PHLWORKSPACE ws) {
        if (!ws || !ws->space() || !ws->space()->algorithm())
            return;
        auto algo = ws->space()->algorithm();
        if (!dynamic_cast<CCanvasFloatingAlgo*>(algo->floatingAlgo().get()))
            return;
        algo->updateFloatingAlgo(makeUnique<Layout::Floating::CDefaultFloatingAlgorithm>());
    }

    // ------------------------------------------------------------------ placement
    static CBox findFreeSpot(SCanvas* c, const Vector2D& size, const Vector2D& prefer, PHLWINDOW ignore, double gap) {
        std::vector<CBox> others;
        for (auto& w : canvasWindows(c)) {
            if (w == ignore)
                continue;
            others.push_back(canvasBoxOf(c, w));
        }
        auto fits = [&](const CBox& b) {
            const CBox e = b.copy().expand(gap / 2.0 - 0.5);
            for (auto& o : others) {
                if (e.overlaps(o.copy().expand(gap / 2.0 - 0.5)))
                    return false;
            }
            return true;
        };
        std::vector<CBox> cands;
        cands.push_back(CBox{prefer - size / 2.0, size});
        for (auto& o : others) {
            cands.push_back(CBox{{o.x + o.w + gap, o.y}, size});
            cands.push_back(CBox{{o.x - gap - size.x, o.y}, size});
            cands.push_back(CBox{{o.x, o.y + o.h + gap}, size});
            cands.push_back(CBox{{o.x, o.y - gap - size.y}, size});
            cands.push_back(CBox{{o.x + o.w + gap, o.y + o.h - size.y}, size});
            cands.push_back(CBox{{o.x + o.w - size.x, o.y + o.h + gap}, size});
            cands.push_back(CBox{{o.middle().x - size.x / 2.0, o.y + o.h + gap}, size});
        }
        std::ranges::sort(cands, [&](const CBox& a, const CBox& b) { return vlen(a.middle() - prefer) < vlen(b.middle() - prefer); });
        for (auto& cnd : cands) {
            if (fits(cnd))
                return cnd.copy().round();
        }
        // spiral fallback
        for (int r = 1; r < 40; ++r) {
            for (int k = 0; k < 8 * r; ++k) {
                const double a = (double)k / (8 * r) * 2 * M_PI;
                CBox         b{prefer + Vector2D{std::cos(a), std::sin(a)} * (r * 180.0) - size / 2.0, size};
                if (fits(b))
                    return b.round();
            }
        }
        return CBox{prefer - size / 2.0, size}.round();
    }

    // ------------------------------------------------------------------ enter / leave
    void canvasEnter(SCanvas* c) {
        auto ws = c->ws.lock();
        auto m  = ws ? ws->m_monitor.lock() : nullptr;
        if (!ws || !m)
            return;

        const double T = now();
        c->active      = true;
        c->transition  = 1;
        c->transT0     = T;
        c->transDur    = 1.15;
        c->transOrigin = g->cursor - m->m_position;
        if (!m->logicalBox().containsPoint(g->cursor))
            c->transOrigin = m->m_size / 2.0;
        c->cam = c->camApplied = c->camGoal = monCenter(m);
        c->zoom = c->zoomApplied = c->zoomGoal = 1.0;
        c->overview = false;
        c->flight.active = false;
        c->wins.clear();

        // remember every window's box before anything moves
        struct SRec {
            PHLWINDOW w;
            CBox      box;
            bool      wasFloating;
        };
        std::vector<SRec> recs;
        for (auto& w : Desktop::windowState()->windows()) {
            if (w->m_workspace != ws || !w->mapped() || w->isHidden())
                continue;
            if (Fullscreen::controller()->isFullscreen(w))
                Fullscreen::controller()->setFullscreenMode(w, Fullscreen::FSMODE_NONE);
            recs.push_back({w, w->layoutTarget()->position(), w->isFloating()});
        }

        installCanvasAlgo(ws);

        for (auto& r : recs) {
            auto& cw       = c->ensure(r.w);
            cw.nativeFloat = r.wasFloating;
            if (!r.wasFloating)
                g_layoutManager->changeFloatingMode(r.w->layoutTarget());
        }
        // dwindle shuffled the remaining tiles while we floated them one by one: put everything back
        for (auto& r : recs) {
            auto t = r.w->layoutTarget();
            if (!t)
                continue;
            t->setPositionGlobal(r.box);
            t->warpPositionSize();
        }

        // the holographic lift sweeps across the windows together with the reveal wave
        for (auto& r : recs) {
            const auto   local = r.box.middle() - m->m_position;
            const double dist  = vlen(local - c->transOrigin);
            auto&        cw    = c->ensure(r.w);
            cw.liftT0          = T + std::min(0.55, dist / 2400.0);
        }

        m->m_blurFBDirty = true;
        g_pHyprRenderer->damageMonitor(m);
        audioPlayClick(1.0);
        log("canvas on: " + c->wsName + " windows=" + std::to_string(recs.size()));
    }

    // Hyprland destroys an empty workspace when you leave it and makes a new one when you come
    // back (it is never announced as created, so this runs whenever a workspace becomes
    // active). Pick the old canvas up again by name, so the workspace keeps its mode (and its
    // whiteboard) instead of collecting a fresh record every visit.
    void canvasRebindWorkspace(PHLWORKSPACE ws) {
        if (!ws || !g || ws->type() == Workspace::eWorkspaceType::SPECIAL)
            return;
        const std::string name = ws->addressableName();
        for (auto& c : g->canvases) {
            if (c->ws.lock() == ws)
                return;
        }
        // a new workspace with this name means the old one is gone (its object may linger)
        for (auto& c : g->canvases) {
            if (c->wsName == name) {
                c->ws            = ws;
                c->wins.clear();
                c->transition    = 0;
                c->flight.active = false;
                c->overview      = false;
                if (c->active) {
                    auto m = ws->m_monitor.lock();
                    if (!m) {
                        c->active = false;
                        return;
                    }
                    c->cam = c->camApplied = c->camGoal = monCenter(m);
                    c->zoom = c->zoomApplied = c->zoomGoal = 1.0;
                    installCanvasAlgo(ws); // quietly: the workspace is empty, nothing to animate
                    log("canvas back: " + name);
                }
                return;
            }
        }
    }

    static void retile(SCanvas* c) {
        auto ws = c->ws.lock();
        auto m  = ws ? ws->m_monitor.lock() : nullptr;
        if (!ws || !m)
            return;
        auto algo = ws->space()->algorithm();

        std::vector<std::pair<PHLWINDOW, Vector2D>> todo;
        const CBox                                  WA = m->logicalBoxMinusReserved();
        for (auto& w : canvasWindows(c, true)) {
            auto cw = c->find(w);
            if (cw && (cw->nativeFloat || cw->kill))
                continue;
            Vector2D ctr = w->layoutTarget()->position().middle();
            ctr.x        = std::clamp(ctr.x, WA.x + 10, WA.x + WA.w - 10);
            ctr.y        = std::clamp(ctr.y, WA.y + 10, WA.y + WA.h - 10);
            todo.emplace_back(w, ctr);
        }
        // biggest first so the main windows get the big tiles
        std::ranges::sort(todo, [](auto& a, auto& b) {
            const auto A = a.first->layoutTarget()->position(), B = b.first->layoutTarget()->position();
            return A.w * A.h > B.w * B.h;
        });

        restoreDefaultAlgo(ws);

        for (auto& [w, focal] : todo) {
            auto t = w->layoutTarget();
            if (!t || !t->floating())
                continue;
            algo->removeTarget(t);
            t->setFloating(false);
            algo->moveTarget(t, focal);
        }
        algo->recalculate();
    }

    void canvasLeave(SCanvas* c) {
        auto ws = c->ws.lock();
        auto m  = ws ? ws->m_monitor.lock() : nullptr;
        if (!ws || !m) {
            c->active = false;
            return;
        }
        const double T = now();
        c->transition  = -1;
        c->transT0     = T;
        c->transDur    = 1.0;
        c->transOrigin = m->logicalBox().containsPoint(g->cursor) ? g->cursor - m->m_position : m->m_size / 2.0;
        c->overview    = false;
        c->inertia     = false;
        c->velocity    = {0, 0};

        auto finish = [c]() {
            retile(c);
            c->active = false;
            c->wins.clear();
            for (auto& w : canvasWindows(c))
                (void)w;
        };

        if (std::abs(c->zoom - 1.0) > 0.002) {
            // settle the camera first, then fold the windows back into tiles
            c->transDur = 1.35;
            canvasFlyTo(c, c->cam, 1.0, 2.2, finish);
        } else
            finish();

        m->m_blurFBDirty = true;
        g_pHyprRenderer->damageMonitor(m);
        audioPlayClick(0.8);
        log("canvas off: " + c->wsName);
    }

    void canvasToggle(PHLWORKSPACE ws, std::optional<bool> on) {
        if (!ws || ws->type() == Workspace::eWorkspaceType::SPECIAL)
            return;
        auto c = canvasFor(ws, true);
        if (c->transition != 0 && now() - c->transT0 < 0.35)
            return;
        const bool want = on.value_or(!c->active);
        if (want == c->active)
            return;
        if (want)
            canvasEnter(c);
        else
            canvasLeave(c);
    }

    // ------------------------------------------------------------------ camera
    void canvasApplyCamera(SCanvas* c, bool force) {
        const auto m = canvasMonitor(c);
        if (!m || !c->active)
            return;

        const Vector2D delta = c->cam - c->camApplied;
        if (std::abs(delta.x) > 1e-9 || std::abs(delta.y) > 1e-9 || force) {
            const auto DRAGT = g_layoutManager->dragController()->target();
            for (auto& w : canvasWindows(c, true)) {
                auto t = w->layoutTarget();
                if (!t || t == DRAGT)
                    continue;
                auto box = t->position();
                box.translate(-delta);
                t->setPositionGlobal(box, TARGET_UPDATE_NO_CLIENT_CONFIGURE);
                t->warpPositionSize();
            }
            c->camApplied = c->cam;
            g_pHyprRenderer->damageMonitor(m);
            m->m_blurFBDirty = true;
        }
        if (std::abs(c->zoom - c->zoomApplied) > 1e-9) {
            c->zoomApplied = c->zoom;
            g_pHyprRenderer->damageMonitor(m);
            m->m_blurFBDirty = true;
        }
    }

    void canvasPanBy(SCanvas* c, const Vector2D& screenDelta) {
        c->flight.active = false;
        c->zoomAnchored  = false;
        c->cam           = c->cam - screenDelta / effZoom(c);
        c->camGoal       = c->cam;
        c->overview      = c->overview && true;
        if (auto m = canvasMonitor(c))
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    void canvasSetZoom(SCanvas* c, double z, std::optional<Vector2D> anchorGlobal, bool animate) {
        const auto m = canvasMonitor(c);
        if (!m)
            return;
        z                = std::clamp(z, cfg.minZoom, cfg.maxZoom);
        c->flight.active = false;
        const Vector2D A = anchorGlobal.value_or(monCenter(m));
        c->zoomAnchor    = A;
        c->zoomAnchored  = true;
        c->zoomGoal      = z;
        if (!animate) {
            const Vector2D P = screenToCanvas(c, A);
            c->zoom          = z;
            c->cam           = P - (A - monCenter(m)) / z;
            c->camGoal       = c->cam;
        } else
            c->springing = true;
        m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    void canvasZoomAt(SCanvas* c, const Vector2D& screenGlobal, double factor, bool animate) {
        const double base = c->springing ? c->zoomGoal : c->zoom;
        double       z    = base * factor;
        // gentle magnet at 100%
        if ((base < 1.0 && z > 1.0) || (base > 1.0 && z < 1.0) || std::abs(z - 1.0) < 0.03)
            z = 1.0;
        canvasSetZoom(c, z, screenGlobal, animate);
    }

    void canvasFlyTo(SCanvas* c, const Vector2D& camTarget, double zoomTarget, double speed, std::function<void()> done) {
        const auto m = canvasMonitor(c);
        if (!m)
            return;
        zoomTarget = std::clamp(zoomTarget, cfg.minZoom, cfg.maxZoom);
        c->springing    = false;
        c->inertia      = false;
        c->zoomAnchored = false;
        const double W  = m->m_size.x;
        c->flight.setup(c->cam, W / c->zoom, camTarget, W / zoomTarget, now(), speed);
        c->onFlightDone = std::move(done);
        c->camGoal      = camTarget;
        c->zoomGoal     = zoomTarget;
        m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    CBox canvasContentBounds(SCanvas* c) {
        CBox b;
        bool first = true;
        for (auto& w : canvasWindows(c)) {
            const auto cb = canvasBoxOf(c, w);
            if (first) {
                b     = cb;
                first = false;
            } else {
                const double x0 = std::min(b.x, cb.x), y0 = std::min(b.y, cb.y);
                const double x1 = std::max(b.x + b.w, cb.x + cb.w), y1 = std::max(b.y + b.h, cb.y + cb.h);
                b = CBox{x0, y0, x1 - x0, y1 - y0};
            }
        }
        return b;
    }

    static CBox viewWorkArea(SCanvas* c) {
        // usable (non-reserved) part of the monitor, global logical
        const auto m = canvasMonitor(c);
        return m ? m->logicalBoxMinusReserved() : CBox{};
    }

    void canvasFit(SCanvas* c, bool toggle) {
        const auto m = canvasMonitor(c);
        if (!m)
            return;
        if (toggle && c->overview) {
            c->overview = false;
            canvasFlyTo(c, c->preOverviewCam, c->preOverviewZoom, 1.2);
            return;
        }
        const auto bounds = canvasContentBounds(c);
        if (!c->overview) {
            c->preOverviewCam  = c->cam;
            c->preOverviewZoom = c->zoom;
        }
        c->overview = true;
        if (bounds.w <= 0) {
            canvasFlyTo(c, c->cam, 1.0);
            return;
        }
        const CBox   WA  = viewWorkArea(c);
        const double pad = 80;
        double       z   = std::min((WA.w - pad * 2) / bounds.w, (WA.h - pad * 2 - 40) / bounds.h);
        z                = std::clamp(z, cfg.minZoom, 1.0);
        // center the content inside the work area, not under the bar
        const Vector2D waOff = WA.middle() + Vector2D{0, -14} - monCenter(m);
        const Vector2D cam   = bounds.middle() - waOff / z;
        canvasFlyTo(c, cam, z, 1.25);
        audioPlayClick(1.25);
    }

    void canvasFocusWindow(SCanvas* c, PHLWINDOW w, bool zoomTo1) {
        const auto m = canvasMonitor(c);
        if (!m || !w)
            return;
        c->overview          = false;
        const auto   cb      = canvasBoxOf(c, w);
        const CBox   WA      = viewWorkArea(c);
        const double z       = zoomTo1 ? 1.0 : c->zoom;
        const Vector2D waOff = WA.middle() - monCenter(m);
        Vector2D       tgt   = cb.middle() - waOff / z;
        // windows larger than the view: show their top-left corner
        if (cb.w * z > WA.w - 40)
            tgt.x = cb.x + (WA.w / 2.0 - 30) / z - waOff.x / z;
        if (cb.h * z > WA.h - 40)
            tgt.y = cb.y + (WA.h / 2.0 - 30) / z - waOff.y / z;
        canvasFlyTo(c, tgt, z, 1.1);
        Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_CLICK);
        Desktop::windowState()->raise(w);
    }

    void canvasEnsureVisible(SCanvas* c, PHLWINDOW w) {
        const auto m = canvasMonitor(c);
        if (!m || !w || !c->active || c->transition != 0)
            return;
        const double   z   = c->zoom;
        const auto     cb  = canvasBoxOf(c, w).copy().expand(30);
        const CBox     WA  = viewWorkArea(c);
        // visible canvas rect
        const Vector2D tl  = screenToCanvas(c, WA.pos());
        const Vector2D br  = screenToCanvas(c, WA.pos() + WA.size());
        const CBox     view{tl, br - tl};
        if (view.containsPoint(cb.pos()) && view.containsPoint(cb.pos() + cb.size()))
            return;
        Vector2D shift{0, 0};
        if (cb.w <= view.w) {
            if (cb.x < view.x)
                shift.x = cb.x - view.x;
            else if (cb.x + cb.w > view.x + view.w)
                shift.x = cb.x + cb.w - (view.x + view.w);
        } else
            shift.x = cb.middle().x - view.middle().x;
        if (cb.h <= view.h) {
            if (cb.y < view.y)
                shift.y = cb.y - view.y;
            else if (cb.y + cb.h > view.y + view.h)
                shift.y = cb.y + cb.h - (view.y + view.h);
        } else
            shift.y = cb.middle().y - view.middle().y;
        canvasFlyTo(c, c->cam + shift, z, 1.4);
    }

    // ------------------------------------------------------------------ tiling a selection
    void canvasTileWindows(SCanvas* c, const std::vector<PHLWINDOW>& list, const CBox& area) {
        if (list.empty() || !c)
            return;
        std::vector<PHLWINDOW> ws = list;
        std::ranges::sort(ws, [c](const PHLWINDOW& a, const PHLWINDOW& b) {
            const auto A = canvasBoxOf(c, a), B = canvasBoxOf(c, b);
            if (std::abs(A.middle().y - B.middle().y) > std::min(A.h, B.h) * 0.4)
                return A.middle().y < B.middle().y;
            return A.middle().x < B.middle().x;
        });
        const int    N   = (int)ws.size();
        const double gap = cfg.snapGap;
        CBox         a   = area;
        // never tile into something unusably small
        const double minW = 360, minH = 240;
        int          bestCols = 1;
        double       bestScore = -1e18;
        for (int cols = 1; cols <= N; ++cols) {
            const int    rows = (N + cols - 1) / cols;
            const double cw   = (a.w - gap * (cols - 1)) / cols;
            const double ch   = (a.h - gap * (rows - 1)) / rows;
            if (cw <= 0 || ch <= 0)
                continue;
            const double aspect = cw / ch;
            double       score  = -std::abs(std::log(aspect / 1.45)) - (rows * cols - N) * 0.15;
            if (cw < minW || ch < minH)
                score -= 5;
            if (score > bestScore) {
                bestScore = score;
                bestCols  = cols;
            }
        }
        const int    cols = bestCols, rows = (N + cols - 1) / cols;
        double       cw = (a.w - gap * (cols - 1)) / cols;
        double       ch = (a.h - gap * (rows - 1)) / rows;
        if (cw < minW || ch < minH) {
            cw  = std::max(cw, minW);
            ch  = std::max(ch, minH);
            a.w = cw * cols + gap * (cols - 1);
            a.h = ch * rows + gap * (rows - 1);
        }
        for (int i = 0; i < N; ++i) {
            const int    r     = i / cols, col = i % cols;
            const int    inRow = (r == rows - 1) ? (N - r * cols) : cols;
            // center the last row
            const double rowW  = inRow * cw + (inRow - 1) * gap;
            const double x0    = a.x + (a.w - rowW) / 2.0;
            CBox         cell{x0 + col * (cw + gap), a.y + r * (ch + gap), cw, ch};
            cell.round();
            animateWindowTo(c, ws[i], cell);
            if (auto cwp = c->find(ws[i]))
                cwp->liftT0 = now() + i * 0.04;
        }
        audioPlayClick(1.1);
    }

    // ------------------------------------------------------------------ snapping
    static std::vector<CBox> snapCandidates(SCanvas* c, PHLWINDOW self) {
        std::vector<CBox> out;
        for (auto& w : canvasWindows(c)) {
            if (w == self)
                continue;
            out.push_back(canvasBoxOf(c, w));
        }
        return out;
    }

    struct SAxisSnap {
        double delta = 1e18;
        double line  = 0;   // snapped coordinate of the guide
        CBox   other;
        int    kind  = 0;   // 0 align, 1 gap
        double from = 0, to = 0;
    };

    static void considerX(SAxisSnap& best, double value, double target, double thr, const CBox& o, int kind) {
        const double d = target - value;
        if (std::abs(d) < thr && std::abs(d) < std::abs(best.delta)) {
            best.delta = d;
            best.line  = target;
            best.other = o;
            best.kind  = kind;
        }
    }

    CBox snapMove(SCanvas* c, PHLWINDOW w, const CBox& raw, bool guides) {
        const double thr  = cfg.snapDistance / std::max(0.05, c->zoom);
        const double gap  = cfg.snapGap;
        const auto   cand = snapCandidates(c, w);
        SAxisSnap    bx, by;
        for (auto& o : cand) {
            // only nearby windows participate
            const bool nearY = raw.y < o.y + o.h + 400 && raw.y + raw.h > o.y - 400;
            const bool nearX = raw.x < o.x + o.w + 400 && raw.x + raw.w > o.x - 400;
            if (nearY) {
                considerX(bx, raw.x, o.x, thr, o, 0);
                considerX(bx, raw.x + raw.w, o.x + o.w, thr, o, 0);
                considerX(bx, raw.x, o.x + o.w + gap, thr, o, 1);
                considerX(bx, raw.x + raw.w, o.x - gap, thr, o, 1);
                considerX(bx, raw.x + raw.w / 2, o.x + o.w / 2, thr * 0.7, o, 0);
            }
            if (nearX) {
                considerX(by, raw.y, o.y, thr, o, 0);
                considerX(by, raw.y + raw.h, o.y + o.h, thr, o, 0);
                considerX(by, raw.y, o.y + o.h + gap, thr, o, 1);
                considerX(by, raw.y + raw.h, o.y - gap, thr, o, 1);
                considerX(by, raw.y + raw.h / 2, o.y + o.h / 2, thr * 0.7, o, 0);
            }
        }
        CBox out = raw;
        if (bx.delta < 1e17)
            out.x += bx.delta;
        if (by.delta < 1e17)
            out.y += by.delta;

        if (guides) {
            g_guides.clear();
            const double T = now();
            if (bx.delta < 1e17) {
                const auto&  o  = bx.other;
                if (bx.kind == 0) {
                    const double y0 = std::min(out.y, o.y) - 24, y1 = std::max(out.y + out.h, o.y + o.h) + 24;
                    g_guides.push_back({{bx.line, y0}, {bx.line, y1}, T});
                } else {
                    // gap marker between the two windows
                    const double y = (std::max(out.y, o.y) + std::min(out.y + out.h, o.y + o.h)) / 2.0;
                    const double a = out.x < o.x ? out.x + out.w : o.x + o.w;
                    const double b = out.x < o.x ? o.x : out.x;
                    g_guides.push_back({{a, y}, {b, y}, T});
                }
            }
            if (by.delta < 1e17) {
                const auto& o = by.other;
                if (by.kind == 0) {
                    const double x0 = std::min(out.x, o.x) - 24, x1 = std::max(out.x + out.w, o.x + o.w) + 24;
                    g_guides.push_back({{x0, by.line}, {x1, by.line}, T});
                } else {
                    const double x = (std::max(out.x, o.x) + std::min(out.x + out.w, o.x + o.w)) / 2.0;
                    const double a = out.y < o.y ? out.y + out.h : o.y + o.h;
                    const double b = out.y < o.y ? o.y : out.y;
                    g_guides.push_back({{x, a}, {x, b}, T});
                }
            }
            g_guidesT = T;
        }
        return out;
    }

    CBox snapResize(SCanvas* c, PHLWINDOW w, const CBox& raw, const CBox& start, bool guides) {
        const double thr  = cfg.snapDistance / std::max(0.05, c->zoom);
        const double gap  = cfg.snapGap;
        const auto   cand = snapCandidates(c, w);
        const bool   L = std::abs(raw.x - start.x) > 0.5, R = std::abs(raw.x + raw.w - start.x - start.w) > 0.5;
        const bool   T = std::abs(raw.y - start.y) > 0.5, B = std::abs(raw.y + raw.h - start.y - start.h) > 0.5;
        SAxisSnap    sl, sr, st, sb;
        for (auto& o : cand) {
            if (L) {
                considerX(sl, raw.x, o.x, thr, o, 0);
                considerX(sl, raw.x, o.x + o.w + gap, thr, o, 1);
                considerX(sl, raw.x, o.x + o.w, thr, o, 0);
            }
            if (R) {
                considerX(sr, raw.x + raw.w, o.x + o.w, thr, o, 0);
                considerX(sr, raw.x + raw.w, o.x - gap, thr, o, 1);
                considerX(sr, raw.x + raw.w, o.x, thr, o, 0);
            }
            if (T) {
                considerX(st, raw.y, o.y, thr, o, 0);
                considerX(st, raw.y, o.y + o.h + gap, thr, o, 1);
            }
            if (B) {
                considerX(sb, raw.y + raw.h, o.y + o.h, thr, o, 0);
                considerX(sb, raw.y + raw.h, o.y - gap, thr, o, 1);
            }
        }
        CBox out = raw;
        if (sl.delta < 1e17) {
            out.x += sl.delta;
            out.w -= sl.delta;
        }
        if (sr.delta < 1e17)
            out.w += sr.delta;
        if (st.delta < 1e17) {
            out.y += st.delta;
            out.h -= st.delta;
        }
        if (sb.delta < 1e17)
            out.h += sb.delta;
        if (guides) {
            g_guides.clear();
            const double Tn = now();
            auto vline = [&](const SAxisSnap& s) {
                if (s.delta > 1e17)
                    return;
                g_guides.push_back({{s.line, std::min(out.y, s.other.y) - 24}, {s.line, std::max(out.y + out.h, s.other.y + s.other.h) + 24}, Tn});
            };
            auto hline = [&](const SAxisSnap& s) {
                if (s.delta > 1e17)
                    return;
                g_guides.push_back({{std::min(out.x, s.other.x) - 24, s.line}, {std::max(out.x + out.w, s.other.x + s.other.w) + 24, s.line}, Tn});
            };
            vline(sl);
            vline(sr);
            hline(st);
            hline(sb);
            g_guidesT = Tn;
        }
        return out;
    }

    // native (zoom 1) drags: snap + auto-pan near the edges
    struct SDragTrack {
        WP<ITarget>  target;
        CBox         startBox;
        double       t0 = 0;
        bool         resize = false;
    };
    static SDragTrack s_drag;

    void canvasOnDragMotion() {
        const auto DC = g_layoutManager->dragController().get();
        const auto T  = DC->target();
        if (!T || !T->window())
            return;
        SCanvas* c = nullptr;
        if (!isCanvasWindow(T->window(), &c))
            return;
        if (s_drag.target.lock() != T) {
            s_drag.target   = T;
            s_drag.startBox = canvasBoxOf(c, T->window());
            s_drag.t0       = now();
            s_drag.resize   = DC->mode() != MBIND_MOVE;
        }
        // shift held: free placement
        if (mods() & MOD_SHIFT) {
            g_guides.clear();
            return;
        }
        const auto raw = canvasBoxOf(c, T->window());
        CBox       snapped = DC->mode() == MBIND_MOVE ? snapMove(c, T->window(), raw, true) : snapResize(c, T->window(), raw, s_drag.startBox, true);
        if (std::abs(snapped.x - raw.x) > 0.01 || std::abs(snapped.y - raw.y) > 0.01 || std::abs(snapped.w - raw.w) > 0.01 || std::abs(snapped.h - raw.h) > 0.01)
            canvasMoveWindowCanvas(c, T->window(), snapped.round(), DC->mode() != MBIND_MOVE);

        // auto-pan when dragging into the screen edge
        const auto m = canvasMonitor(c);
        if (m && DC->mode() == MBIND_MOVE) {
            const CBox   WA   = m->logicalBox();
            const double band = 36;
            Vector2D     v{0, 0};
            const auto   p = g->cursor;
            if (p.x < WA.x + band)
                v.x = -(1.0 - (p.x - WA.x) / band);
            else if (p.x > WA.x + WA.w - band)
                v.x = 1.0 - (WA.x + WA.w - p.x) / band;
            if (p.y < WA.y + band)
                v.y = -(1.0 - (p.y - WA.y) / band);
            else if (p.y > WA.y + WA.h - band)
                v.y = 1.0 - (WA.y + WA.h - p.y) / band;
            c->autopan = v * 1400.0;
            if (vlen(v) > 0)
                m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    void canvasOnDragEnd() {
        s_drag.target.reset();
        for (auto& c : g->canvases)
            c->autopan = {0, 0};
        g_guidesT = now();
    }

    // ------------------------------------------------------------------ per-frame step
    bool canvasAnimating(SCanvas* c) {
        if (!c)
            return false;
        if (c->flight.active || c->springing || c->inertia || c->transition != 0 || std::abs(c->shake) > 0.01 || vlen(c->autopan) > 0)
            return true;
        for (auto& cw : c->wins) {
            if (cw.anim || std::abs(cw.hover - cw.hoverGoal) > 0.002 || std::abs(cw.selected - cw.selectedGoal) > 0.002 || std::abs(cw.lock - cw.lockGoal) > 0.002 ||
                (cw.liftT0 > 0 && now() - cw.liftT0 < 1.2) || (cw.spawnT0 > 0 && now() - cw.spawnT0 < 1.0))
                return true;
        }
        return false;
    }

    void canvasStep(PHLMONITOR m, double dt) {
        const double T = now();
        for (auto& cu : g->canvases) {
            SCanvas* c = cu.get();
            if (canvasMonitor(c) != m)
                continue;
            if (!c->active && c->transition == 0)
                continue;
            const bool wasMoving = c->flight.active || c->springing || c->inertia || vlen(c->autopan) > 0;

            // camera
            if (c->flight.active) {
                Vector2D cc;
                double   w;
                const bool more = c->flight.eval(T, cc, w);
                c->cam          = cc;
                c->zoom         = m->m_size.x / w;
                if (!more) {
                    c->flight.active = false;
                    c->cam = c->camGoal;
                    c->zoom = c->zoomGoal;
                    if (std::abs(c->zoom - 1.0) < 0.002)
                        c->zoom = c->zoomGoal = 1.0;
                    if (c->onFlightDone) {
                        auto f = std::move(c->onFlightDone);
                        c->onFlightDone = nullptr;
                        f();
                    }
                }
            } else if (c->springing) {
                SSpring s;
                s.x    = std::log(c->zoom);
                s.goal = std::log(c->zoomGoal);
                s.v    = c->zoomVel;
                s.step(dt, 24.0, 1.0);
                c->zoomVel     = s.v;
                const double z = std::exp(s.x);
                if (c->zoomAnchored) {
                    const Vector2D P = c->cam + (c->zoomAnchor - monCenter(m)) / c->zoom;
                    c->zoom          = z;
                    c->cam           = P - (c->zoomAnchor - monCenter(m)) / z;
                    c->camGoal       = c->cam;
                } else
                    c->zoom = z;
                if (s.settled(2e-4)) {
                    if (c->zoomAnchored) {
                        const Vector2D P = c->cam + (c->zoomAnchor - monCenter(m)) / c->zoom;
                        c->zoom          = c->zoomGoal;
                        c->cam           = P - (c->zoomAnchor - monCenter(m)) / c->zoom;
                    } else
                        c->zoom = c->zoomGoal;
                    c->camGoal   = c->cam;
                    c->springing = false;
                    c->zoomVel   = 0;
                }
            }
            if (c->inertia) {
                c->cam     = c->cam + c->velocity * dt;
                c->camGoal = c->cam;
                c->velocity = c->velocity * std::exp(-dt * 5.2);
                if (vlen(c->velocity) * c->zoom < 6.0)
                    c->inertia = false;
            }
            if (vlen(c->autopan) > 0) {
                if (!g_layoutManager->dragController()->target())
                    c->autopan = {0, 0};
                else {
                    c->cam     = c->cam + c->autopan * dt / c->zoom;
                    c->camGoal = c->cam;
                }
            }

            // transition
            if (c->transition != 0) {
                const double u = (T - c->transT0) / c->transDur;
                // a short zoom "breath" sells the depth change
                const double b = std::sin(clamp01(u * 1.15) * M_PI) * (c->transition > 0 ? -0.045 : 0.03);
                c->breath      = b;
                if (u >= 1.0) {
                    c->transition = 0;
                    c->breath     = 0;
                }
                g_pHyprRenderer->damageMonitor(m);
                m->m_blurFBDirty = true;
            }

            // impact shake
            if (c->shake > 0.01) {
                c->shakeOffset = Vector2D{noise1(T * 47.0) * c->shake, noise1(T * 53.0 + 11.0) * c->shake};
                c->shake *= std::exp(-dt * 9.0);
                g_pHyprRenderer->damageMonitor(m);
            } else if (vlen(c->shakeOffset) > 0) {
                c->shake       = 0;
                c->shakeOffset = {0, 0};
                g_pHyprRenderer->damageMonitor(m);
            }

            // scripted window motion
            for (auto& cw : c->wins) {
                auto w = cw.w.lock();
                if (!w) {
                    cw.anim = false;
                    continue;
                }
                if (cw.anim) {
                    const double u = (T - cw.animT0 - cw.animDelay) / cw.animDur;
                    if (u >= 0) {
                        const double e = easeOutBack(u, 1.25);
                        CBox         b{lerpv(cw.animFrom.pos(), cw.animTo.pos(), e), lerpv(cw.animFrom.size(), cw.animTo.size(), clamp01(u))};
                        canvasMoveWindowCanvas(c, w, u >= 1 ? cw.animTo : b, u >= 1);
                        if (u >= 1)
                            cw.anim = false;
                    }
                }
                auto approach = [dt](double& v, double goal, double speed) {
                    v += (goal - v) * (1.0 - std::exp(-dt * speed));
                    if (std::abs(v - goal) < 0.002)
                        v = goal;
                };
                const double h0 = cw.hover, s0 = cw.selected, l0 = cw.lock;
                approach(cw.hover, cw.hoverGoal, 14);
                approach(cw.selected, cw.selectedGoal, 12);
                approach(cw.lock, cw.lockGoal, 10);
                if (h0 != cw.hover || s0 != cw.selected || l0 != cw.lock || cw.lock > 0 || cw.selected > 0 || (cw.liftT0 > 0 && T - cw.liftT0 < 1.2) ||
                    (cw.spawnT0 > 0 && T - cw.spawnT0 < 1.0))
                    g_pHyprRenderer->damageWindow(w);
            }

            canvasApplyCamera(c);

            const bool moving = c->flight.active || c->springing || c->inertia || vlen(c->autopan) > 0;
            if (wasMoving && !moving) {
                // camera came to rest: tell X11 clients where they are now
                for (auto& w : canvasWindows(c)) {
                    if (!w->backend().isX11())
                        continue;
                    const auto p = w->layoutTarget()->position();
                    if (std::abs(p.x) < 30000 && std::abs(p.y) < 30000)
                        w->sendWindowSize(true);
                }
                if (std::abs(c->zoom - 1.0) < 0.0015)
                    c->zoom = c->zoomGoal = c->zoomApplied = 1.0;
                g_pInputManager->simulateMouseMovement();
            }
        }
    }

    // ------------------------------------------------------------------ window events
    void canvasOnWindowOpenEarly(PHLWINDOW w) {
        if (!w || !w->m_workspace)
            return;
        auto c = canvasFor(w->m_workspace);
        if (!c || !c->active)
            return;
        if (auto t = w->windowTarget())
            t->setFloatingInitial(true);
    }

    void canvasOnWindowOpen(PHLWINDOW w) {
        SCanvas* c = nullptr;
        if (!isCanvasWindow(w, &c))
            return;
        auto& cw = c->ensure(w);
        if (cw.spawnT0 < 0)
            cw.spawnT0 = now();
        // bring the newcomer into view
        if (c->transition == 0) {
            if (c->overview)
                ;
            else
                canvasEnsureVisible(c, w);
        }
    }

    void canvasOnWindowClose(PHLWINDOW w) {
        for (auto& c : g->canvases) {
            auto cw = c->find(w);
            if (!cw)
                continue;
            if (cw->kill == 1) {
                cw->kill = 2; // keep dissolving from the snapshot
            }
        }
    }

    void canvasOnWindowMoveToWorkspace(PHLWINDOW w, PHLWORKSPACE ws) {
        // leaving a canvas workspace for a tiled one: give the window back to the tiler
        if (!w || !ws)
            return;
        auto dst = canvasFor(ws);
        if (dst && dst->active)
            return;
        bool fromCanvas = false;
        for (auto& c : g->canvases) {
            auto cw = c->find(w);
            if (cw && c->ws.lock() != ws) {
                fromCanvas = !cw->nativeFloat;
                std::erase_if(c->wins, [&](const SCanvasWin& x) { return x.w.lock() == w; });
            }
        }
        if (fromCanvas && w->isFloating()) {
            PHLWINDOWREF wr = w;
            runOnMain([wr] {
                auto w = wr.lock();
                if (w && w->isFloating() && w->m_workspace && !(canvasFor(w->m_workspace) && canvasFor(w->m_workspace)->active))
                    g_layoutManager->changeFloatingMode(w->layoutTarget());
            });
        }
    }

    void canvasOnFocus(PHLWINDOW w) {
        SCanvas* c = nullptr;
        if (!cfg.followFocus || !isCanvasWindow(w, &c))
            return;
        if (c->overview || navMode(c) || g_layoutManager->dragController()->target())
            return;
        // clicks land on visible windows already; this catches keyboard focus changes
        canvasEnsureVisible(c, w);
    }

    void canvasCleanupAll() {
        // plugin unloading: leave every workspace tiled and tidy
        for (auto& c : g->canvases) {
            if (!c->active)
                continue;
            c->flight.active = false;
            c->springing     = false;
            c->zoom = c->zoomApplied = 1.0;
            c->breath                = 0;
            c->shakeOffset           = {0, 0};
            retile(c.get());
            c->active = false;
        }
    }
}

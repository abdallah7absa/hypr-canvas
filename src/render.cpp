// Rendering glue: the per-window zoom transformer, the background and overlay pass
// elements, frame driving, and the two renderer hooks that make zoomed-out windows
// visible and correctly damaged.
#include "globals.hpp"

using namespace Render;
using namespace Render::GL;

namespace hc {

    // ------------------------------------------------------------------ window transform state
    static bool windowShownOnCanvas(PHLWINDOW w, PHLMONITOR m, SCanvas** out) {
        if (!w || !m || !w->m_workspace || !w->mapped())
            return false;
        auto c = canvasFor(w->m_workspace);
        if (!c || (!c->active && c->transition == 0))
            return false;
        if (canvasMonitor(c) != m)
            return false;
        if (!w->isFloating() || (w->m_state & Desktop::View::WINDOW_STATE_PINNED))
            return false;
        if (Fullscreen::controller()->isFullscreen(w))
            return false;
        *out = c;
        return true;
    }

    SWinXform winXform(PHLWINDOW w, PHLMONITOR m) {
        SWinXform x;
        if (!g || g->unloading)
            return x;
        SCanvas* c = nullptr;
        if (!windowShownOnCanvas(w, m, &c))
            return x;
        const double z = effZoom(c);
        x.scale        = z;
        x.origin       = m->m_size / 2.0;
        x.offset       = (c->camApplied - c->cam) * z + c->shakeOffset;
        const double T = now();
        if (auto cw = c->find(w)) {
            if (cw->liftT0 > 0) {
                const double u = (T - cw->liftT0) / 1.1;
                if (u > 0 && u < 1)
                    x.lift = std::sin(u * M_PI) * (1.0 - u * 0.3);
            }
            // no highlights while the region is being photographed
            const bool clean = g_sel.hidden;
            x.hover    = clean ? 0.0 : cw->hover;
            x.selected = clean ? 0.0 : cw->selected;
            x.lock     = cw->lock;
            if (cw->spawnT0 > 0) {
                const double u = (T - cw->spawnT0) / 0.85;
                if (u >= 0 && u < 1)
                    x.spawn = u;
            }
            x.hidden  = cw->kill > 0 && cw->captured;
            x.capture = cw->captureReq && !cw->captured;
        }
        x.effect = x.lift > 0.002 || x.hover > 0.002 || x.selected > 0.002 || x.lock > 0.002 || x.spawn >= 0 || z < 0.62;
        x.any    = std::abs(z - 1.0) > 1e-4 || vlen(x.offset) > 0.01 || x.effect || x.hidden || x.capture;
        return x;
    }

    static CBox xformBox(const SWinXform& x, const CBox& b) {
        return CBox{x.origin + (b.pos() - x.origin) * x.scale + x.offset, b.size() * x.scale};
    }

    bool CCanvasTransformer::active() const {
        const auto w = m_window.lock();
        if (!w)
            return false;
        return winXform(w, w->m_monitor.lock()).any;
    }

    bool CCanvasTransformer::allocatesOutputBuffer() const {
        const auto w = m_window.lock();
        if (!w)
            return false;
        const auto x = winXform(w, w->m_monitor.lock());
        return x.effect && !x.hidden;
    }

    CBox CCanvasTransformer::transformedExtents(const CBox& currentBox) const {
        const auto w = m_window.lock();
        if (!w)
            return currentBox;
        const auto x = winXform(w, w->m_monitor.lock());
        if (!x.any)
            return currentBox;
        if (x.hidden && !x.capture)
            return CBox{x.origin, {0, 0}};
        return xformBox(x, currentBox);
    }

    CBox CCanvasTransformer::sourceBoxForOutput(const CBox& outputBox, const CBox& inputBox) const {
        const auto w = m_window.lock();
        if (!w)
            return outputBox.intersection(inputBox);
        const auto x = winXform(w, w->m_monitor.lock());
        if (!x.any || x.scale <= 0)
            return outputBox.intersection(inputBox);
        if (x.capture)
            return inputBox; // the whole window, so the snapshot is complete
        CBox src{(outputBox.pos() - x.offset - x.origin) / x.scale + x.origin, outputBox.size() / x.scale};
        if (x.effect)
            src.expand(4.0 / std::min(1.0, x.scale));
        return src.intersection(inputBox);
    }

    CBox CCanvasTransformer::transformBoxForDamage(const CBox& globalBox) const {
        const auto w = m_window.lock();
        if (!w)
            return globalBox;
        const auto m = w->m_monitor.lock();
        const auto x = winXform(w, m);
        if (!x.any || !m)
            return globalBox;
        CBox local = globalBox.copy().translate(-m->m_position);
        return xformBox(x, local).translate(m->m_position).expand(2);
    }

    static void captureSnapshot(PHLWINDOW w, PHLMONITOR m, const SWindowTransformBuffer& in, CRenderContext& ctx) {
        SCanvas* c = nullptr;
        if (!windowShownOnCanvas(w, m, &c))
            return;
        auto cw = c->find(w);
        if (!cw)
            return;
        cw->captureReq = false;
        auto tex       = in.framebuffer->getTexture();
        if (!tex || tex->m_size.x < 1 || tex->m_size.y < 1)
            return;
        if (!cw->snap)
            cw->snap = g_pHyprRenderer->createFB("hc-snapshot");
        if (!cw->snap->isAllocated() || cw->snap->m_size != tex->m_size)
            cw->snap->alloc(tex->m_size.x, tex->m_size.y, in.framebuffer->m_drmFormat);
        {
            GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
            auto                         state = ctx.saveDrawState();
            auto&                        rd    = ctx.m_data;
            g_pHyprRenderer->bindFB(ctx, cw->snap);
            rd.damage          = CRegion{0, 0, sc<int>(tex->m_size.x), sc<int>(tex->m_size.y)};
            rd.fbSize          = tex->m_size;
            rd.renderModif     = {};
            rd.transformDamage = false;
            rd.clipBox         = {};
            g_pHyprRenderer->setProjectionType(ctx, RPT_EXPORT);
            g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
            g_pHyprOpenGL->renderTexture(ctx, tex, CBox{{0, 0}, tex->m_size}, {.damage = &rd.damage, .a = 1.F});
        }
        const double S       = m->m_scale;
        CBox         logical = {in.box.x / S, in.box.y / S, in.box.w / S, in.box.h / S};
        // undo the canvas transform that will be applied on top: in.box is pre-transform
        cw->snapBox  = logical.translate(m->m_position).translate(c->camApplied - monCenter(m));
        cw->captured = true;
        terminateOnCapture(w);
    }

    SWindowTransformBuffer CCanvasTransformer::transform(CRenderContext& ctx, const SWindowTransformBuffer& in, const SWindowTransformContext& context) {
        const auto w = m_window.lock();
        const auto m = context.monitor.lock();
        if (!w || !m || context.standalone || context.renderingSnapshot || !in.framebuffer || !in.framebuffer->getTexture())
            return in;
        const auto x = winXform(w, m);
        if (!x.any)
            return in;

        if (x.capture)
            captureSnapshot(w, m, in, ctx);
        if (x.hidden || x.capture) {
            const auto nx = winXform(w, m);
            if (nx.hidden)
                return {.framebuffer = in.framebuffer, .box = CBox{0, 0, 0, 0}};
        }

        const double S         = m->m_scale;
        const CBox   inLogical = {in.box.x / S, in.box.y / S, in.box.w / S, in.box.h / S};
        const CBox   outPx     = xformBox(x, inLogical).scale(S);

        if (!x.effect)
            return {.framebuffer = in.framebuffer, .box = outPx};

        const auto OUTCANVAS = pixelBoxForLogical(context.outputBox.copy().expand(1.0 / S), S);
        if (OUTCANVAS.empty())
            return {.framebuffer = in.framebuffer, .box = outPx};
        auto OUT = g_pHyprRenderer->getWorkBuffer(ctx, OUTCANVAS.size());
        if (!OUT)
            return {.framebuffer = in.framebuffer, .box = outPx};

        GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        auto                         state = ctx.saveDrawState();
        auto&                        rd    = ctx.m_data;
        g_pHyprRenderer->bindFB(ctx, OUT);
        rd.damage          = CRegion{0, 0, sc<int>(OUTCANVAS.w), sc<int>(OUTCANVAS.h)};
        rd.fbSize          = OUTCANVAS.size();
        rd.renderModif     = {};
        rd.transformDamage = false;
        rd.clipBox         = {};
        g_pHyprRenderer->setProjectionType(ctx, RPT_EXPORT);
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});

        STexDraw d;
        d.tex      = in.framebuffer->getTexture();
        d.box      = outPx.copy().translate(-OUTCANVAS.pos());
        d.pixelBox = true;
        d.fx       = x.lift > 0.002 ? TEXFX_HOLO : TEXFX_PLAIN;
        d.progress = x.lift;
        d.lod      = x.scale < 1 ? 1.0 / x.scale : 1.0;
        d.hover    = x.hover;
        d.selected = x.selected;
        d.lock     = x.lock;
        d.spawn    = x.spawn;
        d.time     = now();
        drawTex(ctx, d);
        return {.framebuffer = OUT, .box = OUTCANVAS};
    }

    void ensureTransformers() {
        if (!g || g->unloading)
            return;
        for (auto& c : g->canvases) {
            if (!c->active && c->transition == 0)
                continue;
            auto ws = c->ws.lock();
            if (!ws)
                continue;
            for (auto& w : Desktop::windowState()->windows()) {
                if (w->m_workspace != ws || !w->mapped())
                    continue;
                auto& list = w->effects().transformers();
                if (!list->get<CCanvasTransformer>())
                    list->emplace<CCanvasTransformer>(PHLWINDOWREF{w});
            }
        }
    }

    void removeAllTransformers() {
        // inactive transformers are dropped by removeInactive(); make ours inactive first
        for (auto& w : Desktop::windowState()->windows()) {
            auto& list = w->effects().transformers();
            if (auto t = list->get<CCanvasTransformer>())
                t->m_window.reset();
            list->removeInactive();
        }
    }

    // ------------------------------------------------------------------ hooks
    static CFunctionHook* s_hkShouldRender = nullptr;
    static CFunctionHook* s_hkDamageSurface = nullptr;
    typedef bool (*tShouldRender)(void*, PHLWINDOW, PHLMONITOR);
    typedef void (*tDamageSurface)(void*, SP<CWLSurfaceResource>, double, double, double);

    static bool anyZoomedCanvas() {
        if (!g)
            return false;
        for (auto& c : g->canvases) {
            if ((c->active || c->transition != 0) && (std::abs(effZoom(c.get()) - 1.0) > 1e-4 || vlen(c->shakeOffset) > 0.01 || vlen(c->camApplied - c->cam) > 0.01))
                return true;
        }
        return false;
    }

    static bool hkShouldRenderWindow(void* thisptr, PHLWINDOW w, PHLMONITOR m) {
        const bool r = ((tShouldRender)s_hkShouldRender->m_original)(thisptr, w, m);
        if (r || !g || g->unloading || !w || !m || !anyZoomedCanvas())
            return r;
        if (!w->m_workspace || w->m_workspace != m->m_activeWorkspace || m->m_activeSpecialWorkspace)
            return r;
        const auto x = winXform(w, m);
        if (!x.any || x.hidden)
            return r;
        CBox local = w->getFullWindowBoundingBox().translate(-m->m_position);
        return xformBox(x, local).overlaps(CBox{{0, 0}, m->m_size});
    }

    static void hkDamageSurface(void* thisptr, SP<CWLSurfaceResource> surface, double x, double y, double scale) {
        ((tDamageSurface)s_hkDamageSurface->m_original)(thisptr, surface, x, y, scale);
        if (!g || g->unloading || !surface || !anyZoomedCanvas())
            return;
        const auto wls = Desktop::View::CWLSurface::fromResource(surface);
        if (!wls)
            return;
        const auto w = CWindow::fromView(wls->view());
        if (!w)
            return;
        if (winXform(w, w->m_monitor.lock()).any)
            g_pHyprRenderer->damageWindow(w);
    }

    static CFunctionHook* hookByName(const std::string& name, const std::string& must, void* fn) {
        auto fns = HyprlandAPI::findFunctionsByName(PHANDLE, name);
        for (auto& f : fns) {
            if (!f.demangled.contains(must))
                continue;
            auto h = HyprlandAPI::createFunctionHook(PHANDLE, f.address, fn);
            if (h && h->hook()) {
                log("hooked " + f.demangled);
                return h;
            }
            log("hook failed: " + f.demangled);
        }
        log("no match for hook " + name + " / " + must);
        return nullptr;
    }

    // ------------------------------------------------------------------ pass elements
    class CBgElement : public IPassElement {
      public:
        SGridParams p;
        CBgElement(const SGridParams& p_) : p(p_) {}
        virtual ~CBgElement() = default;
        virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
            drawGrid(ctx, p);
            return {};
        }
        virtual bool needsLiveBlur(CRenderContext&) override {
            return false;
        }
        virtual bool needsPrecomputeBlur(CRenderContext&) override {
            return false;
        }
        virtual const char* passName() override {
            return "CHCBackgroundElement";
        }
        virtual ePassElementType type() override {
            return EK_CUSTOM;
        }
        virtual std::optional<CBox> boundingBox(CRenderContext&) override {
            return CBox{{0, 0}, p.monSize};
        }
        virtual CRegion opaqueRegion(CRenderContext&) override {
            if (p.alpha >= 0.999 && p.reveal < 0)
                return CRegion{CBox{{0, 0}, p.monSize}};
            return {};
        }
    };

    class COverlayElement : public IPassElement {
      public:
        int        layer = 0;
        PHLMONITORREF mon;
        COverlayElement(int l, PHLMONITOR m) : layer(l), mon(m) {}
        virtual ~COverlayElement() = default;
        virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
            const auto m = mon.lock();
            if (!m || !g || g->unloading)
                return {};
            if (layer == -1) {
                // ink that lives on the canvas surface, under the windows
                if (auto c = activeCanvasOn(m))
                    wbDraw(ctx, m, c, false);
            } else if (layer == 0) {
                if (auto c = activeCanvasOn(m))
                    wbDraw(ctx, m, c, true);
                drawEffects(ctx, m, 0);
            } else if (layer == 1) {
                uiDraw(ctx, m);
                wbDrawUI(ctx, m);
            }
            return {};
        }
        virtual bool needsLiveBlur(CRenderContext&) override {
            return false;
        }
        virtual bool needsPrecomputeBlur(CRenderContext&) override {
            return false;
        }
        virtual const char* passName() override {
            return "CHCOverlayElement";
        }
        virtual ePassElementType type() override {
            return EK_CUSTOM;
        }
        virtual std::optional<CBox> boundingBox(CRenderContext&) override {
            const auto m = mon.lock();
            return m ? std::optional<CBox>(CBox{{0, 0}, m->m_size}) : std::nullopt;
        }
        virtual CRegion opaqueRegion(CRenderContext&) override {
            return {};
        }
    };

    // frosted glass behind the UI panels: a live-blurred rect per panel
    class CGlassElement : public IPassElement {
      public:
        std::vector<std::pair<CBox, double>> boxes; // logical local, radius
        CHyprColor                           tint;
        CGlassElement(std::vector<std::pair<CBox, double>> b, CHyprColor t) : boxes(std::move(b)), tint(t) {}
        virtual ~CGlassElement() = default;
        virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
            const float s = pxScale(ctx);
            for (auto& [b, r] : boxes) {
                CBox px = b.copy().scale(s).round();
                g_pHyprOpenGL->renderRect(ctx, px, tint, {.round = sc<int>(r * s), .roundingPower = 2.F, .blur = true, .blurA = 1.F});
            }
            return {};
        }
        virtual bool needsLiveBlur(CRenderContext&) override {
            return true;
        }
        virtual bool needsPrecomputeBlur(CRenderContext&) override {
            return false;
        }
        virtual const char* passName() override {
            return "CHCGlassElement";
        }
        virtual ePassElementType type() override {
            return EK_CUSTOM;
        }
        virtual std::optional<CBox> boundingBox(CRenderContext&) override {
            if (boxes.empty())
                return std::nullopt;
            CBox u = boxes[0].first;
            for (auto& [b, r] : boxes) {
                const double x0 = std::min(u.x, b.x), y0 = std::min(u.y, b.y);
                const double x1 = std::max(u.x + u.w, b.x + b.w), y1 = std::max(u.y + u.h, b.y + b.h);
                u = CBox{x0, y0, x1 - x0, y1 - y0};
            }
            return u.expand(4);
        }
        virtual CRegion opaqueRegion(CRenderContext&) override {
            return {};
        }
    };

    // ------------------------------------------------------------------ background parameters
    struct SMonFx {
        double lightOn = 0;
    };
    static std::unordered_map<MONITORID, SMonFx> s_monFx;

    static SGridParams gridParamsFor(PHLMONITOR m, SCanvas* c) {
        SGridParams p;
        p.monSize      = m->m_size;
        const double z = effZoom(c);
        p.zoom         = z;
        p.cam          = c->cam - c->shakeOffset / z;
        p.light        = g->cursor - m->m_position;
        p.lightOn      = s_monFx[m->m_id].lightOn;
        p.time         = now();
        p.alpha        = 1.0;
        if (c->transition != 0) {
            const double u    = clamp01((now() - c->transT0) / c->transDur);
            const Vector2D o  = c->transOrigin;
            double maxD       = 0;
            for (auto corner : {Vector2D{0, 0}, Vector2D{m->m_size.x, 0.0}, Vector2D{0.0, m->m_size.y}, m->m_size})
                maxD = std::max(maxD, vlen(corner - o));
            maxD += 120;
            p.revealOrigin = o;
            if (c->transition > 0) {
                p.revealMode = 1;
                p.reveal     = maxD * easeOutCubic(std::min(1.0, u * 1.12));
                p.boost      = 0.6 * std::sin(u * M_PI);
            } else {
                p.revealMode = 0;
                p.reveal     = maxD * easeInOutCubic(std::min(1.0, u * 1.08));
                p.boost      = 0.35 * std::sin(u * M_PI);
            }
            if (u >= 1.0)
                p.reveal = c->transition > 0 ? -1 : maxD * 2;
        }
        return p;
    }

    static void onRenderStage(const Event::SRenderStageEvent& e) {
        if (!g || g->unloading || !e.monitor)
            return;
        const auto m = e.monitor;
        if (e.stage == RENDER_POST_WALLPAPER && e.context) {
            auto& ctx = e.context->get();
            if (ctx.m_renderingSnapshot)
                return;
            auto c = activeCanvasOn(m);
            if (c && (c->active || c->transition < 0)) {
                IHyprRenderer::addPassElement(ctx, makeUnique<CBgElement>(gridParamsFor(m, c)));
                if (wbHasContent(c))
                    IHyprRenderer::addPassElement(ctx, makeUnique<COverlayElement>(-1, m));
            }
        } else if (e.stage == RENDER_POST_WINDOWS && e.context) {
            auto& ctx = e.context->get();
            if (ctx.m_renderingSnapshot)
                return;
            IHyprRenderer::addPassElement(ctx, makeUnique<COverlayElement>(0, m));
            std::vector<std::pair<CBox, double>> glass;
            uiGlassBoxes(m, glass);
            if (!glass.empty())
                IHyprRenderer::addPassElement(ctx, makeUnique<CGlassElement>(glass, withA(theme.bgDarker, 0.0)));
            IHyprRenderer::addPassElement(ctx, makeUnique<COverlayElement>(1, m));
        } else if (e.stage == RENDER_POST) {
            bool anim = false;
            if (auto c = activeCanvasOn(m))
                anim = canvasAnimating(c);
            anim = anim || effectsActive(m) || wbAnimating() || uiAnimating();
            const auto& fx = s_monFx[m->m_id];
            const bool  lightWant = activeCanvasOn(m) && m->logicalBox().containsPoint(g->cursor);
            if (std::abs(fx.lightOn - (lightWant ? 1.0 : 0.0)) > 0.002)
                anim = true;
            if (anim)
                m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    static void onRenderPre(PHLMONITOR m) {
        if (!g || g->unloading || !m)
            return;
        themeLoad();
        const double T    = now();
        double&      last = g->lastStep[m->m_id];
        double       dt   = (last > 0 && T - last < 0.1) ? T - last : 1.0 / 60.0;
        dt                = std::clamp(dt, 1.0 / 1000.0, 0.05);
        last              = T;

        ensureTransformers();
        canvasStep(m, dt);
        effectsStep(m, dt);
        wbStep(dt);
        uiStep(dt);

        // cursor light fade in/out
        auto&      fx        = s_monFx[m->m_id];
        const auto c         = activeCanvasOn(m);
        const bool lightWant = c && m->logicalBox().containsPoint(g->cursor);
        const double prev    = fx.lightOn;
        fx.lightOn += ((lightWant ? 1.0 : 0.0) - fx.lightOn) * (1.0 - std::exp(-dt * 7.0));
        if (std::abs(fx.lightOn - (lightWant ? 1.0 : 0.0)) < 0.002)
            fx.lightOn = lightWant ? 1.0 : 0.0;
        if (c && std::abs(prev - fx.lightOn) > 1e-4)
            damageLight(m, g->cursor - m->m_position, true);
    }

    // damage the background around the light so it follows the cursor
    void damageLight(PHLMONITOR m, const Vector2D& localPos, bool full) {
        if (!m)
            return;
        const double R = cfg.lightRadius * 1.6;
        if (full) {
            g_pHyprRenderer->damageMonitor(m);
        } else {
            CBox b{localPos.x - R, localPos.y - R, R * 2, R * 2};
            b.scale(m->m_scale).round();
            m->addDamage(b);
        }
        const double T = now();
        if (T - g->lastBlurDirty > 0.05) {
            m->m_blurFBDirty  = true;
            g->lastBlurDirty = T;
        }
    }

    void onCursorMoved(const Vector2D& oldPos, const Vector2D& newPos) {
        for (auto& m : State::monitorState()->monitors()) {
            if (!activeCanvasOn(m))
                continue;
            const bool inOld = m->logicalBox().containsPoint(oldPos), inNew = m->logicalBox().containsPoint(newPos);
            if (!inOld && !inNew)
                continue;
            if (inOld)
                damageLight(m, oldPos - m->m_position, false);
            if (inNew)
                damageLight(m, newPos - m->m_position, false);
        }
    }

    // ------------------------------------------------------------------ init / teardown
    static std::vector<CHyprSignalListener> s_listeners;

    void renderInit() {
        s_listeners.push_back(Event::bus()->m_events.render.pre.listen([](PHLMONITOR m) { onRenderPre(m); }));
        s_listeners.push_back(Event::bus()->m_events.render.stage.listen([](const Event::SRenderStageEvent& e) { onRenderStage(e); }));
        s_hkShouldRender  = hookByName("shouldRenderWindow", "CMonitor", (void*)&hkShouldRenderWindow);
        s_hkDamageSurface = hookByName("damageSurface", "IHyprRenderer::damageSurface", (void*)&hkDamageSurface);
    }

    void renderDestroy() {
        s_listeners.clear();
        if (s_hkShouldRender) {
            s_hkShouldRender->unhook();
            HyprlandAPI::removeFunctionHook(PHANDLE, s_hkShouldRender);
            s_hkShouldRender = nullptr;
        }
        if (s_hkDamageSurface) {
            s_hkDamageSurface->unhook();
            HyprlandAPI::removeFunctionHook(PHANDLE, s_hkDamageSurface);
            s_hkDamageSurface = nullptr;
        }
        s_monFx.clear();
    }
}

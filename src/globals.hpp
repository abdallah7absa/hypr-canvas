// hypr-canvas: an infinite canvas for Hyprland.
// Shared declarations for every translation unit.
#pragma once
#define WLR_USE_UNSTABLE

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/state/workspace/State.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Shader.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/transformer/Transformer.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/FloatingAlgorithm.hpp>
#include <hyprland/src/layout/algorithm/floating/default/DefaultFloatingAlgorithm.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/target/WindowTarget.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/config/values/ConfigValues.hpp>

#include <lua.hpp>
#include <atomic>
#include <thread>
#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using Desktop::View::CWindow;

namespace hc {

    inline HANDLE PHANDLE = nullptr;

    // ------------------------------------------------------------------ util
    double      now();     // seconds, steady clock
    void        log(const std::string& s);
    void        notify(const std::string& s, const CHyprColor& c = CHyprColor{0.82, 0.65, 0.94, 1.0}, float ms = 4000);
    void        spawn(const std::string& cmd);
    std::string homeDir();
    std::string stateDir(); // ~/.local/state/hypr-canvas (created)
    std::string runtimeDir(); // $XDG_RUNTIME_DIR/hypr-canvas (created)
    std::string shellQuote(const std::string& s);

    inline double clamp01(double x) {
        return x < 0 ? 0 : (x > 1 ? 1 : x);
    }
    inline double lerp(double a, double b, double t) {
        return a + (b - a) * t;
    }
    inline Vector2D lerpv(const Vector2D& a, const Vector2D& b, double t) {
        return a + (b - a) * t;
    }
    inline double smoothstep(double e0, double e1, double x) {
        const double t = clamp01((x - e0) / (e1 - e0));
        return t * t * (3 - 2 * t);
    }
    inline double easeOutCubic(double t) {
        t = clamp01(t);
        return 1 - std::pow(1 - t, 3);
    }
    inline double easeInOutCubic(double t) {
        t = clamp01(t);
        return t < 0.5 ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3) / 2;
    }
    inline double easeOutBack(double t, double s = 1.4) {
        t = clamp01(t) - 1;
        return t * t * ((s + 1) * t + s) + 1;
    }
    inline double vlen(const Vector2D& v) {
        return std::sqrt(v.x * v.x + v.y * v.y);
    }
    inline double vdot(const Vector2D& a, const Vector2D& b) {
        return a.x * b.x + a.y * b.y;
    }
    inline Vector2D vnorm(const Vector2D& v) {
        const double l = vlen(v);
        return l > 1e-9 ? v / l : Vector2D{1, 0};
    }
    inline Vector2D vperp(const Vector2D& v) {
        return {-v.y, v.x};
    }
    double hash11(double x);
    double noise1(double x);

    // critically-damped / underdamped spring
    struct SSpring {
        double x = 0, v = 0, goal = 0;
        void   snap(double val) {
            x = goal = val;
            v        = 0;
        }
        // omega: angular frequency, zeta: damping ratio
        void step(double dt, double omega, double zeta = 1.0);
        bool settled(double eps = 1e-3) const {
            return std::abs(x - goal) < eps && std::abs(v) < eps * 10;
        }
    };

    // ------------------------------------------------------------------ theme
    struct STheme {
        CHyprColor  bg{0.10, 0.06, 0.13, 1}, bgDark{0.07, 0.04, 0.10, 1}, bgDarker{0.04, 0.03, 0.07, 1}, bgLighter{0.16, 0.11, 0.24, 1};
        CHyprColor  fg{0.82, 0.76, 0.88, 1}, fgDark{0.70, 0.55, 0.79, 1}, fgLight{0.88, 0.69, 1.0, 1}, fgBright{0.95, 0.86, 1.0, 1};
        CHyprColor  accent{0.82, 0.65, 0.94, 1}, muted{0.50, 0.38, 0.58, 1}, selection{0.23, 0.17, 0.29, 1};
        CHyprColor  red{0.95, 0.55, 0.66, 1}, yellow{0.98, 0.89, 0.69, 1}, orange{0.96, 0.71, 0.67, 1}, green{0.65, 0.89, 0.63, 1};
        CHyprColor  cyan{0.66, 0.84, 0.91, 1}, blue{0.54, 0.71, 0.98, 1}, magenta{0.96, 0.76, 0.91, 1};
        std::string name   = "default";
        std::string path;
        long        mtime  = 0;
        double      lastCheck = 0;
        uint64_t    generation = 1;
    };
    inline STheme theme;
    void          themeLoad(bool force = false);
    CHyprColor    mixc(const CHyprColor& a, const CHyprColor& b, double t);
    CHyprColor    withA(const CHyprColor& c, double a);

    // ------------------------------------------------------------------ settings
    struct SSettings {
        double gridSpacing    = 26.0;  // logical px at zoom 1
        double dotRadius      = 1.15;  // logical px
        double lightRadius    = 300.0; // logical px
        double lightStrength  = 1.0;
        double minZoom        = 0.04;
        double maxZoom        = 3.0;
        double snapDistance   = 12.0;  // screen px
        double snapGap        = 16.0;  // canvas px gap when snapping next to windows
        bool   flyOnClick     = true;
        bool   swipePan       = true;
        bool   terminateConfirm    = true;
        bool   sound          = true;
        double volume         = 0.55;
        bool   followFocus    = true;
        std::string claudeCmd = "claude";
    };
    inline SSettings cfg;

    // ------------------------------------------------------------------ canvas
    struct SCanvasWin {
        PHLWINDOWREF w;
        bool         nativeFloat = false; // stays floating when leaving canvas
        // scripted motion (transitions / tiling / placement)
        bool   anim = false;
        CBox   animFrom, animTo; // canvas-space boxes
        double animT0 = 0, animDur = 0.6, animDelay = 0;
        bool   animResize = false;
        // visual effects
        double lift = 0;      // holographic transition glow 0..1
        double liftT0 = -1;   // when lift started
        double hover = 0, hoverGoal = 0;
        double selected = 0, selectedGoal = 0;
        double lock = 0, lockGoal = 0; // killing-mode lock-on
        double spawnT0 = -1;  // materialize effect start
        // kill (killing mode)
        int    kill   = 0; // 0 none, 1 captured + hidden (closing), 2 dissolving after close
        double killT0 = 0;
        bool   captureReq = false;
        bool   captured   = false;
        SP<Render::IFramebuffer> snap;
        CBox                     snapBox; // canvas-space box of the captured texture
        Vector2D                 impactUV{0.5, 0.5};
        double                   ashAcc = 0; // fractional ash particles carried between frames
    };

    struct SFlight {
        bool     active = false;
        double   t0 = 0, dur = 1;
        Vector2D c0, c1;
        double   w0 = 1, w1 = 1; // viewport widths (canvas units)
        double   rho = 1.35;
        // derived
        double   S = 0, r0 = 0, u1 = 0;
        bool     pureZoom = false;
        void     setup(const Vector2D& ca, double wa, const Vector2D& cb, double wb, double now, double speed = 1.0);
        bool     eval(double now, Vector2D& c, double& w) const; // returns false when finished
    };

    struct SCanvas {
        PHLWORKSPACEREF ws;
        std::string     wsName;
        bool            active = false;

        // camera: canvas point shown at the monitor center
        Vector2D cam{0, 0};
        Vector2D camApplied{0, 0}; // window logical positions are consistent with this
        double   zoom = 1.0;
        double   zoomApplied = 1.0;
        // spring targets
        Vector2D camGoal{0, 0};
        double   zoomGoal = 1.0;
        Vector2D zoomAnchor; // screen-local point that stays fixed while zooming toward goal
        bool     zoomAnchored = false;
        bool     springing    = false;
        double   zoomVel      = 0;
        Vector2D autopan{0, 0}; // screen px/s while dragging a window into an edge
        // inertia
        Vector2D velocity{0, 0};
        bool     inertia = false;
        SFlight  flight;
        std::function<void()> onFlightDone;

        // overview
        bool     overview = false;
        Vector2D preOverviewCam;
        double   preOverviewZoom = 1.0;

        // transition
        int      transition = 0; // +1 entering canvas, -1 leaving
        double   transT0    = 0;
        double   transDur   = 1.0;
        Vector2D transOrigin; // monitor-local logical
        double   breath = 0;  // extra zoom factor offset during transition

        // shake (killing-mode impacts)
        double   shake = 0;
        Vector2D shakeOffset;

        std::vector<SCanvasWin> wins;

        SCanvasWin* find(PHLWINDOW w);
        SCanvasWin& ensure(PHLWINDOW w);
        void        prune();
    };

    struct SState {
        std::vector<UP<SCanvas>> canvases;
        bool                     unloading = false;
        double                   lastFrame = 0;
        Vector2D                 cursor;         // global logical
        Vector2D                 lastLightPos{-1e9, -1e9};
        double                   lastBlurDirty = 0;
        std::unordered_map<MONITORID, double> lastStep;
    };
    inline SState* g = nullptr;

    SCanvas*   canvasFor(PHLWORKSPACE ws, bool create = false);
    SCanvas*   canvasForWindow(PHLWINDOW w);
    SCanvas*   activeCanvasOn(PHLMONITOR m); // visible canvas workspace on monitor (active or transitioning)
    SCanvas*   cursorCanvas();              // canvas under the cursor
    PHLMONITOR canvasMonitor(SCanvas* c);
    Vector2D   monCenter(PHLMONITOR m); // global logical
    bool       isCanvasWindow(PHLWINDOW w, SCanvas** out = nullptr);
    std::vector<PHLWINDOW> canvasWindows(SCanvas* c, bool includeKilled = false); // mapped canvas windows, stacking order
    double     effZoom(SCanvas* c); // zoom incl. transition breath
    // coordinate helpers (global logical <-> canvas <-> screen)
    Vector2D   screenToCanvas(SCanvas* c, const Vector2D& screenGlobal);
    Vector2D   canvasToScreen(SCanvas* c, const Vector2D& canvasPt);
    CBox       canvasBoxOf(SCanvas* c, PHLWINDOW w); // window full box in canvas coords (window geometry, no border)
    CBox       screenBoxOfCanvas(SCanvas* c, const CBox& canvasBox); // global logical screen box
    Vector2D   screenToLogical(SCanvas* c, const Vector2D& screenGlobal);

    // canvas operations
    void canvasToggle(PHLWORKSPACE ws, std::optional<bool> on = std::nullopt);
    void canvasRebindWorkspace(PHLWORKSPACE ws);
    void canvasEnter(SCanvas* c);
    void canvasLeave(SCanvas* c);
    void canvasApplyCamera(SCanvas* c, bool force = false);
    void canvasStep(PHLMONITOR m, double dt);
    bool canvasAnimating(SCanvas* c);
    void canvasPanBy(SCanvas* c, const Vector2D& screenDelta); // immediate
    void canvasZoomAt(SCanvas* c, const Vector2D& screenGlobal, double factor, bool animate);
    void canvasSetZoom(SCanvas* c, double z, std::optional<Vector2D> anchorGlobal, bool animate);
    void canvasFlyTo(SCanvas* c, const Vector2D& cam, double zoom, double speed = 1.0, std::function<void()> done = nullptr);
    void canvasFit(SCanvas* c, bool toggle);
    void canvasFocusWindow(SCanvas* c, PHLWINDOW w, bool zoomTo1);
    void canvasEnsureVisible(SCanvas* c, PHLWINDOW w);
    CBox canvasContentBounds(SCanvas* c);
    void canvasTileWindows(SCanvas* c, const std::vector<PHLWINDOW>& ws, const CBox& canvasArea);
    void canvasMoveWindowCanvas(SCanvas* c, PHLWINDOW w, const CBox& canvasBox, bool configure);
    void canvasOnWindowOpenEarly(PHLWINDOW w);
    void canvasOnWindowOpen(PHLWINDOW w);
    void canvasOnWindowClose(PHLWINDOW w);
    void canvasOnWindowMoveToWorkspace(PHLWINDOW w, PHLWORKSPACE ws);
    void canvasOnFocus(PHLWINDOW w);
    void canvasOnDragMotion();
    void canvasOnDragEnd();
    bool navMode(SCanvas* c); // zoom != 1 or flying -> plugin owns the mouse
    void canvasCleanupAll();
    inline std::optional<CBox> g_pendingPlacement; // canvas-space box for the next new window
    inline double              g_pendingPlacementT = 0;
    inline PHLWORKSPACEREF     g_pendingPlacementWs;

    // snapping
    struct SSnapGuide {
        Vector2D a, b; // canvas coords
        double   t0 = 0;
    };
    inline std::vector<SSnapGuide> g_guides;
    inline double                  g_guidesT = 0;
    CBox snapMove(SCanvas* c, PHLWINDOW w, const CBox& raw, bool guides);
    CBox snapResize(SCanvas* c, PHLWINDOW w, const CBox& raw, const CBox& start, bool guides);

    // transformer
    class CCanvasTransformer : public Render::IWindowTransformer {
      public:
        CCanvasTransformer(PHLWINDOWREF w) : m_window(w) {}
        virtual ~CCanvasTransformer() = default;
        virtual Render::SWindowTransformBuffer transform(Render::CRenderContext& ctx, const Render::SWindowTransformBuffer& in,
                                                         const Render::SWindowTransformContext& context) override;
        virtual int  priority() const override { return 100; }
        virtual bool active() const override;
        virtual bool allocatesOutputBuffer() const override;
        virtual CBox transformedExtents(const CBox& currentBox) const override;
        virtual CBox sourceBoxForOutput(const CBox& outputBox, const CBox& inputBox) const override;
        virtual CBox transformBoxForDamage(const CBox& currentBox) const override;
        PHLWINDOWREF m_window;
    };
    struct SWinXform {
        bool     any    = false;
        double   scale  = 1.0;       // total scale
        Vector2D origin;             // scale origin (monitor-local logical)
        Vector2D offset;             // extra translation (logical)
        bool     effect = false;     // needs shader pass
        double   lift = 0, hover = 0, selected = 0, lock = 0, spawn = -1;
        bool     hidden = false;     // killed: draw nothing
        bool     capture = false;
    };
    SWinXform winXform(PHLWINDOW w, PHLMONITOR m);
    void      ensureTransformers();
    void      removeAllTransformers();
    void      renderInit();
    void      renderDestroy();
    void      damageLight(PHLMONITOR m, const Vector2D& localPos, bool full);
    void      onCursorMoved(const Vector2D& oldPos, const Vector2D& newPos);

    // ------------------------------------------------------------------ GL
    struct SProgram {
        SP<CShader>                            shader;
        std::unordered_map<std::string, GLint> loc;
        bool                                   ok = false;
        GLint                                  u(const char* name);
    };
    bool     glInit();
    void     glDestroy();
    bool     glReady();
    // projection for a pixel box (monitor-local pixels)
    Mat3x3   projFor(Render::CRenderContext& ctx, const CBox& pixelBox);
    // iterate damage rects with scissor set
    void     forDamage(Render::CRenderContext& ctx, const CBox& pixelBounds, const std::function<void()>& draw);
    float    pxScale(Render::CRenderContext& ctx);

    // primitives (coords: monitor-local logical px; drawn in pixel space)
    enum ePrimMode : int {
        PRIM_GLOW = 0,     // radial gaussian glow: params.x = sigma fraction
        PRIM_RING = 1,     // ring: params.x radius, params.y thickness
        PRIM_RRECT_LINE = 2, // rounded rect outline + glow
        PRIM_RRECT_FILL = 3,
        PRIM_SEGMENT = 4,  // capsule line with glow
        PRIM_DASHRECT = 5, // marching ants rect
        PRIM_RETICLE = 6,  // lock-on reticle
        PRIM_DISC = 7,     // AA solid disc
        PRIM_ELLIPSE_FILL = 8,
        PRIM_SHADOW       = 9, // soft drop shadow: box inset by glow, round = corner radius
    };
    struct SPrim {
        int        mode = PRIM_GLOW;
        CBox       box;              // logical local box of the quad
        CHyprColor color{1, 1, 1, 1};
        CHyprColor color2{1, 1, 1, 0};
        Vector2D   a, b;             // segment endpoints (logical local)
        double     radius = 0, thick = 1, glow = 0, round = 0, intensity = 1, time = 0, dash = 8;
        bool       additive = false;
    };
    void drawPrim(Render::CRenderContext& ctx, const SPrim& p);

    struct SRibbonPt {
        Vector2D p;   // logical local
        float    w;   // half width logical
        float    a;   // alpha 0..1
        float    t;   // along 0(head)..1(tail)
    };
    void drawRibbon(Render::CRenderContext& ctx, const std::vector<SRibbonPt>& pts, const CHyprColor& c0, const CHyprColor& c1, double softness, bool additive);

    struct SParticleGPU {
        float x, y, r, soft; // logical local
        float cr, cg, cb, ca; // premultiplied
    };
    void drawParticles(Render::CRenderContext& ctx, const std::vector<SParticleGPU>& ps, bool additive);

    struct SCapsule {
        float x0, y0, x1, y1, r0, r1; // pixel coords
        float cr, cg, cb, ca;         // premultiplied
    };
    // blend: 0 premultiplied over, 1 additive, 2 lighten (GL_MAX, for translucent strokes)
    void drawCapsules(Render::CRenderContext& ctx, const std::vector<SCapsule>& caps, const CBox& pixelBounds, int blend = 0);
    void drawPolygon(Render::CRenderContext& ctx, const std::vector<Vector2D>& localPts, const CHyprColor& color); // convex fill, straight alpha

    // textured quad with effects
    enum eTexFx : int {
        TEXFX_PLAIN = 0,
        TEXFX_DISSOLVE = 1,
        TEXFX_HOLO = 2,
        TEXFX_DOWNSCALE = 3,
    };
    struct STexDraw {
        SP<Render::ITexture> tex;
        CBox                 box;         // logical local destination
        CBox                 uv{0, 0, 1, 1};
        float                alpha   = 1.0;
        int                  fx      = TEXFX_PLAIN;
        float                progress = 0;  // dissolve progress / holo intensity
        Vector2D             impact{0.5, 0.5};
        float                seed = 0;
        float                time = 0;
        Vector2D             texel{0, 0};  // 1/size, for downscale
        float                lod  = 1;     // downscale factor
        float                hover = 0, selected = 0, lock = 0, spawn = -1;
        bool                 pixelBox = false; // box given in pixels already
    };
    void drawTex(Render::CRenderContext& ctx, const STexDraw& d);
    void drawTexSimple(Render::CRenderContext& ctx, SP<Render::ITexture> tex, const CBox& logicalBox, float a = 1.0f);

    // background grid
    struct SGridParams {
        Vector2D monSize;      // logical
        Vector2D cam;
        double   zoom = 1;
        Vector2D light;        // local logical
        double   lightOn = 1;  // 0..1
        double   time = 0;
        double   reveal = -1;  // radius (logical) of reveal wave, <0 = fully visible
        int      revealMode = 1;
        Vector2D revealOrigin;
        double   alpha = 1;
        double   boost = 0;    // global extra brightness (transition shimmer)
        CBox     clip;         // pixel clip (unused)
    };
    void drawGrid(Render::CRenderContext& ctx, const SGridParams& p);

    // ------------------------------------------------------------------ text / cairo
    SP<Render::ITexture> cairoToTexture(cairo_surface_t* s);
    struct STextTex {
        SP<Render::ITexture> tex;
        Vector2D             size; // logical
        std::string          key;
    };
    STextTex textTexture(const std::string& text, const std::string& font, double sizePt, const CHyprColor& col, double scale, int maxWidth = 0,
                         bool bold = false);

    // ------------------------------------------------------------------ input
    void inputInit();
    void inputDestroy();
    bool inputOwnsMouse();
    void setCursorShape(const std::string& name);
    void clearCursorShape();
    uint32_t mods(); // bitmask of the MOD_* values below
    constexpr uint32_t MOD_SHIFT = 1, MOD_CTRL = 4, MOD_ALT = 8, MOD_META = 64;

    void inputClearHover();
    void inputForgetCanvas(SCanvas* c);

    // region selection
    struct SSelection {
        int                       state = 0; // 0 none, 1 armed, 2 dragging, 3 done (tooltip shown)
        Vector2D                  a, b;      // global logical
        PHLMONITORREF             mon;
        std::vector<PHLWINDOWREF> wins;
        double                    t0 = 0, doneT = 0;
        bool                      hidden = false; // hidden while a screenshot is taken
    };
    inline SSelection g_sel;
    CBox selRect(); // normalized, global logical
    void selectBegin(); // enter selection mode
    void selectCancel();
    bool selectActive();

    // ------------------------------------------------------------------ overlay & effects
    void damageOverlay(PHLMONITOR m);
    bool effectsActive(PHLMONITOR m);
    void effectsStep(PHLMONITOR m, double dt);
    void drawEffects(Render::CRenderContext& ctx, PHLMONITOR m, int layer); // 0 = above windows
    void addRipple(PHLMONITOR m, const Vector2D& localPos, const CHyprColor& c, double maxR, double dur);

    // killing mode (close windows with the arrow)
    void terminateArm(SCanvas* c);
    void terminateLaunch(SCanvas* c, const std::vector<PHLWINDOW>& targets, const Vector2D& fromGlobal);
    bool terminateActive();
    bool terminateArmed();
    void terminateDisarm();
    void terminateOnCapture(PHLWINDOW w);

    // audio
    struct SWhistleSample {
        double t;      // seconds
        double speed;  // normalized 0..1
    };
    void audioPlayWhistle(const std::vector<SWhistleSample>& curve, const std::vector<double>& impacts, double duration);
    void audioPlayClick(double pitch = 1.0);
    void audioStopAll();
    void audioSetMode(const std::string& mode); // on | off | toggle

    // ------------------------------------------------------------------ whiteboard
    void wbInit();
    void wbDestroy();
    void wbToggle(SCanvas* c);
    bool wbActive();
    bool wbActiveOn(PHLMONITOR m);
    bool wbHasContent(SCanvas* c);
    void wbDraw(Render::CRenderContext& ctx, PHLMONITOR m, SCanvas* c, bool aboveWindows);
    void wbDrawUI(Render::CRenderContext& ctx, PHLMONITOR m);
    bool wbMouseButton(uint32_t button, bool pressed);
    bool wbMouseMove(const Vector2D& globalPos);
    bool wbAxis(const IPointer::SAxisEvent& e);
    bool wbKey(uint32_t keycode, bool pressed);
    void wbStep(double dt);
    bool wbAnimating();
    void wbGlassBoxes(PHLMONITOR m, std::vector<std::pair<CBox, double>>& out);
    bool wbOwnsMouse(); // a whiteboard gesture is in progress
    double wbBottomInset(PHLMONITOR m); // room taken by the toolbar at the bottom (for hints)

    // cairo helpers (ui.cpp), shared with the whiteboard
    void     cairoRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r);
    void     cairoGlassPanel(cairo_t* cr, double w, double h, double r, const CHyprColor& accent);
    void     cairoIcon(cairo_t* cr, const std::string& name, double cx, double cy, double s, const CHyprColor& c);
    Vector2D cairoTextSize(const std::string& text, const std::string& font, double px, bool bold = false);
    void     cairoText(cairo_t* cr, const std::string& text, const std::string& font, double px, double x, double y, const CHyprColor& c, bool bold = false);

    // ------------------------------------------------------------------ UI (tooltip / prompt / hints)
    struct SButton {
        std::string id, label, icon;
        CBox        box; // logical local
        double      hover = 0;
        bool        danger = false;
    };
    void uiDraw(Render::CRenderContext& ctx, PHLMONITOR m);
    void uiGlassBoxes(PHLMONITOR m, std::vector<std::pair<CBox, double>>& out); // panels that get frosted glass
    bool uiMouseMove(const Vector2D& globalPos);
    bool uiMouseButton(uint32_t button, bool pressed);
    bool uiKey(uint32_t keycode, bool pressed);
    bool uiActive();
    bool uiAnimating();
    void uiStep(double dt);
    void uiHint(const std::string& text, double seconds = 2.2, bool danger = false);
    void uiShowSelectionTooltip(PHLMONITOR m, const CBox& screenRectGlobal, const std::vector<PHLWINDOW>& wins);
    void uiHideTooltip();
    void uiDestroy();
    std::string keyToUtf8(uint32_t keycode);
    uint32_t    keyToSym(uint32_t keycode);

    // claude
    void sendToClaude(const std::string& imagePath, const std::string& prompt, const CBox& canvasNear, SCanvas* c);

    // main-thread task queue (for worker threads)
    void runOnMain(std::function<void()> fn);
    // detached worker threads; the plugin waits for them before it is unmapped
    inline std::atomic<int> g_workers{0};
    void startWorker(std::function<void()> fn);
    // run a program on a worker (no shell), then call done(ok) on the main thread
    void runCmdAsync(std::vector<std::string> args, std::function<void(bool)> done, const std::string& stdoutFile = "");
    // true when the pointer is over a top/overlay layer surface (bar, launcher, notifications)
    bool pointerOverLayer(const Vector2D& globalPos);
    void waitWorkers(double timeoutSec);
    void mainQueueInit();
    void mainQueueDestroy();
}

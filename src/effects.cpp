// Effects drawn above the windows: click ripples, snap guides, the transition scan ring,
// and killing mode (lock-on, an arrow flight with a comet tail, impacts, dissolve into ash).
#include "globals.hpp"

#include <random>

using namespace Render;

namespace hc {

    // ------------------------------------------------------------------ state
    struct SRipple {
        MONITORID  mon = -1;
        Vector2D   pos; // monitor-local logical
        CHyprColor col;
        double     maxR = 80, dur = 0.5, t0 = 0;
    };

    enum eParticleKind : uint8_t {
        PK_SPARK,
        PK_EMBER,
        PK_ASH,
        PK_SMOKE,
    };
    struct SParticle {
        SCanvas*   c = nullptr; // canvas whose coordinates p/v are in (nullptr: global logical)
        Vector2D   p, v;
        double     age = 0, life = 1, r = 2, seed = 0;
        CHyprColor col;
        uint8_t    kind = PK_SPARK;
    };

    struct SKillTarget {
        PHLWINDOWREF w;
        Vector2D     hit; // canvas coords
        double       tHit    = 0;
        bool         done    = false;
        double       closeT  = 0;
    };

    struct SKillMode {
        int                       state = 0; // 0 idle, 1 armed, 2 charging/flying
        SCanvas*                  c     = nullptr;
        double                    armT0 = 0;
        std::vector<PHLWINDOWREF> armed;
        double                    launchT = 0, t0 = 0, duration = 0;
        std::vector<Vector2D>     pts;  // dense path (canvas coords)
        std::vector<double>       tAt;  // flight time at each sample
        std::vector<double>       vAt;  // speed (canvas units/s) at each sample
        std::vector<SKillTarget>  targets;
        Vector2D                  home;
        double                    vmax = 1;
        double                    lastEmit = 0;
        bool                      homeFlash = false;
    };

    static std::vector<SRipple>   s_ripples;
    static std::vector<SParticle> s_particles;
    static SKillMode                  s_kill;
    static std::mt19937           s_rng(77);
    static constexpr double       CHARGE = 0.55;  // matches the whistle lead-in
    static constexpr double       DISSOLVE = 1.45;

    static double rnd(double a, double b) {
        return std::uniform_real_distribution<double>(a, b)(s_rng);
    }

    static Vector2D toLocal(SCanvas* c, PHLMONITOR m, const Vector2D& p) {
        if (c)
            return canvasToScreen(c, p) - m->m_position;
        return p - m->m_position;
    }

    void effectsInit() {
        s_ripples.clear();
        s_particles.clear();
        s_kill = {};
    }

    void effectsDestroy() {
        // restore anything we hid mid-kill
        if (g) {
            for (auto& c : g->canvases) {
                for (auto& cw : c->wins) {
                    cw.lockGoal = cw.lock = 0;
                    if (cw.kill == 1) {
                        if (auto w = cw.w.lock())
                            w->m_ruleApplicator->noAnim().unset(Desktop::Types::PRIORITY_SET_PROP);
                    }
                    cw.kill       = 0;
                    cw.captured   = false;
                    cw.captureReq = false;
                    cw.snap.reset();
                }
            }
        }
        s_ripples.clear();
        s_particles.clear();
        s_kill = {};
    }

    void addRipple(PHLMONITOR m, const Vector2D& localPos, const CHyprColor& c, double maxR, double dur) {
        if (!m)
            return;
        s_ripples.push_back({m->m_id, localPos, c, maxR, dur, now()});
        m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    void damageOverlay(PHLMONITOR m) {
        if (m)
            g_pHyprRenderer->damageMonitor(m);
    }

    // ------------------------------------------------------------------ particles
    static void emitSparks(SCanvas* c, const Vector2D& p, const Vector2D& dir, int n, double speed, double spread) {
        const double z    = c ? effZoom(c) : 1.0;
        const double base = std::atan2(dir.y, dir.x);
        for (int i = 0; i < n; ++i) {
            SParticle s;
            s.c          = c;
            s.p          = p;
            const double a = base + rnd(-spread, spread);
            const double v = speed * rnd(0.25, 1.0) / z;
            s.v          = Vector2D{std::cos(a), std::sin(a)} * v;
            s.life       = rnd(0.25, 0.75);
            s.r          = rnd(1.2, 2.6);
            s.kind       = PK_SPARK;
            s.seed       = rnd(0, 100);
            const double h = rnd(0, 1);
            s.col        = h < 0.45 ? CHyprColor{1.0, 0.16, 0.16, 1} : (h < 0.85 ? CHyprColor{0.78, 0.04, 0.08, 1} : CHyprColor{1.0, 0.72, 0.72, 1});
            s_particles.push_back(s);
        }
    }

    static void emitAsh(SCanvas* c, const CBox& canvasBox, const Vector2D& impactUV, double progress, int n) {
        // particles leave from the burning front, roughly where the shader's threshold sits
        const double aspect = canvasBox.w / std::max(1.0, canvasBox.h);
        const double thr    = progress * 1.75 - 0.08;
        const double front  = std::max(0.0, (thr - 0.36) / 0.9) * std::max(aspect, 1.0);
        const double z      = c ? effZoom(c) : 1.0;
        for (int i = 0; i < n; ++i) {
            const double ang = rnd(0, 2 * M_PI);
            const double d   = front + rnd(-0.07, 0.05);
            Vector2D     uv{impactUV.x + std::cos(ang) * d / std::max(aspect, 1e-3) * (aspect > 1 ? 1.0 : aspect), impactUV.y + std::sin(ang) * d};
            if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1)
                continue;
            SParticle s;
            s.c    = c;
            s.p    = canvasBox.pos() + Vector2D{uv.x * canvasBox.w, uv.y * canvasBox.h};
            s.seed = rnd(0, 1000);
            const double k = rnd(0, 1);
            if (k < 0.30) {
                s.kind = PK_EMBER;
                s.life = rnd(0.5, 1.3);
                s.r    = rnd(1.0, 2.4);
                s.col  = rnd(0, 1) < 0.55 ? CHyprColor{0.85, 0.07, 0.09, 1} : CHyprColor{0.55, 0.02, 0.05, 1};
                s.v    = Vector2D{rnd(-60, 60), rnd(-150, -30)} / z;
            } else if (k < 0.72) {
                s.kind = PK_ASH;
                s.life = rnd(1.1, 2.4);
                s.r    = rnd(1.6, 3.8);
                const double g = rnd(0.16, 0.42);
                s.col  = CHyprColor(g * 1.05, g * 0.95, g * 0.95, 1);
                s.v    = Vector2D{rnd(-40, 40), rnd(-90, -15)} / z;
            } else if (k < 0.93) {
                s.kind = PK_ASH;
                s.life = rnd(1.0, 2.2);
                s.r    = rnd(1.4, 3.2);
                s.col  = CHyprColor{0.035, 0.025, 0.03, 1};
                s.v    = Vector2D{rnd(-35, 35), rnd(-80, -10)} / z;
            } else {
                s.kind = PK_SMOKE;
                s.life = rnd(1.2, 2.0);
                s.r    = rnd(14, 26);
                s.col  = CHyprColor{0.20, 0.03, 0.04, 1};
                s.v    = Vector2D{rnd(-20, 20), rnd(-55, -20)} / z;
            }
            s_particles.push_back(s);
        }
    }

    static void stepParticles(double dt) {
        const double T = now();
        for (auto& s : s_particles) {
            s.age += dt;
            const double z = s.c ? effZoom(s.c) : 1.0;
            switch (s.kind) {
                case PK_SPARK: s.v = s.v * std::exp(-dt * 3.5); break;
                case PK_EMBER: {
                    const Vector2D turb{noise1(s.seed + T * 1.7) * 90, noise1(s.seed * 1.3 + T * 1.3) * 50 - 50};
                    s.v = s.v * std::exp(-dt * 1.4) + turb / z * dt;
                    break;
                }
                case PK_ASH: {
                    // flakes tumble and drift up and sideways
                    const Vector2D turb{noise1(s.seed + T * 0.9) * 110, noise1(s.seed * 0.7 + T * 0.8) * 40 - 35};
                    s.v = s.v * std::exp(-dt * 1.1) + turb / z * dt;
                    break;
                }
                case PK_SMOKE: s.v = s.v * std::exp(-dt * 0.8) + Vector2D{0.0, -20.0 / z * dt}; break;
            }
            s.p = s.p + s.v * dt;
        }
        std::erase_if(s_particles, [](const SParticle& s) { return s.age >= s.life; });
        if (s_particles.size() > 6000)
            s_particles.erase(s_particles.begin(), s_particles.begin() + (s_particles.size() - 6000));
    }

    static void drawParticleSet(CRenderContext& ctx, PHLMONITOR m, bool additive, bool smoke) {
        std::vector<SParticleGPU> out;
        out.reserve(s_particles.size());
        for (auto& s : s_particles) {
            const bool isAdd = s.kind == PK_SPARK || s.kind == PK_EMBER;
            if (isAdd != additive)
                continue;
            if (!additive && ((s.kind == PK_SMOKE) != smoke))
                continue;
            if (s.c && canvasMonitor(s.c) != m)
                continue;
            const Vector2D lp = toLocal(s.c, m, s.p);
            const double   u  = s.age / s.life;
            const double   z  = s.c ? std::sqrt(effZoom(s.c)) : 1.0;
            double         a  = 0, r = s.r * std::max(0.55, z);
            switch (s.kind) {
                case PK_SPARK: a = (1 - u) * (1 - u); break;
                case PK_EMBER: a = std::min(1.0, u * 8) * (1 - u) * (0.7 + 0.3 * std::sin(s.seed + u * 40)); break;
                case PK_ASH:
                    a = std::min(1.0, u * 6) * (1 - u * u) * 0.9;
                    r *= 0.8 + 0.4 * std::abs(std::sin(s.seed + u * 9)); // tumbling flake
                    break;
                case PK_SMOKE:
                    a = std::sin(u * M_PI) * 0.22;
                    r *= 1 + u * 1.5;
                    break;
            }
            if (lp.x < -r || lp.y < -r || lp.x > m->m_size.x + r || lp.y > m->m_size.y + r)
                continue;
            const float soft = s.kind == PK_ASH ? 0.f : (s.kind == PK_SMOKE ? 2.5f : 3.0f);
            const float A    = (float)(a * s.col.a);
            out.push_back({(float)lp.x, (float)lp.y, (float)(s.kind == PK_SPARK || s.kind == PK_EMBER ? r * 2.2 : r), soft, (float)(s.col.r * A), (float)(s.col.g * A),
                           (float)(s.col.b * A), A});
        }
        drawParticles(ctx, out, additive);
    }

    // ------------------------------------------------------------------ arrow path
    static std::vector<Vector2D> catmullRom(const std::vector<Vector2D>& P, int per) {
        std::vector<Vector2D> out;
        if (P.size() < 2)
            return P;
        auto get = [&](int i) { return P[std::clamp(i, 0, (int)P.size() - 1)]; };
        for (int i = 0; i + 1 < (int)P.size(); ++i) {
            const Vector2D p0 = get(i - 1), p1 = get(i), p2 = get(i + 1), p3 = get(i + 2);
            // centripetal parameterization
            auto tj = [](double ti, const Vector2D& a, const Vector2D& b) { return ti + std::pow(std::max(vlen(b - a), 1e-3), 0.5); };
            const double t0 = 0, t1 = tj(t0, p0, p1), t2 = tj(t1, p1, p2), t3 = tj(t2, p2, p3);
            for (int k = 0; k < per; ++k) {
                const double   t  = lerp(t1, t2, (double)k / per);
                const Vector2D A1 = p0 * ((t1 - t) / (t1 - t0)) + p1 * ((t - t0) / (t1 - t0));
                const Vector2D A2 = p1 * ((t2 - t) / (t2 - t1)) + p2 * ((t - t1) / (t2 - t1));
                const Vector2D A3 = p2 * ((t3 - t) / (t3 - t2)) + p3 * ((t - t2) / (t3 - t2));
                const Vector2D B1 = A1 * ((t2 - t) / (t2 - t0)) + A2 * ((t - t0) / (t2 - t0));
                const Vector2D B2 = A2 * ((t3 - t) / (t3 - t1)) + A3 * ((t - t1) / (t3 - t1));
                out.push_back(B1 * ((t2 - t) / (t2 - t1)) + B2 * ((t - t1) / (t2 - t1)));
            }
        }
        out.push_back(P.back());
        return out;
    }

    static std::vector<int> planRoute(const Vector2D& start, const std::vector<Vector2D>& pts) {
        const int        n = pts.size();
        std::vector<int> order;
        std::vector<bool> used(n, false);
        Vector2D          cur = start;
        for (int k = 0; k < n; ++k) {
            int    best = -1;
            double bd   = 1e18;
            for (int i = 0; i < n; ++i) {
                if (used[i])
                    continue;
                const double d = vlen(pts[i] - cur);
                if (d < bd) {
                    bd   = d;
                    best = i;
                }
            }
            used[best] = true;
            order.push_back(best);
            cur = pts[best];
        }
        // 2-opt on the closed tour start -> ... -> start
        auto at = [&](int i) { return i < 0 || i >= n ? start : pts[order[i]]; };
        bool improved = true;
        for (int iter = 0; improved && iter < 50; ++iter) {
            improved = false;
            for (int i = 0; i < n - 1; ++i) {
                for (int j = i + 1; j < n; ++j) {
                    const double d0 = vlen(at(i - 1) - at(i)) + vlen(at(j) - at(j + 1));
                    const double d1 = vlen(at(i - 1) - at(j)) + vlen(at(i) - at(j + 1));
                    if (d1 + 1e-6 < d0) {
                        std::reverse(order.begin() + i, order.begin() + j + 1);
                        improved = true;
                    }
                }
            }
        }
        return order;
    }

    static void buildFlight(SCanvas* c, const Vector2D& homeCanvas, const std::vector<PHLWINDOW>& wins) {
        const double z = c ? effZoom(c) : 1.0;
        s_kill.home    = homeCanvas;
        std::vector<Vector2D> hits;
        std::vector<PHLWINDOW> ws;
        for (auto& w : wins) {
            CBox b = c ? canvasBoxOf(c, w) : CBox{w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT), w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)};
            // stab a little off-centre, towards the upper third, like a thrown dart
            hits.push_back(b.middle() + Vector2D{b.w * rnd(-0.12, 0.12), -b.h * rnd(0.02, 0.16)});
            ws.push_back(w);
        }
        const auto order = planRoute(homeCanvas, hits);

        // control points: a vertical launch, a sweeping arc into every target, then home
        std::vector<Vector2D> ctrl;
        std::vector<int>      hitCtrlIdx;
        ctrl.push_back(homeCanvas);
        ctrl.push_back(homeCanvas + Vector2D{0.0, -150.0 / z});
        Vector2D prev  = ctrl.back();
        int      side  = 1;
        for (int k : order) {
            const Vector2D h   = hits[k];
            const Vector2D d   = h - prev;
            const double   L   = vlen(d);
            const Vector2D nrm = vperp(vnorm(d));
            // arc out to one side, then come in straight for the stab
            const Vector2D mid = prev + d * 0.45 + nrm * (L * 0.28 * side);
            const Vector2D pre = h - vnorm(h - mid) * std::min(L * 0.25, 140.0 / z);
            ctrl.push_back(mid);
            ctrl.push_back(pre);
            hitCtrlIdx.push_back(ctrl.size());
            ctrl.push_back(h);
            // overshoot through the window
            ctrl.push_back(h + vnorm(h - pre) * (110.0 / z));
            prev = ctrl.back();
            side = -side;
        }
        {
            const Vector2D d   = homeCanvas - prev;
            const Vector2D nrm = vperp(vnorm(d));
            ctrl.push_back(prev + d * 0.5 + nrm * (vlen(d) * 0.22 * side));
            ctrl.push_back(homeCanvas + Vector2D{0.0, -60.0 / z});
            ctrl.push_back(homeCanvas);
        }

        const int per = 28;
        s_kill.pts    = catmullRom(ctrl, per);
        const int  N  = s_kill.pts.size();

        // speed from curvature: fast on straights and into the stab, slower in the turns
        const double vmax = 3300.0 / z, vmin = 900.0 / z;
        std::vector<double> v(N, vmax);
        for (int i = 1; i + 1 < N; ++i) {
            const Vector2D a = s_kill.pts[i] - s_kill.pts[i - 1], b = s_kill.pts[i + 1] - s_kill.pts[i];
            const double   la = vlen(a), lb = vlen(b);
            if (la < 1e-6 || lb < 1e-6)
                continue;
            const double ang = std::acos(std::clamp(vdot(a, b) / (la * lb), -1.0, 1.0));
            const double k   = ang / ((la + lb) * 0.5) * z; // curvature in screen terms
            v[i]             = std::clamp(vmax / (1.0 + k * 55.0), vmin, vmax);
        }
        v[0] = vmin * 0.6;
        v[N - 1] = vmin * 0.5;
        // limit acceleration both ways so the motion is smooth
        const double amax = 9000.0 / z;
        for (int i = 1; i < N; ++i) {
            const double ds = vlen(s_kill.pts[i] - s_kill.pts[i - 1]);
            v[i]            = std::min(v[i], std::sqrt(v[i - 1] * v[i - 1] + 2 * amax * ds));
        }
        for (int i = N - 2; i >= 0; --i) {
            const double ds = vlen(s_kill.pts[i + 1] - s_kill.pts[i]);
            v[i]            = std::min(v[i], std::sqrt(v[i + 1] * v[i + 1] + 2 * amax * 1.4 * ds));
        }
        s_kill.tAt.assign(N, 0);
        for (int i = 1; i < N; ++i) {
            const double ds = vlen(s_kill.pts[i] - s_kill.pts[i - 1]);
            s_kill.tAt[i]   = s_kill.tAt[i - 1] + ds / std::max(1e-3, (v[i] + v[i - 1]) * 0.5);
        }
        s_kill.vAt      = v;
        s_kill.vmax     = vmax;
        s_kill.duration = s_kill.tAt.back();

        s_kill.targets.clear();
        for (size_t j = 0; j < order.size(); ++j) {
            SKillTarget t;
            t.w   = ws[order[j]];
            t.hit = hits[order[j]];
            const int idx = std::min(N - 1, hitCtrlIdx[j] * per);
            t.tHit = s_kill.tAt[idx];
            s_kill.targets.push_back(t);
        }
    }

    static Vector2D pathAt(double t, Vector2D* dir = nullptr, double* speed = nullptr) {
        const auto& T = s_kill.tAt;
        const auto& P = s_kill.pts;
        if (P.empty())
            return {};
        if (t <= 0) {
            if (dir)
                *dir = vnorm(P[std::min<size_t>(1, P.size() - 1)] - P[0]);
            if (speed)
                *speed = s_kill.vAt.empty() ? 0 : s_kill.vAt[0];
            return P[0];
        }
        if (t >= T.back()) {
            if (dir)
                *dir = vnorm(P.back() - P[P.size() - 2]);
            if (speed)
                *speed = 0;
            return P.back();
        }
        const size_t hi = std::upper_bound(T.begin(), T.end(), t) - T.begin();
        const size_t lo = hi - 1;
        const double u  = (t - T[lo]) / std::max(1e-9, T[hi] - T[lo]);
        if (dir)
            *dir = vnorm(P[hi] - P[lo]);
        if (speed)
            *speed = lerp(s_kill.vAt[lo], s_kill.vAt[hi], u);
        return lerpv(P[lo], P[hi], u);
    }

    // ------------------------------------------------------------------ killing mode control
    bool terminateActive() {
        return s_kill.state == 2;
    }
    bool terminateArmed() {
        return s_kill.state == 1;
    }

    void terminateDisarm() {
        if (s_kill.state != 1)
            return;
        if (s_kill.c) {
            for (auto& cw : s_kill.c->wins)
                cw.lockGoal = 0;
        }
        s_kill.state = 0;
        s_kill.armed.clear();
        uiHint("Killing mode off", 1.2);
        audioPlayClick(0.7);
    }

    static std::vector<PHLWINDOW> canvasTargets(SCanvas* c) {
        std::vector<PHLWINDOW> out;
        auto                   ws = c->ws.lock();
        for (auto& w : Desktop::windowState()->windows()) {
            if (w->m_workspace != ws || !w->mapped() || w->isHidden())
                continue;
            if (!isCanvasWindow(w))
                continue;
            if (auto cw = c->find(w); cw && cw->kill)
                continue;
            out.push_back(w);
        }
        return out;
    }

    void terminateArm(SCanvas* c) {
        if (!c)
            return;
        if (s_kill.state == 2)
            return;
        if (s_kill.state == 1) {
            // second press: fire at everything locked
            std::vector<PHLWINDOW> ws;
            for (auto& w : s_kill.armed) {
                if (auto l = w.lock())
                    ws.push_back(l);
            }
            for (auto& cw : c->wins)
                cw.lockGoal = 0;
            s_kill.state = 0;
            terminateLaunch(c, ws, g->cursor);
            return;
        }
        auto ws = canvasTargets(c);
        if (ws.empty()) {
            uiHint("Nothing to close here", 1.5);
            return;
        }
        if (!c->overview)
            canvasFit(c, false);
        if (!cfg.terminateConfirm) {
            terminateLaunch(c, ws, g->cursor);
            return;
        }
        s_kill       = {};
        s_kill.state = 1;
        s_kill.c     = c;
        s_kill.armT0 = now();
        for (auto& w : ws) {
            s_kill.armed.push_back(w);
            c->ensure(w).lockGoal = 1;
        }
        uiHint(std::format("Killing mode  ·  {} window{} locked  ·  press Super+Delete again to fire  ·  Esc to cancel", ws.size(), ws.size() == 1 ? "" : "s"), 6.0, true);
        audioPlayClick(0.55);
        if (auto m = canvasMonitor(c))
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    void terminateLaunch(SCanvas* c, const std::vector<PHLWINDOW>& targets, const Vector2D& fromGlobal) {
        if (targets.empty() || s_kill.state == 2)
            return;
        if (c && !c->active)
            c = nullptr;
        uiHint("", 0); // drop the "armed" hint
        s_kill.state   = 2;
        s_kill.c       = c;
        s_kill.launchT = now();
        s_kill.t0      = s_kill.launchT + CHARGE;
        s_kill.homeFlash = false;
        const Vector2D home = c ? screenToCanvas(c, fromGlobal) : fromGlobal;
        buildFlight(c, home, targets);
        for (auto& t : s_kill.targets) {
            if (c) {
                if (auto w = t.w.lock())
                    c->ensure(w).lockGoal = 1;
            }
        }
        // whistle: speed normalized to the fastest stretch
        std::vector<SWhistleSample> curve;
        const int                   N = s_kill.tAt.size();
        for (int i = 0; i < N; i += 2)
            curve.push_back({s_kill.tAt[i], s_kill.vAt[i] / s_kill.vmax});
        std::vector<double> impacts;
        for (auto& t : s_kill.targets)
            impacts.push_back(t.tHit);
        audioPlayWhistle(curve, impacts, s_kill.duration);
        log(std::format("killing mode launched: {} targets, flight {:.2f}s", s_kill.targets.size(), s_kill.duration));
        if (auto m = c ? canvasMonitor(c) : State::monitorState()->query().vec(fromGlobal).run())
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }

    static void impact(SKillTarget& t, const Vector2D& dir) {
        t.done   = true;
        auto w   = t.w.lock();
        SCanvas* c = s_kill.c;
        emitSparks(c, t.hit, dir, 70, 1400, 0.65);
        emitSparks(c, t.hit, dir * -1.0, 25, 700, 1.4);
        if (c) {
            c->shake = std::max(c->shake, 7.0);
            if (auto m = canvasMonitor(c))
                addRipple(m, toLocal(c, m, t.hit), CHyprColor{0.95, 0.1, 0.14, 1}, 230 * std::sqrt(effZoom(c)), 0.5);
        } else if (auto m = State::monitorState()->query().vec(t.hit).run())
            addRipple(m, t.hit - m->m_position, CHyprColor{0.95, 0.1, 0.14, 1}, 230, 0.5);
        if (!w)
            return;
        if (c && isCanvasWindow(w)) {
            auto& cw      = c->ensure(w);
            const CBox b  = canvasBoxOf(c, w);
            cw.kill       = 1;
            cw.killT0     = now();
            cw.captureReq = true;
            cw.captured   = false;
            cw.lockGoal   = 0;
            cw.impactUV   = Vector2D{clamp01((t.hit.x - b.x) / std::max(1.0, b.w)), clamp01((t.hit.y - b.y) / std::max(1.0, b.h))};
            t.closeT      = now();
            g_pHyprRenderer->damageWindow(w);
        } else {
            // not on a canvas: no snapshot, just close it
            w->sendClose();
        }
    }

    // called from the render pass once the window's pixels were copied
    void terminateOnCapture(PHLWINDOW w) {
        if (!w)
            return;
        w->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
        PHLWINDOWREF wr = w;
        runOnMain([wr] {
            if (auto l = wr.lock())
                l->sendClose();
        });
    }

    // ------------------------------------------------------------------ stepping
    bool effectsActive(PHLMONITOR m) {
        if (!s_ripples.empty() || !s_particles.empty() || s_kill.state != 0)
            return true;
        if (now() - g_guidesT < 0.4 || !g_guides.empty())
            return true;
        if (g) {
            for (auto& c : g->canvases) {
                if (c->transition != 0)
                    return true;
                for (auto& cw : c->wins) {
                    if (cw.kill)
                        return true;
                }
            }
        }
        return false;
    }

    void effectsStep(PHLMONITOR m, double dt) {
        const double T = now();
        std::erase_if(s_ripples, [T](const SRipple& r) { return T - r.t0 > r.dur; });

        // particles are global: step them once per frame on the first monitor
        static double lastParticleStep = 0;
        if (T - lastParticleStep > 0.002) {
            stepParticles(std::min(dt, 0.05));
            lastParticleStep = T;
        }

        // armed: time out
        if (s_kill.state == 1 && T - s_kill.armT0 > 6.0)
            terminateDisarm();

        if (s_kill.state == 2) {
            const double ft = T - s_kill.t0;
            Vector2D     dir;
            double       sp = 0;
            const Vector2D head = pathAt(ft, &dir, &sp);
            // sparks shed from the head while flying
            if (ft > 0 && ft < s_kill.duration) {
                const int n = (int)std::round(dt * 140.0 * clamp01(sp / s_kill.vmax + 0.2));
                if (n > 0)
                    emitSparks(s_kill.c, head, dir * -1.0, n, 260, 0.6);
            }
            for (auto& t : s_kill.targets) {
                if (!t.done && ft >= t.tHit)
                    impact(t, dir);
            }
            if (ft >= s_kill.duration && !s_kill.homeFlash) {
                s_kill.homeFlash = true;
                emitSparks(s_kill.c, s_kill.home, Vector2D{0, -1}, 30, 500, 3.1);
                if (s_kill.c) {
                    if (auto mm = canvasMonitor(s_kill.c))
                        addRipple(mm, toLocal(s_kill.c, mm, s_kill.home), CHyprColor{1.0, 0.25, 0.2, 1}, 90, 0.45);
                }
            }
            if (ft >= s_kill.duration + 0.5) {
                s_kill.state = 0;
                // nothing left: drift back to 100% instead of hovering over an empty overview
                if (SCanvas* c = s_kill.c; c && c->active && canvasWindows(c, false).empty() && c->overview) {
                    c->overview = false;
                    canvasSetZoom(c, 1.0, monCenter(canvasMonitor(c)), true);
                }
            }
        }

        // dissolving windows: ash, timeouts and cleanup
        if (g) {
            for (auto& cu : g->canvases) {
                SCanvas* c = cu.get();
                if (canvasMonitor(c) != m)
                    continue;
                bool prune = false;
                for (auto& cw : c->wins) {
                    if (!cw.kill)
                        continue;
                    const double age = T - cw.killT0;
                    auto         w   = cw.w.lock();
                    if (!cw.captured && age > 0.35) {
                        // never got pixels (offscreen?): close without the dissolve
                        if (w && cw.kill == 1)
                            w->sendClose();
                        cw.kill = 0;
                        prune   = true;
                        continue;
                    }
                    if (cw.captured && age < DISSOLVE) {
                        const double p = age / DISSOLVE;
                        const double sz   = std::sqrt(cw.snapBox.w * cw.snapBox.h) * effZoom(c);
                        const double rate = 340 * std::clamp(sz / 600.0, 0.5, 2.4);
                        cw.ashAcc += dt * rate * std::sin(std::min(1.0, p * 1.15) * M_PI);
                        const int n = (int)cw.ashAcc;
                        cw.ashAcc -= n;
                        if (n > 0)
                            emitAsh(c, cw.snapBox, cw.impactUV, p, n);
                    }
                    if (age > DISSOLVE + 0.1) {
                        if (w && w->mapped() && age < 2.8)
                            continue; // still alive: give the client time to close
                        if (w && w->mapped()) {
                            // it refused (unsaved work?): bring it back
                            w->m_ruleApplicator->noAnim().unset(Desktop::Types::PRIORITY_SET_PROP);
                            cw.lockGoal = 0;
                            uiHint(std::format("“{}” refused to close", w->metadata().title().substr(0, 40)), 2.5, true);
                        }
                        cw.kill     = 0;
                        cw.captured = false;
                        cw.snap.reset();
                        prune = true;
                    }
                }
                if (prune)
                    c->prune();
            }
        }

        if (effectsActive(m))
            g_pHyprRenderer->damageMonitor(m);
    }

    // ------------------------------------------------------------------ drawing
    static void drawGuides(CRenderContext& ctx, PHLMONITOR m, SCanvas* c) {
        if (g_guides.empty() || !c)
            return;
        const double T   = now();
        const double age = T - g_guidesT;
        const bool   dragging = g_layoutManager->dragController()->target() != nullptr || inputOwnsMouse();
        double       a   = dragging ? 1.0 : 1.0 - clamp01(age / 0.3);
        if (a <= 0) {
            g_guides.clear();
            return;
        }
        for (auto& gd : g_guides) {
            const Vector2D A = toLocal(c, m, gd.a), B = toLocal(c, m, gd.b);
            SPrim          p;
            p.mode      = PRIM_SEGMENT;
            const double pad = 14;
            p.box       = CBox{std::min(A.x, B.x) - pad, std::min(A.y, B.y) - pad, std::abs(A.x - B.x) + pad * 2, std::abs(A.y - B.y) + pad * 2};
            p.a         = A;
            p.b         = B;
            p.thick     = 1.5;
            p.glow      = 5;
            p.intensity = 0.9;
            p.color     = withA(theme.accent, 0.95 * a);
            p.additive  = true;
            drawPrim(ctx, p);
            for (auto e : {A, B}) {
                SPrim d;
                d.mode   = PRIM_DISC;
                d.box    = CBox{e.x - 5, e.y - 5, 10, 10};
                d.radius = 2.6;
                d.color  = withA(theme.fgBright, 0.9 * a);
                drawPrim(ctx, d);
            }
        }
    }

    static void drawTransitionRing(CRenderContext& ctx, PHLMONITOR m, SCanvas* c) {
        if (!c || c->transition == 0)
            return;
        const double u = clamp01((now() - c->transT0) / c->transDur);
        double       maxD = 0;
        for (auto corner : {Vector2D{0, 0}, Vector2D{m->m_size.x, 0.0}, Vector2D{0.0, m->m_size.y}, m->m_size})
            maxD = std::max(maxD, vlen(corner - c->transOrigin));
        maxD += 120;
        const double R = c->transition > 0 ? maxD * easeOutCubic(std::min(1.0, u * 1.12)) : maxD * easeInOutCubic(std::min(1.0, u * 1.08));
        const double a = std::sin(u * M_PI) * 0.55;
        if (a < 0.01)
            return;
        SPrim p;
        p.mode      = PRIM_RING;
        p.box       = CBox{c->transOrigin.x - R - 40, c->transOrigin.y - R - 40, R * 2 + 80, R * 2 + 80};
        p.radius    = R;
        p.thick     = 1.6;
        p.glow      = 16;
        p.intensity = 0.8;
        p.color     = withA(mixc(theme.accent, theme.cyan, 0.35), a);
        p.additive  = true;
        drawPrim(ctx, p);
        // a soft trailing band behind the front
        SPrim b = p;
        b.radius    = std::max(0.0, R - 46);
        b.thick     = 0.5;
        b.glow      = 30;
        b.intensity = 0.4;
        b.color     = withA(theme.accent, a * 0.35);
        drawPrim(ctx, b);
    }

    static void drawRipples(CRenderContext& ctx, PHLMONITOR m) {
        const double T = now();
        for (auto& r : s_ripples) {
            if (r.mon != m->m_id)
                continue;
            const double u = clamp01((T - r.t0) / r.dur);
            const double R = r.maxR * easeOutCubic(u);
            SPrim        p;
            p.mode      = PRIM_RING;
            p.box       = CBox{r.pos.x - R - 30, r.pos.y - R - 30, R * 2 + 60, R * 2 + 60};
            p.radius    = R;
            p.thick     = 2.0 * (1 - u) + 0.5;
            p.glow      = 10;
            p.intensity = 0.9;
            p.color     = withA(r.col, (1 - u) * (1 - u));
            p.additive  = true;
            drawPrim(ctx, p);
            if (u < 0.35) {
                SPrim f;
                f.mode      = PRIM_GLOW;
                const double fr = r.maxR * 0.55;
                f.box       = CBox{r.pos.x - fr, r.pos.y - fr, fr * 2, fr * 2};
                f.glow      = 4.0;
                f.intensity = (1 - u / 0.35) * 0.8;
                f.color     = withA(r.col, 1);
                f.color2    = CHyprColor{1, 0.95, 0.9, 1};
                f.additive  = true;
                drawPrim(ctx, f);
            }
        }
    }

    static void drawDissolves(CRenderContext& ctx, PHLMONITOR m) {
        if (!g)
            return;
        const double T = now();
        for (auto& cu : g->canvases) {
            SCanvas* c = cu.get();
            if (canvasMonitor(c) != m)
                continue;
            for (auto& cw : c->wins) {
                if (!cw.kill || !cw.captured || !cw.snap)
                    continue;
                const double p = (T - cw.killT0) / DISSOLVE;
                if (p >= 1.05)
                    continue;
                const CBox sb = screenBoxOfCanvas(c, cw.snapBox).translate(-m->m_position);
                STexDraw   d;
                d.tex      = cw.snap->getTexture();
                d.box      = sb;
                d.fx       = TEXFX_DISSOLVE;
                d.progress = std::max(0.0, p);
                d.impact   = cw.impactUV;
                d.seed     = (float)std::fmod(cw.killT0 * 7.31, 10.0);
                d.time     = T;
                d.lod      = effZoom(c) < 1 ? 1.0 / effZoom(c) : 1.0;
                drawTex(ctx, d);
            }
        }
    }

    static void drawLocks(CRenderContext& ctx, PHLMONITOR m) {
        if (s_kill.state != 1 && s_kill.state != 2)
            return;
        SCanvas* c = s_kill.c;
        if (!c || canvasMonitor(c) != m)
            return;
        const double T = now();
        auto drawOne = [&](PHLWINDOW w, double fade) {
            const CBox     sb = screenBoxOfCanvas(c, canvasBoxOf(c, w)).translate(-m->m_position);
            const double   R  = std::clamp(std::min(sb.w, sb.h) * 0.16, 22.0, 64.0);
            const Vector2D ctr = sb.middle();
            SPrim          p;
            p.mode      = PRIM_RETICLE;
            p.box       = CBox{ctr.x - R * 1.6, ctr.y - R * 1.6, R * 3.2, R * 3.2};
            p.radius    = R;
            p.thick     = 1.8;
            p.glow      = 6;
            p.intensity = 1.0;
            p.time      = T + (double)((uintptr_t)w.get() % 97) * 0.37;
            p.color     = CHyprColor(1.0, 0.22, 0.2, 0.95 * fade);
            p.additive  = true;
            drawPrim(ctx, p);
        };
        if (s_kill.state == 1) {
            const double fade = clamp01((T - s_kill.armT0) / 0.25);
            for (auto& wr : s_kill.armed) {
                if (auto w = wr.lock())
                    drawOne(w, fade);
            }
        } else {
            for (auto& t : s_kill.targets) {
                if (t.done)
                    continue;
                if (auto w = t.w.lock())
                    drawOne(w, 1.0);
            }
        }
    }

    static void drawArrow(CRenderContext& ctx, PHLMONITOR m) {
        if (s_kill.state != 2)
            return;
        SCanvas* c = s_kill.c;
        if (c && canvasMonitor(c) != m)
            return;
        const double T  = now();
        const double ft = T - s_kill.t0;
        const double z  = c ? std::sqrt(effZoom(c)) : 1.0;
        const double sc = std::clamp(z, 0.6, 1.2);

        if (ft < 0) {
            // charging at the cursor: contracting rings and a growing red glow
            const double   u = clamp01((T - s_kill.launchT) / CHARGE);
            const Vector2D h = toLocal(c, m, s_kill.home);
            for (int i = 0; i < 2; ++i) {
                const double uu = std::fmod(u * 1.6 + i * 0.5, 1.0);
                const double R  = lerp(120, 8, easeOutCubic(uu));
                SPrim        r;
                r.mode      = PRIM_RING;
                r.box       = CBox{h.x - R - 20, h.y - R - 20, R * 2 + 40, R * 2 + 40};
                r.radius    = R;
                r.thick     = 1.6;
                r.glow      = 8;
                r.intensity = 0.8;
                r.color     = CHyprColor(1.0, 0.15, 0.15, 0.7 * uu);
                r.additive  = true;
                drawPrim(ctx, r);
            }
            SPrim gl;
            gl.mode      = PRIM_GLOW;
            const double G = 30 + 40 * u;
            gl.box       = CBox{h.x - G, h.y - G, G * 2, G * 2};
            gl.glow      = 3.5;
            gl.intensity = 0.4 + 0.6 * u;
            gl.color     = CHyprColor{1.0, 0.12, 0.1, 1};
            gl.color2    = CHyprColor{1.0, 0.8, 0.75, 1};
            gl.additive  = true;
            drawPrim(ctx, gl);
            return;
        }
        if (ft > s_kill.duration)
            return;

        // comet tail, shaped like the pointer's comet: a solid ribbon that tapers and fades
        // toward its end (in arrow red), over a soft glow, with a hot thread near the head
        const double tailT = 0.30;
        std::vector<SRibbonPt> glow, body, core;
        const int              S = 72;
        for (int i = 0; i <= S; ++i) {
            const double u  = (double)i / S; // 0 head .. 1 tail end
            const double tt = ft - u * tailT;
            if (tt < 0)
                break;
            const Vector2D p     = toLocal(c, m, pathAt(tt));
            const double   fade  = u < 0.75 ? lerp(1.0, 0.39, u / 0.75) : lerp(0.39, 0.0, (u - 0.75) / 0.25);
            const double   taper = std::pow(1 - u, 0.8);
            glow.push_back({p, (float)(18 * sc * taper + 3), (float)(fade * 0.9), (float)u});
            body.push_back({p, (float)(5.2 * sc * taper + 0.5), (float)fade, (float)u});
            if (u < 0.3)
                core.push_back({p, (float)(1.5 * sc * (1 - u / 0.3) + 0.3), (float)(1 - u / 0.3), (float)u});
        }
        if (body.size() >= 2) {
            drawRibbon(ctx, glow, CHyprColor{0.95, 0.05, 0.09, 0.42}, CHyprColor{0.55, 0.0, 0.04, 0.42}, 1.0, true);
            drawRibbon(ctx, body, CHyprColor{0.96, 0.12, 0.17, 0.95}, CHyprColor{0.62, 0.02, 0.07, 0.95}, 0.45, false);
            if (core.size() >= 2)
                drawRibbon(ctx, core, CHyprColor{1.0, 0.62, 0.62, 0.9}, CHyprColor{1.0, 0.2, 0.22, 0.0}, 0.5, true);
        }
        // the dart itself
        Vector2D       dir;
        const Vector2D headC = pathAt(ft, &dir);
        const Vector2D h     = toLocal(c, m, headC);
        Vector2D       d     = vnorm(dir);
        std::vector<SRibbonPt> dart = {
            {h + d * (9 * sc), 0.f, 1.f, 0.f},
            {h, (float)(2.6 * sc), 1.f, 0.3f},
            {h - d * (12 * sc), (float)(1.6 * sc), 1.f, 0.7f},
            {h - d * (20 * sc), (float)(3.2 * sc), 1.f, 1.f}, // the fin
            {h - d * (24 * sc), 0.f, 1.f, 1.f},
        };
        drawRibbon(ctx, dart, CHyprColor{1.0, 0.84, 0.82, 1.0}, CHyprColor{0.92, 0.08, 0.13, 1.0}, 0.2, false);
        SPrim gl;
        gl.mode      = PRIM_GLOW;
        const double G = 34 * sc;
        gl.box       = CBox{h.x - G, h.y - G, G * 2, G * 2};
        gl.glow      = 4.5;
        gl.intensity = 0.7;
        gl.color     = CHyprColor{0.95, 0.06, 0.1, 1};
        gl.color2    = CHyprColor{1.0, 0.6, 0.6, 1};
        gl.additive  = true;
        drawPrim(ctx, gl);
    }

    void drawEffects(CRenderContext& ctx, PHLMONITOR m, int layer) {
        if (!g || !m)
            return;
        SCanvas* c = activeCanvasOn(m);
        drawTransitionRing(ctx, m, c);
        drawDissolves(ctx, m);
        drawParticleSet(ctx, m, false, true);  // smoke
        drawParticleSet(ctx, m, false, false); // ash flakes
        drawParticleSet(ctx, m, true, false);  // embers + sparks
        drawGuides(ctx, m, c);
        drawLocks(ctx, m);
        drawArrow(ctx, m);
        drawRipples(ctx, m);
    }
}

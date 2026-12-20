// The whiteboard: annotate the canvas with smoothed, anti-aliased ink, shapes, arrows, text,
// sticky notes and images. Everything lives in canvas coordinates, so it pans and zooms with
// the windows. Ink is filtered while drawing (One-Euro), then simplified and re-fitted with a
// centripetal Catmull-Rom spline when the stroke ends; holding still at the end of a stroke
// snaps it to the shape it resembles.
#include "globals.hpp"

#include <filesystem>
#include <fstream>
#include <set>
#include <spawn.h>
#include <sys/wait.h>
#include <xkbcommon/xkbcommon-keysyms.h>

extern char** environ;
using namespace Render;

namespace hc {

    // ------------------------------------------------------------------ model
    enum eTool : int {
        T_SELECT,
        T_HAND,
        T_PEN,
        T_HIGHLIGHTER,
        T_LASER,
        T_ERASER,
        T_LINE,
        T_ARROW,
        T_RECT,
        T_ELLIPSE,
        T_DIAMOND,
        T_TEXT,
        T_NOTE,
        T_IMAGE,
        T_COUNT,
    };

    enum eKind : int {
        K_STROKE,
        K_LINE,
        K_ARROW,
        K_RECT,
        K_ELLIPSE,
        K_DIAMOND,
        K_TEXT,
        K_NOTE,
        K_IMAGE,
    };

    struct SPt {
        Vector2D p;
        double   r = 1;
    };

    struct SImageData {
        SP<ITexture> tex;
        Vector2D     px; // natural size
        std::string  path;
    };

    struct SElem {
        uint64_t         id    = 0;
        int              kind  = K_STROKE;
        CHyprColor       color = {1, 1, 1, 1};
        double           width = 2;   // half width, canvas units
        double           alpha = 1;   // < 1: translucent (highlighter)
        bool             fill  = false;
        bool             closed = false; // stroke polygon (snapped triangle etc.)
        std::vector<SPt> pts;          // strokes
        std::vector<SPt> from;         // morph source, same length as pts
        double           morphT0 = -1;
        Vector2D         a, b;         // shapes: ends / corners; text, notes, images: box
        std::string      text;
        double           fontSize = 22; // canvas units
        SP<SImageData>   img;
        double           bornT = 0;
        // text texture cache
        SP<ITexture> tTex;
        double       tPx = -1;
        std::string  tKey;
        Vector2D     tSize; // logical size of the texture at tPx
    };

    struct SBoard {
        std::vector<SElem>              elems;
        std::vector<std::vector<SElem>> undo, redo;
        bool                            onTop  = false; // keep ink above windows when not editing
        uint64_t                        nextId = 1;
    };

    struct SOneEuro {
        double minCut = 2.0, beta = 0.03, dCut = 1.0;
        bool   init = false;
        double x = 0, dx = 0;
        static double alpha(double cutoff, double dt) {
            const double tau = 1.0 / (2 * M_PI * cutoff);
            return 1.0 / (1.0 + tau / dt);
        }
        double filter(double v, double dt) {
            if (!init) {
                init = true;
                x    = v;
                dx   = 0;
                return v;
            }
            const double rawdx = (v - x) / dt;
            dx += alpha(dCut, dt) * (rawdx - dx);
            const double cutoff = minCut + beta * std::abs(dx);
            x += alpha(cutoff, dt) * (v - x);
            return x;
        }
    };

    enum eGesture : int {
        WG_NONE,
        WG_DRAW,
        WG_SHAPE,
        WG_ERASE,
        WG_LASER,
        WG_MOVE,
        WG_SCALE,
        WG_RUBBER,
        WG_PAN,
    };

    struct SBarItem {
        std::string id, tip, key;
        int         kind  = 0; // 0 tool, 1 color, 2 size, 3 action, 4 toggle
        int         value = 0;
        CBox        box; // relative to the bar, logical
    };

    struct SSession {
        bool          active = false;
        SCanvas*      c      = nullptr;
        PHLMONITORREF mon;
        std::string   wsName;
        double        t0 = 0, closeT = -1;
        int           tool = T_PEN, color = 0, size = 1;
        bool          fill = false;
        // gesture
        int      g      = WG_NONE;
        uint32_t button = 0;
        SElem    cur;
        bool     hasCur = false;
        SOneEuro fx, fy;
        double   lastT = 0, zAtStart = 1;
        Vector2D lastScreen, lastFiltered;
        double   speed = 0;
        // hold to snap
        Vector2D holdAnchor;
        double   holdT0  = 0;
        bool     snapped = false;
        double   snapT   = 0;
        SElem    snapElem;
        // shapes
        Vector2D a;
        // selection
        std::vector<uint64_t> sel;
        Vector2D              dragA;
        std::vector<SElem>    orig;
        int                   handle = -1;
        CBox                  selBox0;
        Vector2D              rubA, rubB;
        bool                  moved = false;
        // eraser
        std::set<uint64_t>                      doomed;
        std::vector<std::pair<Vector2D, double>> trail; // canvas + time (eraser and laser)
        // text
        bool     editing = false;
        uint64_t editId  = 0;
        double   caretT  = 0;
        // keyboard
        std::set<uint32_t> eaten;
        bool               space = false;
        Vector2D           panLast;
        // toolbar
        std::vector<SBarItem> items;
        CBox                  bar; // monitor-local logical
        double                barK = 1;
        int                   hover = -1;
        double                hoverT = 0;
        bool                  barDirty = true;
        SP<ITexture>          barTex;
        double                barTexScale = 0;
        STextTex              tipTex;
        int                   tipFor = -2;
        // double click
        double   lastClickT = 0;
        Vector2D lastClickPos;
        bool     wantFrames = false;
    };

    static std::unordered_map<std::string, SBoard> s_boards;
    static SSession                                s_s;
    static const char*                             TEXT_FONT = "Adwaita Sans, sans-serif";

    // ------------------------------------------------------------------ helpers
    static std::vector<CHyprColor> palette() {
        return {theme.fgBright, theme.accent, theme.red, theme.orange, theme.yellow, theme.green, theme.cyan, theme.blue};
    }
    static const char* COLOR_NAMES[] = {"Ink", "Accent", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue"};
    static constexpr double SIZES[] = {1.3, 2.3, 4.0, 7.0}; // on-screen half width when drawn

    static SBoard* board() {
        if (!s_s.active && s_s.wsName.empty())
            return nullptr;
        return &s_boards[s_s.wsName];
    }

    static SBoard* boardOf(SCanvas* c) {
        if (!c)
            return nullptr;
        auto it = s_boards.find(c->wsName);
        return it == s_boards.end() ? nullptr : &it->second;
    }

    static PHLMONITOR monitor() {
        return s_s.mon.lock();
    }

    static double zoomNow() {
        return s_s.c ? effZoom(s_s.c) : 1.0;
    }

    static Vector2D toCanvas(const Vector2D& global) {
        return s_s.c ? screenToCanvas(s_s.c, global) : global;
    }

    static void damage() {
        if (auto m = monitor()) {
            g_pHyprRenderer->damageMonitor(m);
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    static SElem* findElem(uint64_t id) {
        auto* B = board();
        if (!B)
            return nullptr;
        for (auto& e : B->elems)
            if (e.id == id)
                return &e;
        return nullptr;
    }

    static bool isSelected(uint64_t id) {
        return std::find(s_s.sel.begin(), s_s.sel.end(), id) != s_s.sel.end();
    }

    static void pushUndo() {
        auto* B = board();
        if (!B)
            return;
        B->undo.push_back(B->elems);
        if (B->undo.size() > 120)
            B->undo.erase(B->undo.begin());
        B->redo.clear();
    }

    static double segDist(const Vector2D& p, const Vector2D& a, const Vector2D& b) {
        const Vector2D ab = b - a;
        const double   L2 = vdot(ab, ab);
        const double   t  = L2 < 1e-12 ? 0 : std::clamp(vdot(p - a, ab) / L2, 0.0, 1.0);
        return vlen(p - (a + ab * t));
    }

    static CBox boxOf(const Vector2D& a, const Vector2D& b) {
        return CBox{std::min(a.x, b.x), std::min(a.y, b.y), std::abs(a.x - b.x), std::abs(a.y - b.y)};
    }

    static std::vector<Vector2D> ellipsePts(const CBox& b, int n) {
        std::vector<Vector2D> out;
        const Vector2D        c = b.middle();
        for (int i = 0; i <= n; ++i) {
            const double t = 2 * M_PI * i / n;
            out.push_back({c.x + std::cos(t) * b.w / 2, c.y + std::sin(t) * b.h / 2});
        }
        return out;
    }

    static std::vector<Vector2D> diamondPts(const CBox& b) {
        const Vector2D c = b.middle();
        return {{c.x, b.y}, {b.x + b.w, c.y}, {c.x, b.y + b.h}, {b.x, c.y}, {c.x, b.y}};
    }

    static std::vector<Vector2D> arrowHead(const Vector2D& a, const Vector2D& b, double width) {
        const Vector2D d   = vnorm(b - a);
        const double   len = std::min(vlen(b - a) * 0.4, 14.0 + width * 4.0);
        const Vector2D n   = vperp(d);
        return {b - d * len + n * (len * 0.55), b, b - d * len - n * (len * 0.55)};
    }

    static CBox elemBounds(const SElem& e) {
        switch (e.kind) {
            case K_STROKE: {
                if (e.pts.empty())
                    return {};
                double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
                for (auto& p : e.pts) {
                    x0 = std::min(x0, p.p.x - p.r);
                    y0 = std::min(y0, p.p.y - p.r);
                    x1 = std::max(x1, p.p.x + p.r);
                    y1 = std::max(y1, p.p.y + p.r);
                }
                return CBox{x0, y0, x1 - x0, y1 - y0};
            }
            case K_LINE:
            case K_ARROW: return boxOf(e.a, e.b).expand(e.width + (e.kind == K_ARROW ? 14 + e.width * 4 : 0));
            case K_RECT:
            case K_ELLIPSE:
            case K_DIAMOND: return boxOf(e.a, e.b).expand(e.width);
            default: return boxOf(e.a, e.b);
        }
    }

    // distance from a canvas point to an element's ink (<= 0 means on it)
    static double elemDist(const SElem& e, const Vector2D& q) {
        switch (e.kind) {
            case K_STROKE: {
                double best = 1e18;
                if (e.pts.size() == 1)
                    return vlen(q - e.pts[0].p) - e.pts[0].r;
                for (size_t i = 1; i < e.pts.size(); ++i)
                    best = std::min(best, segDist(q, e.pts[i - 1].p, e.pts[i].p) - std::max(e.pts[i - 1].r, e.pts[i].r));
                if (e.closed && e.pts.size() > 2)
                    best = std::min(best, segDist(q, e.pts.back().p, e.pts.front().p) - e.width);
                return best;
            }
            case K_LINE: return segDist(q, e.a, e.b) - e.width;
            case K_ARROW: {
                double     d = segDist(q, e.a, e.b) - e.width;
                const auto h = arrowHead(e.a, e.b, e.width);
                d            = std::min({d, segDist(q, h[0], h[1]) - e.width, segDist(q, h[1], h[2]) - e.width});
                return d;
            }
            case K_RECT: {
                const CBox b = boxOf(e.a, e.b);
                if (e.fill && b.containsPoint(q))
                    return 0;
                const Vector2D p0{b.x, b.y}, p1{b.x + b.w, b.y}, p2{b.x + b.w, b.y + b.h}, p3{b.x, b.y + b.h};
                return std::min({segDist(q, p0, p1), segDist(q, p1, p2), segDist(q, p2, p3), segDist(q, p3, p0)}) - e.width;
            }
            case K_ELLIPSE: {
                const CBox     b = boxOf(e.a, e.b);
                const Vector2D c = b.middle();
                const double   rx = std::max(1.0, b.w / 2), ry = std::max(1.0, b.h / 2);
                const double   k  = std::sqrt(std::pow((q.x - c.x) / rx, 2) + std::pow((q.y - c.y) / ry, 2));
                if (e.fill && k <= 1)
                    return 0;
                return std::abs(k - 1) * std::min(rx, ry) - e.width;
            }
            case K_DIAMOND: {
                const CBox b   = boxOf(e.a, e.b);
                const auto pts = diamondPts(b);
                double     d   = 1e18;
                for (size_t i = 1; i < pts.size(); ++i)
                    d = std::min(d, segDist(q, pts[i - 1], pts[i]));
                if (e.fill) {
                    const Vector2D c = b.middle();
                    if (std::abs(q.x - c.x) / std::max(1.0, b.w / 2) + std::abs(q.y - c.y) / std::max(1.0, b.h / 2) <= 1)
                        return 0;
                }
                return d - e.width;
            }
            default: {
                const CBox b = boxOf(e.a, e.b);
                if (b.containsPoint(q))
                    return 0;
                const double dx = std::max({b.x - q.x, 0.0, q.x - (b.x + b.w)});
                const double dy = std::max({b.y - q.y, 0.0, q.y - (b.y + b.h)});
                return std::sqrt(dx * dx + dy * dy);
            }
        }
    }

    static void translateElem(SElem& e, const Vector2D& d) {
        for (auto& p : e.pts)
            p.p = p.p + d;
        for (auto& p : e.from)
            p.p = p.p + d;
        e.a = e.a + d;
        e.b = e.b + d;
    }

    // map a point from box `from` to box `to`
    static Vector2D remap(const Vector2D& p, const CBox& f, const CBox& t) {
        const double sx = f.w > 1e-6 ? t.w / f.w : 1, sy = f.h > 1e-6 ? t.h / f.h : 1;
        return {t.x + (p.x - f.x) * sx, t.y + (p.y - f.y) * sy};
    }

    // ------------------------------------------------------------------ text layout
    struct STextLayout {
        SP<ITexture> tex;
        Vector2D     size;  // logical
        Vector2D     caret; // logical, top of the caret at the end of the text
        double       caretH = 0;
    };

    static STextLayout layoutText(const std::string& text, double px, double scale, double wrapW, const CHyprColor& col, bool render, bool bold = false) {
        STextLayout out;
        const std::string shown = text.empty() ? " " : text;
        cairo_surface_t*  tmp   = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t*          cr    = cairo_create(tmp);
        PangoLayout*      lay   = pango_cairo_create_layout(cr);
        PangoFontDescription* fd = pango_font_description_from_string(TEXT_FONT);
        pango_font_description_set_absolute_size(fd, std::max(1.0, px * scale) * PANGO_SCALE);
        if (bold)
            pango_font_description_set_weight(fd, PANGO_WEIGHT_SEMIBOLD);
        pango_layout_set_font_description(lay, fd);
        if (wrapW > 0) {
            pango_layout_set_width(lay, (int)(wrapW * scale * PANGO_SCALE));
            pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR);
        }
        pango_layout_set_text(lay, shown.c_str(), -1);
        PangoRectangle ink, logical;
        pango_layout_get_pixel_extents(lay, &ink, &logical);
        PangoRectangle cpos;
        pango_layout_index_to_pos(lay, text.size(), &cpos);
        const int w = std::max(1, logical.width), h = std::max(1, logical.height);
        out.size    = {w / scale, h / scale};
        out.caret   = {(double)cpos.x / PANGO_SCALE / scale, (double)cpos.y / PANGO_SCALE / scale};
        out.caretH  = (double)cpos.height / PANGO_SCALE / scale;
        if (render && !text.empty()) {
            cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w + 4, h + 4);
            cairo_t*         c2   = cairo_create(surf);
            cairo_set_operator(c2, CAIRO_OPERATOR_CLEAR);
            cairo_paint(c2);
            cairo_set_operator(c2, CAIRO_OPERATOR_OVER);
            cairo_font_options_t* fo = cairo_font_options_create();
            cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
            cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
            PangoLayout* l2 = pango_cairo_create_layout(c2);
            pango_cairo_context_set_font_options(pango_layout_get_context(l2), fo);
            pango_layout_set_font_description(l2, fd);
            if (wrapW > 0) {
                pango_layout_set_width(l2, (int)(wrapW * scale * PANGO_SCALE));
                pango_layout_set_wrap(l2, PANGO_WRAP_WORD_CHAR);
            }
            pango_layout_set_text(l2, text.c_str(), -1);
            cairo_set_source_rgba(c2, col.r, col.g, col.b, col.a);
            cairo_move_to(c2, 2 - logical.x, 2 - logical.y);
            pango_cairo_show_layout(c2, l2);
            g_object_unref(l2);
            cairo_font_options_destroy(fo);
            cairo_destroy(c2);
            out.tex = cairoToTexture(surf);
            cairo_surface_destroy(surf);
        }
        g_object_unref(lay);
        pango_font_description_free(fd);
        cairo_destroy(cr);
        cairo_surface_destroy(tmp);
        return out;
    }

    static constexpr double NOTE_W = 240, NOTE_PAD = 18, NOTE_MIN_H = 200;

    static CHyprColor noteInk(const SElem& e) {
        (void)e;
        return theme.bgDarker;
    }

    // recompute a text/note box after its text changed
    static void relayout(SElem& e) {
        if (e.kind == K_TEXT) {
            const auto L = layoutText(e.text, e.fontSize, 1.0, 0, e.color, false);
            e.b          = e.a + L.size;
        } else if (e.kind == K_NOTE) {
            const double w = std::max(80.0, std::abs(e.b.x - e.a.x) > 1 ? std::abs(e.b.x - e.a.x) : NOTE_W);
            const auto   L = layoutText(e.text, e.fontSize, 1.0, w - NOTE_PAD * 2, noteInk(e), false);
            e.b            = e.a + Vector2D{w, std::max(NOTE_MIN_H * (w / NOTE_W), L.size.y + NOTE_PAD * 2)};
        }
        e.tKey.clear();
    }

    // ------------------------------------------------------------------ stroke processing
    static std::vector<SPt> rdp(const std::vector<SPt>& in, double eps) {
        if (in.size() < 3)
            return in;
        std::vector<bool>                    keep(in.size(), false);
        std::vector<std::pair<size_t, size_t>> stack{{0, in.size() - 1}};
        keep.front() = keep.back() = true;
        while (!stack.empty()) {
            auto [i0, i1] = stack.back();
            stack.pop_back();
            double best = -1;
            size_t bi   = 0;
            for (size_t i = i0 + 1; i < i1; ++i) {
                const double d = segDist(in[i].p, in[i0].p, in[i1].p);
                if (d > best) {
                    best = d;
                    bi   = i;
                }
            }
            if (best > eps) {
                keep[bi] = true;
                stack.push_back({i0, bi});
                stack.push_back({bi, i1});
            }
        }
        std::vector<SPt> out;
        for (size_t i = 0; i < in.size(); ++i)
            if (keep[i])
                out.push_back(in[i]);
        return out;
    }

    // centripetal Catmull-Rom through the points, sampled every `step` canvas units
    static std::vector<SPt> spline(const std::vector<SPt>& P, double step) {
        if (P.size() < 3)
            return P;
        std::vector<SPt> out;
        auto             get = [&](int i) { return P[std::clamp(i, 0, (int)P.size() - 1)]; };
        for (int i = 0; i + 1 < (int)P.size(); ++i) {
            const SPt p0 = get(i - 1), p1 = get(i), p2 = get(i + 1), p3 = get(i + 2);
            auto      tj = [](double ti, const Vector2D& a, const Vector2D& b) { return ti + std::sqrt(std::max(vlen(b - a), 1e-4)); };
            const double t0 = 0, t1 = tj(t0, p0.p, p1.p), t2 = tj(t1, p1.p, p2.p), t3 = tj(t2, p2.p, p3.p);
            const int    n  = std::clamp((int)std::ceil(vlen(p2.p - p1.p) / step), 1, 64);
            for (int k = 0; k < n; ++k) {
                const double   t  = lerp(t1, t2, (double)k / n);
                const Vector2D A1 = p0.p * ((t1 - t) / (t1 - t0)) + p1.p * ((t - t0) / (t1 - t0));
                const Vector2D A2 = p1.p * ((t2 - t) / (t2 - t1)) + p2.p * ((t - t1) / (t2 - t1));
                const Vector2D A3 = p2.p * ((t3 - t) / (t3 - t2)) + p3.p * ((t - t2) / (t3 - t2));
                const Vector2D B1 = A1 * ((t2 - t) / (t2 - t0)) + A2 * ((t - t0) / (t2 - t0));
                const Vector2D B2 = A2 * ((t3 - t) / (t3 - t1)) + A3 * ((t - t1) / (t3 - t1));
                const Vector2D C  = B1 * ((t2 - t) / (t2 - t1)) + B2 * ((t - t1) / (t2 - t1));
                out.push_back({C, lerp(p1.r, p2.r, (double)k / n)});
            }
        }
        out.push_back(P.back());
        return out;
    }

    // resample to n points evenly spaced along the path
    static std::vector<SPt> resample(const std::vector<SPt>& P, size_t n) {
        if (P.size() < 2 || n < 2)
            return std::vector<SPt>(n, P.empty() ? SPt{} : P[0]);
        std::vector<double> acc(P.size(), 0);
        for (size_t i = 1; i < P.size(); ++i)
            acc[i] = acc[i - 1] + vlen(P[i].p - P[i - 1].p);
        const double     L = acc.back();
        std::vector<SPt> out;
        size_t           j = 1;
        for (size_t k = 0; k < n; ++k) {
            const double s = L * k / (n - 1);
            while (j < P.size() - 1 && acc[j] < s)
                ++j;
            const double seg = acc[j] - acc[j - 1];
            const double u   = seg > 1e-9 ? (s - acc[j - 1]) / seg : 0;
            out.push_back({lerpv(P[j - 1].p, P[j].p, u), lerp(P[j - 1].r, P[j].r, u)});
        }
        return out;
    }

    static void finalizeStroke(SElem& e, double z) {
        if (e.pts.size() < 2)
            return;
        // taper the last few points like a lifted pen
        const size_t n = e.pts.size();
        if (e.alpha >= 1) {
            for (size_t k = 0; k < std::min<size_t>(7, n); ++k) {
                const double f = 0.45 + 0.55 * (double)k / 7.0;
                e.pts[n - 1 - k].r *= f;
            }
        }
        const auto simplified = rdp(e.pts, 0.28 / z);
        auto       smooth     = spline(simplified, 1.1 / z);
        if (smooth.size() < 2)
            return;
        e.from    = resample(e.pts, smooth.size());
        e.pts     = std::move(smooth);
        e.morphT0 = now();
    }

    // ------------------------------------------------------------------ shape recognition
    // returns true and fills `out` when the stroke reads as a line, ellipse, rectangle,
    // diamond or triangle
    static bool recognize(const SElem& stroke, SElem& out, double z) {
        const auto& P = stroke.pts;
        if (P.size() < 6)
            return false;
        double L = 0;
        for (size_t i = 1; i < P.size(); ++i)
            L += vlen(P[i].p - P[i - 1].p);
        if (L * z < 40)
            return false;
        double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
        for (auto& p : P) {
            x0 = std::min(x0, p.p.x);
            y0 = std::min(y0, p.p.y);
            x1 = std::max(x1, p.p.x);
            y1 = std::max(y1, p.p.y);
        }
        const CBox   bb{x0, y0, x1 - x0, y1 - y0};
        const double diag = std::sqrt(bb.w * bb.w + bb.h * bb.h);
        out               = stroke;
        out.pts.clear();
        out.from.clear();
        out.morphT0 = -1;
        out.width   = stroke.width;

        // straight line?
        {
            double dev = 0;
            for (auto& p : P)
                dev = std::max(dev, segDist(p.p, P.front().p, P.back().p));
            if (dev < std::max(0.055 * L, 3.0 / z) && vlen(P.back().p - P.front().p) > 0.8 * L) {
                out.kind = K_LINE;
                out.a    = P.front().p;
                out.b    = P.back().p;
                // nearly horizontal / vertical lines snap straight
                const Vector2D d   = out.b - out.a;
                const double   ang = std::atan2(std::abs(d.y), std::abs(d.x)) * 180 / M_PI;
                if (ang < 6)
                    out.b.y = out.a.y;
                else if (ang > 84)
                    out.b.x = out.a.x;
                return true;
            }
        }
        const double gap = vlen(P.back().p - P.front().p);
        if (gap > 0.28 * diag || diag * z < 30)
            return false;

        // polygon corners on the closed path
        std::vector<SPt> closedP = P;
        closedP.push_back(P.front());
        const auto  corners = rdp(closedP, 0.085 * diag);
        const size_t k      = corners.size() >= 2 ? corners.size() - 1 : 0; // last == first

        // ellipse fit error
        const Vector2D c  = bb.middle();
        const double   rx = std::max(1e-3, bb.w / 2), ry = std::max(1e-3, bb.h / 2);
        double         err = 0;
        for (auto& p : P)
            err += std::abs(std::sqrt(std::pow((p.p.x - c.x) / rx, 2) + std::pow((p.p.y - c.y) / ry, 2)) - 1);
        err /= P.size();

        if (k >= 5 && err < 0.16) {
            out.kind = K_ELLIPSE;
            CBox b   = bb;
            if (std::abs(bb.w - bb.h) < 0.14 * std::max(bb.w, bb.h)) {
                const double s = (bb.w + bb.h) / 2;
                b              = CBox{c.x - s / 2, c.y - s / 2, s, s};
            }
            out.a = b.pos();
            out.b = b.pos() + b.size();
            return true;
        }
        if (k == 4) {
            // right angles -> rectangle; corners near the edge midpoints -> diamond
            bool   right = true;
            double midScore = 0;
            for (size_t i = 0; i < 4; ++i) {
                const Vector2D pa = corners[(i + 3) % 4].p, pb = corners[i].p, pc = corners[(i + 1) % 4].p;
                const double   cosA = vdot(vnorm(pa - pb), vnorm(pc - pb));
                if (std::abs(cosA) > 0.42)
                    right = false;
                const Vector2D q = pb;
                const double   dm = std::min({vlen(q - Vector2D{c.x, bb.y}), vlen(q - Vector2D{bb.x + bb.w, c.y}), vlen(q - Vector2D{c.x, bb.y + bb.h}), vlen(q - Vector2D{bb.x, c.y})});
                midScore += dm / diag;
            }
            if (midScore / 4 < 0.12) {
                out.kind = K_DIAMOND;
                out.a    = bb.pos();
                out.b    = bb.pos() + bb.size();
                return true;
            }
            if (right) {
                out.kind = K_RECT;
                out.a    = bb.pos();
                out.b    = bb.pos() + bb.size();
                return true;
            }
        }
        if (k == 3) {
            out.kind   = K_STROKE;
            out.closed = true;
            for (size_t i = 0; i < 3; ++i)
                out.pts.push_back({corners[i].p, stroke.width});
            out.pts.push_back({corners[0].p, stroke.width});
            return true;
        }
        if (err < 0.2) {
            out.kind = K_ELLIPSE;
            out.a    = bb.pos();
            out.b    = bb.pos() + bb.size();
            return true;
        }
        return false;
    }

    // ------------------------------------------------------------------ rendering
    static CHyprColor premul(const CHyprColor& c, double a) {
        return CHyprColor{c.r * a, c.g * a, c.b * a, a};
    }

    struct SDrawCtx {
        CRenderContext* ctx = nullptr;
        PHLMONITOR      m;
        SCanvas*        c   = nullptr;
        double          z   = 1;
        float           s   = 1; // pixel scale
        CBox            view;    // canvas-space box visible on the monitor (with margin)
    };

    static Vector2D L(const SDrawCtx& d, const Vector2D& canvasPt) {
        return canvasToScreen(d.c, canvasPt) - d.m->m_position;
    }

    static void addCap(std::vector<SCapsule>& caps, const SDrawCtx& d, const Vector2D& a, const Vector2D& b, double ra, double rb, const CHyprColor& pm) {
        const Vector2D A = L(d, a) * d.s, B = L(d, b) * d.s;
        const double   s = d.z * d.s;
        caps.push_back({(float)A.x, (float)A.y, (float)B.x, (float)B.y, (float)std::max(0.55, ra * s), (float)std::max(0.55, rb * s), (float)pm.r, (float)pm.g, (float)pm.b,
                        (float)pm.a});
    }

    static void polyline(std::vector<SCapsule>& caps, const SDrawCtx& d, const std::vector<Vector2D>& pts, double r, const CHyprColor& pm) {
        for (size_t i = 1; i < pts.size(); ++i)
            addCap(caps, d, pts[i - 1], pts[i], r, r, pm);
    }

    static void drawElem(const SDrawCtx& d, const SElem& e, double fade) {
        auto&        ctx  = *d.ctx;
        const double T    = now();
        double       a    = e.alpha * fade;
        if (s_s.doomed.contains(e.id))
            a *= 0.22;
        double pop = 1;
        if (e.bornT > 0 && T - e.bornT < 0.22)
            pop = 0.6 + 0.4 * easeOutCubic((T - e.bornT) / 0.22);
        a *= std::min(1.0, pop + 0.2);
        if (a <= 0.003)
            return;
        const CHyprColor pm = premul(e.color, e.alpha < 1 ? a : a);
        const int        blend = e.alpha < 1 ? 2 : 0;
        std::vector<SCapsule> caps;
        const CBox       bb = elemBounds(e);
        if (!bb.overlaps(d.view) && !(bb.w == 0 && bb.h == 0))
            return;

        switch (e.kind) {
            case K_STROKE: {
                if (e.pts.empty())
                    break;
                double u = 1;
                if (!e.from.empty() && e.morphT0 > 0)
                    u = easeOutCubic(clamp01((T - e.morphT0) / 0.16));
                const bool morph = u < 1 && e.from.size() == e.pts.size();
                auto       at    = [&](size_t i) -> SPt {
                    if (!morph)
                        return e.pts[i];
                    return SPt{lerpv(e.from[i].p, e.pts[i].p, u), lerp(e.from[i].r, e.pts[i].r, u)};
                };
                if (e.pts.size() == 1) {
                    const SPt p = at(0);
                    addCap(caps, d, p.p, p.p, p.r, p.r, pm);
                } else {
                    caps.reserve(e.pts.size());
                    SPt prev = at(0);
                    for (size_t i = 1; i < e.pts.size(); ++i) {
                        const SPt cur = at(i);
                        addCap(caps, d, prev.p, cur.p, prev.r, cur.r, pm);
                        prev = cur;
                    }
                    if (e.closed && e.pts.size() > 2)
                        addCap(caps, d, e.pts.back().p, e.pts.front().p, e.width, e.width, pm);
                }
                break;
            }
            case K_LINE: addCap(caps, d, e.a, e.b, e.width, e.width, pm); break;
            case K_ARROW: {
                addCap(caps, d, e.a, e.b, e.width, e.width, pm);
                const auto h = arrowHead(e.a, e.b, e.width);
                addCap(caps, d, h[0], h[1], e.width, e.width, pm);
                addCap(caps, d, h[1], h[2], e.width, e.width, pm);
                break;
            }
            case K_RECT: {
                const CBox b = boxOf(e.a, e.b);
                if (e.fill) {
                    SPrim f;
                    f.mode  = PRIM_RRECT_FILL;
                    const Vector2D p0 = L(d, b.pos()), p1 = L(d, b.pos() + b.size());
                    f.box   = CBox{p0, p1 - p0};
                    f.round = std::min(4.0 * d.z, std::min(f.box.w, f.box.h) / 2);
                    f.color = withA(e.color, 0.16 * a);
                    drawPrim(ctx, f);
                }
                polyline(caps, d, {b.pos(), {b.x + b.w, b.y}, b.pos() + b.size(), {b.x, b.y + b.h}, b.pos()}, e.width, pm);
                break;
            }
            case K_ELLIPSE: {
                const CBox b = boxOf(e.a, e.b);
                if (e.fill) {
                    SPrim f;
                    f.mode  = PRIM_ELLIPSE_FILL;
                    const Vector2D p0 = L(d, b.pos()), p1 = L(d, b.pos() + b.size());
                    f.box   = CBox{p0, p1 - p0};
                    f.color = withA(e.color, 0.16 * a);
                    drawPrim(ctx, f);
                }
                const double per = M_PI * (b.w + b.h) / 2 * d.z;
                polyline(caps, d, ellipsePts(b, std::clamp((int)(per / 5), 24, 360)), e.width, pm);
                break;
            }
            case K_DIAMOND: {
                const CBox b   = boxOf(e.a, e.b);
                const auto pts = diamondPts(b);
                if (e.fill) {
                    std::vector<Vector2D> lp;
                    for (size_t i = 0; i + 1 < pts.size(); ++i)
                        lp.push_back(L(d, pts[i]));
                    drawPolygon(ctx, lp, withA(e.color, 0.16 * a));
                }
                polyline(caps, d, pts, e.width, pm);
                break;
            }
            case K_TEXT:
            case K_NOTE: {
                const bool     note = e.kind == K_NOTE;
                const CBox     b    = boxOf(e.a, e.b);
                const Vector2D p0 = L(d, b.pos()), p1 = L(d, b.pos() + b.size());
                const CBox     sb{p0, p1 - p0};
                if (note) {
                    SPrim sh;
                    sh.mode      = PRIM_SHADOW;
                    sh.glow      = std::max(4.0, 16 * d.z);
                    sh.box       = sb.copy().expand(sh.glow).translate({0.0, 5 * d.z});
                    sh.round     = 6 * d.z;
                    sh.intensity = 0.45 * a;
                    sh.color     = CHyprColor{0, 0, 0, 1};
                    drawPrim(ctx, sh);
                    SPrim bgp;
                    bgp.mode  = PRIM_RRECT_FILL;
                    bgp.box   = sb;
                    bgp.round = std::min(6 * d.z, sb.w / 4);
                    bgp.color = withA(mixc(e.color, CHyprColor{1, 1, 1, 1}, 0.06), a);
                    drawPrim(ctx, bgp);
                }
                const double px = e.fontSize * d.z;
                if (px < 2.5 || e.text.empty())
                    break;
                // render at a quantized size (powers of 2^(1/4)), draw scaled to the exact size
                const double bucket = std::pow(2.0, std::ceil(std::log2(px) * 4) / 4);
                auto&        me     = const_cast<SElem&>(e);
                const CHyprColor ink = note ? noteInk(e) : e.color;
                const std::string key = e.text + "|" + std::to_string(bucket) + "|" + std::to_string(d.s) + "|" + std::to_string(ink.r + ink.g * 3 + ink.b * 7) +
                    (note ? "|n" + std::to_string((int)(b.w / e.fontSize * 100)) : "");
                if (me.tKey != key || !me.tTex) {
                    const double wrap = note ? (b.w - NOTE_PAD * 2) * bucket / e.fontSize : 0;
                    const auto   Lr   = layoutText(e.text, bucket, d.s, wrap, ink, true);
                    me.tTex  = Lr.tex;
                    me.tSize = Lr.size;
                    me.tPx   = bucket;
                    me.tKey  = key;
                }
                if (me.tTex) {
                    const double   k   = px / me.tPx;
                    const Vector2D off = note ? Vector2D{NOTE_PAD, NOTE_PAD} * d.z : Vector2D{0, 0};
                    drawTexSimple(ctx, me.tTex, CBox{sb.x + off.x - 2 * k / d.s, sb.y + off.y - 2 * k / d.s, (me.tSize.x + 4 / d.s) * k, (me.tSize.y + 4 / d.s) * k}, (float)a);
                }
                break;
            }
            case K_IMAGE: {
                if (!e.img || !e.img->tex)
                    break;
                const CBox     b  = boxOf(e.a, e.b);
                const Vector2D p0 = L(d, b.pos()), p1 = L(d, b.pos() + b.size());
                const CBox     sb{p0, p1 - p0};
                SPrim          sh;
                sh.mode      = PRIM_SHADOW;
                sh.glow      = std::max(4.0, 18 * d.z);
                sh.box       = sb.copy().expand(sh.glow).translate({0.0, 6 * d.z});
                sh.round     = 4 * d.z;
                sh.intensity = 0.5 * a;
                sh.color     = CHyprColor{0, 0, 0, 1};
                drawPrim(ctx, sh);
                STexDraw td;
                td.tex   = e.img->tex;
                td.box   = sb;
                td.alpha = (float)a;
                td.fx    = TEXFX_PLAIN;
                td.lod   = std::max(1.0, e.img->px.x / std::max(1.0, sb.w * d.s));
                td.texel = Vector2D{1.0 / std::max(1.0, e.img->px.x), 1.0 / std::max(1.0, e.img->px.y)};
                drawTex(ctx, td);
                break;
            }
        }
        if (!caps.empty()) {
            CBox pxb{0, 0, d.m->m_size.x * d.s, d.m->m_size.y * d.s};
            drawCapsules(ctx, caps, pxb, blend);
        }
    }

    static SDrawCtx drawCtx(CRenderContext& ctx, PHLMONITOR m, SCanvas* c) {
        SDrawCtx d;
        d.ctx            = &ctx;
        d.m              = m;
        d.c              = c;
        d.z              = effZoom(c);
        d.s              = m->m_scale;
        const Vector2D a = screenToCanvas(c, m->m_position), b = screenToCanvas(c, m->m_position + m->m_size);
        d.view           = CBox{a, b - a}.expand(40 / std::max(d.z, 0.01));
        return d;
    }

    static void drawSelection(const SDrawCtx& d) {
        if (s_s.sel.empty())
            return;
        CBox u;
        bool first = true;
        for (auto id : s_s.sel) {
            const SElem* e = findElem(id);
            if (!e)
                continue;
            const CBox b = elemBounds(*e);
            if (first) {
                u     = b;
                first = false;
            } else {
                const double x0 = std::min(u.x, b.x), y0 = std::min(u.y, b.y), x1 = std::max(u.x + u.w, b.x + b.w), y1 = std::max(u.y + u.h, b.y + b.h);
                u               = CBox{x0, y0, x1 - x0, y1 - y0};
            }
        }
        if (first)
            return;
        const Vector2D p0 = L(d, u.pos()), p1 = L(d, u.pos() + u.size());
        CBox           sb{p0, p1 - p0};
        sb.expand(6);
        SPrim o;
        o.mode      = PRIM_DASHRECT;
        o.box       = sb.copy().expand(8);
        o.glow      = 8;
        o.thick     = 1.2;
        o.round     = 3;
        o.dash      = 10;
        o.time      = now() * 0.5;
        o.intensity = 0.5;
        o.color     = withA(theme.accent, 0.95);
        o.color2    = withA(theme.accent, 0.35);
        drawPrim(*d.ctx, o);
        for (int i = 0; i < 4; ++i) {
            const Vector2D h{i % 2 == 0 ? sb.x : sb.x + sb.w, i < 2 ? sb.y : sb.y + sb.h};
            SPrim          q;
            q.mode  = PRIM_RRECT_FILL;
            q.box   = CBox{h.x - 5, h.y - 5, 10, 10};
            q.round = 2.5;
            q.color = theme.accent;
            drawPrim(*d.ctx, q);
            SPrim q2 = q;
            q2.box   = CBox{h.x - 3.5, h.y - 3.5, 7, 7};
            q2.round = 1.5;
            q2.color = theme.bgDarker;
            drawPrim(*d.ctx, q2);
        }
    }

    static void drawTrail(const SDrawCtx& d) {
        if (s_s.trail.size() < 2)
            return;
        const double T = now();
        std::vector<SRibbonPt> pts;
        const bool laser = s_s.tool == T_LASER || s_s.g == WG_LASER;
        const double life = laser ? 0.9 : 0.25;
        for (int i = (int)s_s.trail.size() - 1; i >= 0; --i) {
            const auto& [p, t] = s_s.trail[i];
            const double age   = (T - t) / life;
            if (age >= 1)
                break;
            const double u = 1 - age;
            pts.push_back({L(d, p), (float)((laser ? 5.0 : 3.0) * (0.35 + 0.65 * u)), (float)(u * u), (float)age});
        }
        if (pts.size() < 2)
            return;
        if (laser) {
            std::vector<SRibbonPt> glow = pts;
            for (auto& p : glow)
                p.w *= 4.0f;
            drawRibbon(*d.ctx, glow, CHyprColor{1.0, 0.1, 0.12, 0.35}, CHyprColor{0.8, 0.0, 0.05, 0.0}, 1.0, true);
            drawRibbon(*d.ctx, pts, CHyprColor{1.0, 0.75, 0.75, 1.0}, CHyprColor{1.0, 0.15, 0.18, 0.6}, 0.4, true);
        } else
            drawRibbon(*d.ctx, pts, withA(theme.fg, 0.35), withA(theme.fg, 0.0), 0.8, false);
    }

    void wbDraw(CRenderContext& ctx, PHLMONITOR m, SCanvas* c, bool above) {
        if (!g || !c || !m)
            return;
        auto* B = boardOf(c);
        if (!B)
            return;
        const bool editingHere = s_s.active && s_s.c == c;
        const bool wantAbove   = editingHere || B->onTop;
        if (wantAbove != above)
            return;
        const SDrawCtx d = drawCtx(ctx, m, c);
        double         fade = 1;
        if (c->transition != 0) {
            const double u = clamp01((now() - c->transT0) / std::max(0.01, c->transDur));
            fade           = c->transition > 0 ? smoothstep(0.35, 1.0, u) : 1 - smoothstep(0.0, 0.55, u);
        }
        for (auto& e : B->elems) {
            if (s_s.editing && e.id == s_s.editId && e.text.empty() && e.kind == K_TEXT)
                continue;
            drawElem(d, e, fade);
        }
        if (editingHere) {
            if (s_s.hasCur) {
                if (s_s.snapped) {
                    // the recognized shape pops in where the scribble was
                    SElem        e = s_s.snapElem;
                    const double u = clamp01((now() - s_s.snapT) / 0.18);
                    drawElem(d, s_s.cur, (1 - u) * 0.6);
                    drawElem(d, e, easeOutCubic(u));
                } else
                    drawElem(d, s_s.cur, 1);
            }
            drawSelection(d);
            drawTrail(d);
            if (s_s.g == WG_RUBBER) {
                const Vector2D p0 = L(d, s_s.rubA), p1 = L(d, s_s.rubB);
                CBox           r  = boxOf(p0, p1);
                SPrim          f;
                f.mode  = PRIM_RRECT_FILL;
                f.box   = r;
                f.color = withA(theme.accent, 0.07);
                drawPrim(ctx, f);
                SPrim o;
                o.mode      = PRIM_RRECT_LINE;
                o.box       = r;
                o.thick     = 1;
                o.color     = withA(theme.accent, 0.8);
                o.intensity = 0;
                drawPrim(ctx, o);
            }
            // text caret
            if (s_s.editing) {
                if (const SElem* e = findElem(s_s.editId)) {
                    const bool note = e->kind == K_NOTE;
                    const auto Lr   = layoutText(e->text, e->fontSize, 1.0, note ? std::abs(e->b.x - e->a.x) - NOTE_PAD * 2 : 0, e->color, false);
                    const Vector2D base = e->a + (note ? Vector2D{NOTE_PAD, NOTE_PAD} : Vector2D{0, 0});
                    const Vector2D cp   = L(d, base + Lr.caret);
                    const double   h    = std::max(4.0, Lr.caretH * d.z);
                    const double   t    = now() - s_s.caretT;
                    const double   blink = t < 0.6 ? 1.0 : 0.5 + 0.5 * std::cos((t - 0.6) * M_PI * 1.9);
                    SPrim          cpm;
                    cpm.mode  = PRIM_RRECT_FILL;
                    cpm.box   = CBox{cp.x, cp.y, std::max(1.5, 2 * d.z), h};
                    cpm.color = withA(note ? theme.bgDarker : theme.accent, 0.95 * blink);
                    drawPrim(ctx, cpm);
                    if (!note) {
                        // a faint frame shows the text box while typing
                        const Vector2D q0 = L(d, e->a), q1 = L(d, e->b);
                        SPrim          fr;
                        fr.mode      = PRIM_RRECT_LINE;
                        fr.box       = boxOf(q0, q1).expand(6);
                        fr.box.w     = std::max(fr.box.w, 40.0);
                        fr.thick     = 1;
                        fr.round     = 4;
                        fr.color     = withA(theme.accent, 0.35);
                        fr.intensity = 0;
                        drawPrim(ctx, fr);
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------ toolbar
    static void buildBar() {
        s_s.items.clear();
        struct STool {
            int         t;
            const char* id;
            const char* tip;
            const char* key;
        };
        const STool tools[] = {
            {T_SELECT, "select", "Select", "V"},  {T_HAND, "hand", "Hand", "Space"},           {T_PEN, "pen", "Pen", "P"},          {T_HIGHLIGHTER, "highlighter", "Highlighter", "H"},
            {T_LASER, "laser", "Laser", "K"},     {T_ERASER, "eraser", "Eraser", "E"},         {T_LINE, "line", "Line", "L"},       {T_ARROW, "arrowtool", "Arrow", "A"},
            {T_RECT, "rect", "Rectangle", "R"},   {T_ELLIPSE, "ellipse", "Ellipse", "O"},     {T_DIAMOND, "diamond", "Diamond", "D"}, {T_TEXT, "text", "Text", "T"},
            {T_NOTE, "note", "Sticky note", "N"}, {T_IMAGE, "image", "Image", "I"},
        };
        double       x = 10;
        const double B = 38, Y = 8, GAP = 3, SEP = 14;
        int          n = 0;
        for (auto& t : tools) {
            SBarItem it;
            it.id    = t.id;
            it.tip   = t.tip;
            it.key   = t.key;
            it.kind  = 0;
            it.value = t.t;
            it.box   = CBox{x, Y, B, B};
            s_s.items.push_back(it);
            x += B + GAP;
            ++n;
            if (t.t == T_ERASER || t.t == T_DIAMOND)
                x += SEP - GAP;
        }
        x += SEP - GAP;
        const auto pal = palette();
        for (int i = 0; i < (int)pal.size(); ++i) {
            SBarItem it;
            it.id    = "color";
            it.tip   = COLOR_NAMES[i];
            it.key   = std::to_string(i + 1);
            it.kind  = 1;
            it.value = i;
            it.box   = CBox{x, Y + 4, 30, 30};
            s_s.items.push_back(it);
            x += 30;
        }
        x += SEP;
        const char* sizeNames[] = {"Fine", "Medium", "Bold", "Marker"};
        for (int i = 0; i < 4; ++i) {
            SBarItem it;
            it.id    = "size";
            it.tip   = sizeNames[i];
            it.key   = i == 0 ? "[" : (i == 3 ? "]" : "");
            it.kind  = 2;
            it.value = i;
            it.box   = CBox{x, Y + 4, 30, 30};
            s_s.items.push_back(it);
            x += 30;
        }
        {
            SBarItem it;
            it.id   = "fill";
            it.tip  = "Fill shapes";
            it.key  = "F";
            it.kind = 4;
            it.box  = CBox{x + 4, Y, B, B};
            s_s.items.push_back(it);
            x += B + 4 + SEP;
        }
        const struct {
            const char* id;
            const char* tip;
            const char* key;
        } acts[] = {{"undo", "Undo", "Ctrl+Z"}, {"redo", "Redo", "Ctrl+Shift+Z"}, {"layer", "Keep ink above windows", "Ctrl+L"}, {"clear", "Clear board", "Ctrl+Del"}, {"close", "Close whiteboard", "Esc"}};
        for (auto& a : acts) {
            SBarItem it;
            it.id   = a.id;
            it.tip  = a.tip;
            it.key  = a.key;
            it.kind = std::string(a.id) == "layer" ? 4 : 3;
            it.box  = CBox{x, Y, B, B};
            s_s.items.push_back(it);
            x += B + GAP;
            if (std::string(a.id) == "redo")
                x += SEP - GAP;
        }
        s_s.bar.w    = x + 7;
        s_s.bar.h    = B + Y * 2;
        s_s.barDirty = true;
    }

    static void placeBar() {
        const auto m = monitor();
        if (!m)
            return;
        const CBox wa = m->logicalBoxMinusReserved().translate(-m->m_position);
        s_s.barK      = std::min(1.0, (wa.w - 24) / std::max(1.0, s_s.bar.w));
        const double W = s_s.bar.w * s_s.barK, H = s_s.bar.h * s_s.barK;
        s_s.bar.x      = std::round(wa.x + (wa.w - W) / 2);
        s_s.bar.y      = std::round(wa.y + wa.h - H - 18);
    }

    static CBox barScreen() {
        return CBox{s_s.bar.x, s_s.bar.y, s_s.bar.w * s_s.barK, s_s.bar.h * s_s.barK};
    }

    static void icon(cairo_t* cr, const std::string& id, double cx, double cy, double s, const CHyprColor& c) {
        cairo_save(cr);
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
        cairo_set_line_width(cr, 1.6);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        const double h = s / 2;
        auto         M = [&](double x, double y) { cairo_move_to(cr, cx + x * h, cy + y * h); };
        auto         Ln = [&](double x, double y) { cairo_line_to(cr, cx + x * h, cy + y * h); };
        if (id == "select") {
            M(-0.55, -0.85);
            Ln(0.6, 0.15);
            Ln(0.05, 0.25);
            Ln(0.35, 0.85);
            Ln(0.12, 0.95);
            Ln(-0.15, 0.36);
            Ln(-0.55, 0.7);
            cairo_close_path(cr);
            cairo_stroke(cr);
        } else if (id == "hand") {
            // palm with four fingers
            for (int i = 0; i < 4; ++i) {
                const double x = -0.45 + i * 0.3;
                M(x, 0.05);
                Ln(x, -0.62 + std::abs(i - 1.5) * 0.12);
            }
            cairo_stroke(cr);
            M(-0.6, 0.0);
            cairo_curve_to(cr, cx - 0.75 * h, cy + 0.2 * h, cx - 0.55 * h, cy + 0.9 * h, cx + 0.05 * h, cy + 0.9 * h);
            cairo_curve_to(cr, cx + 0.6 * h, cy + 0.9 * h, cx + 0.62 * h, cy + 0.4 * h, cx + 0.5 * h, cy + 0.05 * h);
            cairo_stroke(cr);
        } else if (id == "pen") {
            M(-0.75, 0.75);
            Ln(-0.6, 0.25);
            Ln(0.45, -0.8);
            Ln(0.8, -0.45);
            Ln(-0.25, 0.6);
            cairo_close_path(cr);
            cairo_stroke(cr);
            M(-0.6, 0.25);
            Ln(-0.25, 0.6);
            cairo_stroke(cr);
        } else if (id == "highlighter") {
            M(-0.35, 0.45);
            Ln(0.35, -0.85);
            Ln(0.8, -0.6);
            Ln(0.1, 0.7);
            cairo_close_path(cr);
            cairo_stroke(cr);
            M(-0.35, 0.45);
            Ln(-0.55, 0.85);
            Ln(-0.1, 0.85);
            Ln(0.1, 0.7);
            cairo_stroke(cr);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * 0.45);
            cairo_set_line_width(cr, 3.0);
            M(-0.9, 0.95);
            Ln(0.9, 0.95);
            cairo_stroke(cr);
        } else if (id == "laser") {
            cairo_arc(cr, cx + 0.35 * h, cy - 0.35 * h, 0.22 * h, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * 0.5);
            cairo_set_line_width(cr, 2.2);
            M(-0.8, 0.8);
            cairo_curve_to(cr, cx - 0.3 * h, cy + 0.6 * h, cx - 0.1 * h, cy - 0.1 * h, cx + 0.2 * h, cy - 0.2 * h);
            cairo_stroke(cr);
        } else if (id == "eraser") {
            M(-0.15, 0.85);
            Ln(-0.75, 0.25);
            Ln(0.2, -0.7);
            Ln(0.8, -0.1);
            Ln(-0.15, 0.85);
            cairo_close_path(cr);
            cairo_stroke(cr);
            M(-0.45, -0.05);
            Ln(0.15, 0.55);
            cairo_stroke(cr);
            M(-0.15, 0.85);
            Ln(0.8, 0.85);
            cairo_stroke(cr);
        } else if (id == "line") {
            M(-0.75, 0.75);
            Ln(0.75, -0.75);
            cairo_stroke(cr);
        } else if (id == "arrowtool") {
            M(-0.75, 0.75);
            Ln(0.75, -0.75);
            M(0.0, -0.75);
            Ln(0.75, -0.75);
            Ln(0.75, 0.0);
            cairo_stroke(cr);
        } else if (id == "rect") {
            cairoRoundedRect(cr, cx - 0.8 * h, cy - 0.6 * h, 1.6 * h, 1.2 * h, 0.18 * h);
            cairo_stroke(cr);
        } else if (id == "ellipse") {
            cairo_save(cr);
            cairo_translate(cr, cx, cy);
            cairo_scale(cr, 1.0, 0.78);
            cairo_arc(cr, 0, 0, 0.82 * h, 0, 2 * M_PI);
            cairo_restore(cr);
            cairo_stroke(cr);
        } else if (id == "diamond") {
            M(0, -0.85);
            Ln(0.85, 0);
            Ln(0, 0.85);
            Ln(-0.85, 0);
            cairo_close_path(cr);
            cairo_stroke(cr);
        } else if (id == "text") {
            M(-0.7, -0.62);
            Ln(-0.7, -0.8);
            Ln(0.7, -0.8);
            Ln(0.7, -0.62);
            M(0, -0.8);
            Ln(0, 0.8);
            M(-0.3, 0.8);
            Ln(0.3, 0.8);
            cairo_stroke(cr);
        } else if (id == "note") {
            M(-0.75, -0.75);
            Ln(0.75, -0.75);
            Ln(0.75, 0.3);
            Ln(0.3, 0.75);
            Ln(-0.75, 0.75);
            cairo_close_path(cr);
            cairo_stroke(cr);
            M(0.75, 0.3);
            Ln(0.3, 0.3);
            Ln(0.3, 0.75);
            cairo_stroke(cr);
            M(-0.45, -0.35);
            Ln(0.4, -0.35);
            M(-0.45, 0.0);
            Ln(0.2, 0.0);
            cairo_stroke(cr);
        } else if (id == "image") {
            cairoRoundedRect(cr, cx - 0.82 * h, cy - 0.66 * h, 1.64 * h, 1.32 * h, 0.2 * h);
            cairo_stroke(cr);
            M(-0.6, 0.45);
            Ln(-0.15, -0.05);
            Ln(0.15, 0.25);
            Ln(0.35, 0.05);
            Ln(0.62, 0.45);
            cairo_stroke(cr);
            cairo_arc(cr, cx + 0.32 * h, cy - 0.3 * h, 0.13 * h, 0, 2 * M_PI);
            cairo_fill(cr);
        } else if (id == "undo" || id == "redo") {
            const double sx = id == "undo" ? 1 : -1;
            cairo_save(cr);
            cairo_translate(cr, cx, cy);
            cairo_scale(cr, sx, 1);
            cairo_arc(cr, 0.1 * h, 0.15 * h, 0.6 * h, M_PI * 1.05, M_PI * 2.35);
            cairo_stroke(cr);
            cairo_move_to(cr, -0.75 * h, -0.45 * h);
            cairo_line_to(cr, -0.5 * h, 0.1 * h);
            cairo_line_to(cr, 0.02 * h, -0.2 * h);
            cairo_stroke(cr);
            cairo_restore(cr);
        } else if (id == "layer") {
            for (int i = 0; i < 2; ++i) {
                const double y = -0.25 + i * 0.5;
                M(0, y - 0.45);
                Ln(0.8, y);
                Ln(0, y + 0.45);
                Ln(-0.8, y);
                cairo_close_path(cr);
                if (i == 0) {
                    cairo_fill_preserve(cr);
                }
                cairo_stroke(cr);
            }
        } else if (id == "clear") {
            M(-0.7, -0.5);
            Ln(0.7, -0.5);
            M(-0.25, -0.5);
            Ln(-0.2, -0.78);
            Ln(0.2, -0.78);
            Ln(0.25, -0.5);
            cairo_stroke(cr);
            M(-0.52, -0.5);
            Ln(-0.42, 0.82);
            Ln(0.42, 0.82);
            Ln(0.52, -0.5);
            cairo_stroke(cr);
        } else if (id == "close") {
            M(-0.55, -0.55);
            Ln(0.55, 0.55);
            M(0.55, -0.55);
            Ln(-0.55, 0.55);
            cairo_stroke(cr);
        } else if (id == "fill") {
            cairoRoundedRect(cr, cx - 0.7 * h, cy - 0.7 * h, 1.4 * h, 1.4 * h, 0.25 * h);
            cairo_stroke_preserve(cr);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * 0.35);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }

    static bool itemActive(const SBarItem& it) {
        switch (it.kind) {
            case 0: return s_s.tool == it.value;
            case 1: return s_s.color == it.value;
            case 2: return s_s.size == it.value;
            case 4: {
                if (it.id == "fill")
                    return s_s.fill;
                if (it.id == "layer") {
                    auto* B = board();
                    return B && B->onTop;
                }
                return false;
            }
            default: return false;
        }
    }

    static bool itemEnabled(const SBarItem& it) {
        auto* B = board();
        if (it.id == "undo")
            return B && !B->undo.empty();
        if (it.id == "redo")
            return B && !B->redo.empty();
        if (it.id == "clear")
            return B && !B->elems.empty();
        return true;
    }

    static void paintBar(double scale) {
        const double W = s_s.bar.w, H = s_s.bar.h;
        const double k = s_s.barK * scale;
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::ceil(W * k), std::ceil(H * k));
        cairo_t*         cr   = cairo_create(surf);
        cairo_scale(cr, k, k);
        cairoGlassPanel(cr, W, H, 16, theme.accent);
        const auto pal = palette();
        // separators
        for (size_t i = 1; i < s_s.items.size(); ++i) {
            const auto& a = s_s.items[i - 1];
            const auto& b = s_s.items[i];
            if (b.box.x - (a.box.x + a.box.w) > 8) {
                const double x = std::round((a.box.x + a.box.w + b.box.x) / 2) + 0.5;
                cairo_move_to(cr, x, 14);
                cairo_line_to(cr, x, H - 14);
                cairo_set_source_rgba(cr, theme.fg.r, theme.fg.g, theme.fg.b, 0.14);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
            }
        }
        for (size_t i = 0; i < s_s.items.size(); ++i) {
            const auto& it   = s_s.items[i];
            const bool  act  = itemActive(it);
            const bool  hov  = (int)i == s_s.hover;
            const bool  en   = itemEnabled(it);
            const auto  b    = it.box;
            const auto  fg   = en ? (act ? theme.bgDarker : (hov ? theme.fgBright : theme.fg)) : withA(theme.fg, 0.3);
            if (it.kind == 0 || it.kind == 3 || it.kind == 4) {
                if (act) {
                    cairoRoundedRect(cr, b.x + 1, b.y + 1, b.w - 2, b.h - 2, 10);
                    cairo_set_source_rgba(cr, theme.accent.r, theme.accent.g, theme.accent.b, 0.95);
                    cairo_fill(cr);
                } else if (hov && en) {
                    cairoRoundedRect(cr, b.x + 1, b.y + 1, b.w - 2, b.h - 2, 10);
                    cairo_set_source_rgba(cr, theme.fg.r, theme.fg.g, theme.fg.b, 0.10);
                    cairo_fill(cr);
                }
                CHyprColor ic = fg;
                if (it.id == "close" && hov)
                    ic = CHyprColor{1.0, 0.45, 0.5, 1};
                if (it.kind == 0 && !act && it.value == s_s.tool)
                    ic = theme.accent;
                icon(cr, it.id, b.x + b.w / 2, b.y + b.h / 2, 18, ic);
            } else if (it.kind == 1) {
                const auto   col = pal[it.value];
                const double r   = act ? 9.5 : (hov ? 9 : 8);
                const Vector2D c = b.middle();
                if (act) {
                    cairo_arc(cr, c.x, c.y, 13, 0, 2 * M_PI);
                    cairo_set_source_rgba(cr, col.r, col.g, col.b, 0.9);
                    cairo_set_line_width(cr, 1.6);
                    cairo_stroke(cr);
                }
                cairo_arc(cr, c.x, c.y, r, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, col.r, col.g, col.b, 1);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
            } else if (it.kind == 2) {
                const Vector2D c   = b.middle();
                const double   r   = 2 + it.value * 2.3;
                const auto     col = pal[s_s.color];
                if (act) {
                    cairoRoundedRect(cr, b.x + 2, b.y + 2, b.w - 4, b.h - 4, 9);
                    cairo_set_source_rgba(cr, theme.fg.r, theme.fg.g, theme.fg.b, 0.14);
                    cairo_fill(cr);
                }
                cairo_arc(cr, c.x, c.y, r, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, col.r, col.g, col.b, act || hov ? 1.0 : 0.6);
                cairo_fill(cr);
            }
        }
        cairo_destroy(cr);
        s_s.barTex      = cairoToTexture(surf);
        s_s.barTexScale = scale;
        cairo_surface_destroy(surf);
        s_s.barDirty = false;
    }

    static int barItemAt(const Vector2D& global) {
        const auto m = monitor();
        if (!m || !s_s.active)
            return -1;
        const Vector2D l = (global - m->m_position - s_s.bar.pos()) / s_s.barK;
        for (size_t i = 0; i < s_s.items.size(); ++i)
            if (s_s.items[i].box.containsPoint(l))
                return i;
        return -1;
    }

    static bool overBar(const Vector2D& global) {
        const auto m = monitor();
        if (!m || !s_s.active)
            return false;
        return barScreen().copy().translate(m->m_position).containsPoint(global);
    }

    double wbBottomInset(PHLMONITOR m) {
        if (!s_s.active || monitor() != m)
            return 0;
        return s_s.bar.h * s_s.barK + 14;
    }

    void wbGlassBoxes(PHLMONITOR m, std::vector<std::pair<CBox, double>>& out) {
        if (!s_s.active || monitor() != m)
            return;
        const double a = clamp01((now() - s_s.t0) / 0.25);
        if (a > 0.5)
            out.push_back({barScreen().copy().translate({0.0, (1 - easeOutCubic(a)) * 16}), 16 * s_s.barK});
    }

    void wbDrawUI(CRenderContext& ctx, PHLMONITOR m) {
        if (!s_s.active || monitor() != m)
            return;
        const double T = now();
        // mode frame: a faint accent glow along the screen edge
        {
            const double a = clamp01((T - s_s.t0) / 0.35);
            SPrim        f;
            f.mode      = PRIM_RRECT_LINE;
            f.box       = CBox{{0, 0}, m->m_size};
            f.thick     = 1.5;
            f.glow      = 26;
            f.round     = 0;
            f.intensity = 0.55;
            f.color     = withA(theme.accent, 0.38 * a);
            drawPrim(ctx, f);
        }
        if (s_s.barDirty || !s_s.barTex || s_s.barTexScale != m->m_scale)
            paintBar(m->m_scale);
        const double a  = clamp01((T - s_s.t0) / 0.25);
        const double yo = (1 - easeOutCubic(a)) * 16;
        const CBox   bs = barScreen().copy().translate({0.0, yo});
        {
            SPrim sh;
            sh.mode      = PRIM_SHADOW;
            sh.glow      = 24;
            sh.box       = bs.copy().expand(24).translate({0.0, 6.0});
            sh.round     = 16;
            sh.intensity = 0.5 * a;
            sh.color     = CHyprColor{0, 0, 0, 1};
            drawPrim(ctx, sh);
        }
        drawTexSimple(ctx, s_s.barTex, bs, (float)a);

        // tooltip for the hovered item
        if (s_s.hover >= 0 && s_s.hover < (int)s_s.items.size() && T - s_s.hoverT > 0.35) {
            const auto& it = s_s.items[s_s.hover];
            if (s_s.tipFor != s_s.hover || !s_s.tipTex.tex) {
                const std::string txt = it.key.empty() ? it.tip : it.tip + "   " + it.key;
                s_s.tipTex            = textTexture(txt, "Adwaita Sans, sans-serif", 12, theme.fgBright, m->m_scale);
                s_s.tipFor            = s_s.hover;
            }
            if (s_s.tipTex.tex) {
                const double   ta = clamp01((T - s_s.hoverT - 0.35) / 0.12);
                const Vector2D c{bs.x + (it.box.x + it.box.w / 2) * s_s.barK, bs.y - 10};
                const CBox     pill{std::round(c.x - s_s.tipTex.size.x / 2 - 9), std::round(c.y - s_s.tipTex.size.y - 8), s_s.tipTex.size.x + 18, s_s.tipTex.size.y + 8};
                SPrim          p;
                p.mode  = PRIM_RRECT_FILL;
                p.box   = pill;
                p.round = pill.h / 2;
                p.color = withA(theme.bgDarker, 0.92 * ta);
                drawPrim(ctx, p);
                SPrim o = p;
                o.mode      = PRIM_RRECT_LINE;
                o.thick     = 1;
                o.intensity = 0;
                o.color     = withA(theme.accent, 0.35 * ta);
                drawPrim(ctx, o);
                drawTexSimple(ctx, s_s.tipTex.tex, CBox{pill.x + 9, pill.y + 4, s_s.tipTex.size.x, s_s.tipTex.size.y}, (float)ta);
            }
        }

        // brush preview at the pointer
        if (!overBar(g->cursor) && m->logicalBox().containsPoint(g->cursor) && !s_s.editing && s_s.g != WG_PAN && !s_s.space) {
            const Vector2D p = g->cursor - m->m_position;
            const auto     pal = palette();
            if (s_s.tool == T_PEN || s_s.tool == T_HIGHLIGHTER) {
                const double r = SIZES[s_s.size] * (s_s.tool == T_HIGHLIGHTER ? 2.8 : 1.0);
                SPrim        ring;
                ring.mode      = PRIM_RING;
                ring.box       = CBox{p.x - r - 6, p.y - r - 6, r * 2 + 12, r * 2 + 12};
                ring.radius    = r + 0.5;
                ring.thick     = 1.1;
                ring.glow      = 0.5;
                ring.intensity = 0;
                ring.color     = withA(pal[s_s.color], 0.8);
                drawPrim(ctx, ring);
            } else if (s_s.tool == T_ERASER || s_s.g == WG_ERASE) {
                const double r = 9;
                SPrim        ring;
                ring.mode      = PRIM_RING;
                ring.box       = CBox{p.x - r - 6, p.y - r - 6, r * 2 + 12, r * 2 + 12};
                ring.radius    = r;
                ring.thick     = 1.2;
                ring.glow      = 0.5;
                ring.intensity = 0;
                ring.color     = withA(theme.fg, 0.75);
                drawPrim(ctx, ring);
            } else if (s_s.tool == T_LASER) {
                SPrim gl;
                gl.mode      = PRIM_GLOW;
                gl.box       = CBox{p.x - 14, p.y - 14, 28, 28};
                gl.glow      = 3.5;
                gl.intensity = 0.9;
                gl.color     = CHyprColor{1.0, 0.12, 0.15, 1};
                gl.color2    = CHyprColor{1.0, 0.8, 0.8, 1};
                gl.additive  = true;
                drawPrim(ctx, gl);
            }
        }
    }

    // ------------------------------------------------------------------ cursor
    static void updateCursor() {
        if (!s_s.active)
            return;
        if (overBar(g->cursor)) {
            setCursorShape(s_s.hover >= 0 ? "pointer" : "default");
            return;
        }
        if (s_s.g == WG_PAN || s_s.space || s_s.tool == T_HAND) {
            setCursorShape(s_s.g == WG_PAN ? "grabbing" : "grab");
            return;
        }
        switch (s_s.tool) {
            case T_SELECT: {
                if (s_s.g == WG_MOVE) {
                    setCursorShape("move");
                    return;
                }
                setCursorShape("default");
                return;
            }
            case T_TEXT: setCursorShape("text"); return;
            case T_PEN:
            case T_HIGHLIGHTER:
            case T_ERASER:
            case T_LASER: setCursorShape("crosshair"); return;
            default: setCursorShape("crosshair"); return;
        }
    }

    // ------------------------------------------------------------------ images
    static bool runSync(std::vector<std::string> args, const std::string& stdoutFile) {
        std::vector<char*> argv;
        for (auto& a : args)
            argv.push_back(a.data());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (!stdoutFile.empty())
            posix_spawn_file_actions_addopen(&fa, 1, stdoutFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        else
            posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        pid_t pid = 0;
        bool  ok  = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
        if (ok) {
            int st = 0;
            if (waitpid(pid, &st, 0) == pid)
                ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        }
        return ok;
    }

    static std::string readFile(const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    static std::string uriToPath(std::string u) {
        while (!u.empty() && (u.back() == '\n' || u.back() == '\r'))
            u.pop_back();
        if (const size_t nl = u.find('\n'); nl != std::string::npos)
            u = u.substr(0, nl);
        if (u.rfind("file://", 0) == 0)
            u = u.substr(7);
        std::string out;
        for (size_t i = 0; i < u.size(); ++i) {
            if (u[i] == '%' && i + 2 < u.size()) {
                out += (char)std::stoi(u.substr(i + 1, 2), nullptr, 16);
                i += 2;
            } else
                out += u[i];
        }
        return out;
    }

    // decode (and downscale) an image file into a cairo surface; worker thread
    static cairo_surface_t* decodeImage(const std::string& path) {
        std::string png = path;
        std::string lower = path;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (!lower.ends_with(".png")) {
            png = runtimeDir() + "/wb-convert-" + std::to_string((long long)(now() * 1000)) + ".png";
            if (!runSync({"magick", path + "[0]", "-auto-orient", "-resize", "2048x2048>", "png32:" + png}, ""))
                return nullptr;
        }
        cairo_surface_t* s = cairo_image_surface_create_from_png(png.c_str());
        if (png != path)
            std::filesystem::remove(png);
        if (!s || cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
            if (s)
                cairo_surface_destroy(s);
            return nullptr;
        }
        const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
        const int M = 2048;
        if (w > M || h > M) {
            const double     k  = std::min((double)M / w, (double)M / h);
            const int        nw = std::max(1, (int)(w * k)), nh = std::max(1, (int)(h * k));
            cairo_surface_t* d  = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, nw, nh);
            cairo_t*         cr = cairo_create(d);
            cairo_scale(cr, k, k);
            cairo_set_source_surface(cr, s, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
            cairo_paint(cr);
            cairo_destroy(cr);
            cairo_surface_destroy(s);
            s = d;
        }
        return s;
    }

    static void insertImageSurface(cairo_surface_t* s, const std::string& path, const Vector2D& at, const std::string& ws) {
        if (!s)
            return;
        if (!s_s.active || s_s.wsName != ws) {
            cairo_surface_destroy(s);
            return;
        }
        auto img  = makeShared<SImageData>();
        img->px   = {(double)cairo_image_surface_get_width(s), (double)cairo_image_surface_get_height(s)};
        img->tex  = cairoToTexture(s);
        img->path = path;
        cairo_surface_destroy(s);
        auto* B = board();
        if (!B)
            return;
        const double z    = zoomNow();
        const double maxS = 560.0 / z; // comfortable on-screen size
        const double k    = std::min(1.0 / z, maxS / std::max(img->px.x, img->px.y));
        const Vector2D sz = img->px * k;
        pushUndo();
        SElem e;
        e.id    = B->nextId++;
        e.kind  = K_IMAGE;
        e.img   = img;
        e.a     = at - sz / 2.0;
        e.b     = at + sz / 2.0;
        e.bornT = now();
        B->elems.push_back(e);
        s_s.sel  = {e.id};
        s_s.tool = T_SELECT;
        s_s.barDirty = true;
        damage();
        audioPlayClick(1.5);
    }

    static void loadImageFile(const std::string& path, const Vector2D& at) {
        const std::string ws = s_s.wsName;
        startWorker([path, at, ws]() {
            cairo_surface_t* s = decodeImage(path);
            runOnMain([s, path, at, ws]() {
                if (!s) {
                    uiHint("Couldn't open that image", 2.2, true);
                    return;
                }
                insertImageSurface(s, path, at, ws);
            });
        });
    }

    static void addTextElement(const std::string& text, const Vector2D& at);

    // Ctrl+V: an image, an image file, or text from the clipboard
    static void pasteClipboard(const Vector2D& at) {
        const std::string ws  = s_s.wsName;
        const std::string dir = runtimeDir();
        startWorker([at, ws, dir]() {
            const std::string typesF = dir + "/wb-clip-types";
            if (!runSync({"wl-paste", "--list-types"}, typesF)) {
                runOnMain([] { uiHint("The clipboard is empty", 1.8); });
                return;
            }
            const std::string types = readFile(typesF);
            for (const char* t : {"image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp", "image/svg+xml"}) {
                if (types.find(t) == std::string::npos)
                    continue;
                std::string ext = std::string(t).substr(6);
                if (ext == "svg+xml")
                    ext = "svg";
                // keep pasted images next to the selection screenshots so they survive
                const std::string keepDir = homeDir() + "/Pictures/canvas";
                std::filesystem::create_directories(keepDir);
                const std::string f = keepDir + "/board-" + std::to_string((long long)(now() * 1000)) + "." + ext;
                if (!runSync({"wl-paste", "--no-newline", "--type", t}, f))
                    break;
                cairo_surface_t* s = decodeImage(f);
                runOnMain([s, f, at, ws]() {
                    if (!s) {
                        uiHint("Couldn't read the clipboard image", 2.2, true);
                        return;
                    }
                    insertImageSurface(s, f, at, ws);
                });
                return;
            }
            if (types.find("text/uri-list") != std::string::npos) {
                const std::string f = dir + "/wb-clip-uri";
                if (runSync({"wl-paste", "--no-newline", "--type", "text/uri-list"}, f)) {
                    const std::string p = uriToPath(readFile(f));
                    std::string       lower = p;
                    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                    for (const char* ext : {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".svg", ".tif", ".tiff"}) {
                        if (lower.ends_with(ext)) {
                            cairo_surface_t* s = decodeImage(p);
                            runOnMain([s, p, at, ws]() {
                                if (s)
                                    insertImageSurface(s, p, at, ws);
                            });
                            return;
                        }
                    }
                }
            }
            if (types.find("text/plain") != std::string::npos || types.find("UTF8_STRING") != std::string::npos) {
                const std::string f = dir + "/wb-clip-text";
                if (runSync({"wl-paste", "--no-newline", "--type", "text/plain;charset=utf-8"}, f) || runSync({"wl-paste", "--no-newline"}, f)) {
                    std::string text = readFile(f);
                    if (text.size() > 4000)
                        text = text.substr(0, 4000);
                    runOnMain([text, at, ws]() {
                        if (s_s.active && s_s.wsName == ws && !text.empty())
                            addTextElement(text, at);
                    });
                    return;
                }
            }
            runOnMain([] { uiHint("Nothing pasteable on the clipboard", 1.8); });
        });
    }

    static void pickImage(const Vector2D& at) {
        const std::string ws  = s_s.wsName;
        const std::string out = runtimeDir() + "/wb-pick";
        uiHint("Pick an image…", 1.5);
        startWorker([at, ws, out]() {
            const bool ok = runSync({"zenity", "--file-selection", "--title=Add an image to the whiteboard",
                                     "--file-filter=Images | *.png *.jpg *.jpeg *.webp *.gif *.bmp *.svg *.tif *.tiff *.PNG *.JPG *.JPEG"},
                                    out);
            std::string p = ok ? readFile(out) : "";
            while (!p.empty() && (p.back() == '\n' || p.back() == '\r'))
                p.pop_back();
            if (p.empty())
                return;
            cairo_surface_t* s = decodeImage(p);
            runOnMain([s, p, at, ws]() {
                if (!s) {
                    uiHint("Couldn't open that image", 2.2, true);
                    return;
                }
                insertImageSurface(s, p, at, ws);
            });
        });
    }

    // ------------------------------------------------------------------ editing ops
    static void commitText() {
        if (!s_s.editing)
            return;
        s_s.editing = false;
        auto* B     = board();
        if (!B)
            return;
        // empty text boxes vanish (notes stay: an empty sticky is still a sticky)
        std::erase_if(B->elems, [](const SElem& e) { return e.id == s_s.editId && e.kind == K_TEXT && e.text.empty(); });
        s_s.editId = 0;
        damage();
    }

    static void addTextElement(const std::string& text, const Vector2D& at) {
        auto* B = board();
        if (!B)
            return;
        commitText();
        pushUndo();
        SElem e;
        e.id       = B->nextId++;
        e.kind     = K_TEXT;
        e.color    = palette()[s_s.color];
        e.fontSize = (14 + s_s.size * 6) / zoomNow();
        e.text     = text;
        e.a        = at;
        e.bornT    = now();
        relayout(e);
        B->elems.push_back(e);
        s_s.sel  = {e.id};
        s_s.barDirty = true;
        damage();
    }

    static void startText(const Vector2D& at, bool note) {
        auto* B = board();
        if (!B)
            return;
        commitText();
        pushUndo();
        SElem e;
        e.id    = B->nextId++;
        e.kind  = note ? K_NOTE : K_TEXT;
        e.color = palette()[s_s.color];
        if (note && s_s.color == 0)
            e.color = theme.yellow; // a classic sticky
        const double z = zoomNow();
        e.fontSize     = note ? 19 / z : (14 + s_s.size * 6) / z;
        if (note) {
            const double w = NOTE_W / z;
            e.a            = at - Vector2D{w / 2, NOTE_MIN_H / z / 2};
            e.b            = e.a + Vector2D{w, NOTE_MIN_H / z};
            // scale the note's padding with zoom via its font size ratio
        } else {
            e.a = at - Vector2D{0.0, e.fontSize * 0.62};
        }
        e.bornT = now();
        relayout(e);
        B->elems.push_back(e);
        s_s.editing = true;
        s_s.editId  = e.id;
        s_s.caretT  = now();
        s_s.sel.clear();
        damage();
    }

    static void deleteSelection() {
        auto* B = board();
        if (!B || s_s.sel.empty())
            return;
        pushUndo();
        std::erase_if(B->elems, [](const SElem& e) { return isSelected(e.id); });
        s_s.sel.clear();
        s_s.barDirty = true;
        damage();
    }

    static void duplicateSelection() {
        auto* B = board();
        if (!B || s_s.sel.empty())
            return;
        pushUndo();
        std::vector<uint64_t> fresh;
        const double          off = 22 / zoomNow();
        const size_t          n   = B->elems.size();
        for (size_t i = 0; i < n; ++i) {
            if (!isSelected(B->elems[i].id))
                continue;
            SElem e = B->elems[i];
            e.id    = B->nextId++;
            translateElem(e, {off, off});
            e.bornT = now();
            fresh.push_back(e.id);
            B->elems.push_back(e);
        }
        s_s.sel = fresh;
        damage();
    }

    static void undo() {
        auto* B = board();
        if (!B || B->undo.empty())
            return;
        commitText();
        B->redo.push_back(B->elems);
        B->elems = B->undo.back();
        B->undo.pop_back();
        s_s.sel.clear();
        s_s.barDirty = true;
        damage();
        audioPlayClick(0.9);
    }

    static void redo() {
        auto* B = board();
        if (!B || B->redo.empty())
            return;
        commitText();
        B->undo.push_back(B->elems);
        B->elems = B->redo.back();
        B->redo.pop_back();
        s_s.sel.clear();
        s_s.barDirty = true;
        damage();
        audioPlayClick(1.1);
    }

    static void clearBoard() {
        auto* B = board();
        if (!B || B->elems.empty())
            return;
        commitText();
        pushUndo();
        B->elems.clear();
        s_s.sel.clear();
        s_s.barDirty = true;
        damage();
        uiHint("Board cleared  ·  Ctrl+Z brings it back", 2.2);
    }

    static void setTool(int t) {
        if (t == s_s.tool)
            return;
        commitText();
        if (t != T_SELECT)
            s_s.sel.clear();
        s_s.tool     = t;
        s_s.barDirty = true;
        updateCursor();
        damage();
        if (t == T_IMAGE) {
            pickImage(toCanvas(monCenter(monitor())));
            s_s.tool = T_SELECT;
        }
    }

    static void applyToSelection(const std::function<void(SElem&)>& fn) {
        auto* B = board();
        if (!B || s_s.sel.empty())
            return;
        pushUndo();
        for (auto& e : B->elems)
            if (isSelected(e.id)) {
                fn(e);
                e.tKey.clear();
            }
        damage();
    }

    static void setColor(int i) {
        s_s.color    = i;
        s_s.barDirty = true;
        const auto c = palette()[i];
        applyToSelection([c](SElem& e) {
            if (e.kind != K_IMAGE)
                e.color = c;
        });
        if (s_s.editing)
            if (SElem* e = findElem(s_s.editId)) {
                e->color = c;
                e->tKey.clear();
            }
        damage();
    }

    static void setSize(int i) {
        s_s.size     = std::clamp(i, 0, 3);
        s_s.barDirty = true;
        const double z = zoomNow();
        applyToSelection([i, z](SElem& e) {
            const double r = SIZES[std::clamp(i, 0, 3)] / z;
            if (e.kind == K_STROKE && !e.pts.empty()) {
                double avg = 0;
                for (auto& p : e.pts)
                    avg += p.r;
                avg /= e.pts.size();
                const double k = (e.alpha < 1 ? r * 2.8 : r) / std::max(1e-6, avg);
                for (auto& p : e.pts)
                    p.r *= k;
                e.from.clear();
                e.width *= k;
            } else if (e.kind == K_TEXT) {
                e.fontSize = (14 + std::clamp(i, 0, 3) * 6) / z;
                relayout(e);
            } else if (e.kind != K_IMAGE && e.kind != K_NOTE)
                e.width = r;
        });
        damage();
    }

    // ------------------------------------------------------------------ session
    bool wbActive() {
        return s_s.active;
    }

    bool wbActiveOn(PHLMONITOR m) {
        return s_s.active && monitor() == m;
    }

    bool wbHasContent(SCanvas* c) {
        auto* B = boardOf(c);
        return B && !B->elems.empty();
    }

    bool wbOwnsMouse() {
        return s_s.active && s_s.g != WG_NONE;
    }

    static void closeSession(bool quiet = false) {
        if (!s_s.active)
            return;
        commitText();
        // finish a gesture in progress
        if (s_s.hasCur) {
            s_s.hasCur = false;
            s_s.cur    = {};
        }
        s_s.g      = WG_NONE;
        s_s.active = false;
        s_s.sel.clear();
        s_s.doomed.clear();
        s_s.trail.clear();
        s_s.eaten.clear();
        s_s.space = false;
        clearCursorShape();
        if (auto m = monitor())
            g_pHyprRenderer->damageMonitor(m);
        if (!quiet) {
            audioPlayClick(0.8);
            auto* B = board();
            if (B && !B->elems.empty() && !B->onTop)
                uiHint("Ink stays on the canvas, under your windows  ·  Super+D to edit again", 2.6);
        }
        s_s.c = nullptr;
    }

    void wbToggle(SCanvas* c) {
        if (s_s.active && s_s.c == c) {
            closeSession();
            return;
        }
        if (s_s.active)
            closeSession(true);
        if (!c || !c->active) {
            uiHint("The whiteboard lives on the canvas  ·  Super+E first", 2.5);
            return;
        }
        s_s.active   = true;
        s_s.c        = c;
        s_s.mon      = canvasMonitor(c);
        s_s.wsName   = c->wsName;
        s_s.t0       = now();
        s_s.g        = WG_NONE;
        s_s.hasCur   = false;
        s_s.hover    = -1;
        s_s.barDirty = true;
        buildBar();
        placeBar();
        s_boards[c->wsName]; // make sure the board exists
        inputClearHover();
        updateCursor();
        uiHint("Whiteboard  ·  P pen  ·  H highlight  ·  A arrow  ·  T text  ·  N note  ·  hold a stroke to snap it  ·  Esc to finish", 4.0);
        audioPlayClick(1.3);
        damage();
    }

    void wbInit() {
        s_s = {};
        s_boards.clear();
    }

    void wbDestroy() {
        if (s_s.active)
            closeSession(true);
        s_s = {};
        s_boards.clear(); // textures go with the elements
    }

    // ------------------------------------------------------------------ pointer input
    static void beginStroke(const Vector2D& global, bool highlighter) {
        auto* B = board();
        if (!B)
            return;
        const double z = zoomNow();
        s_s.zAtStart   = z;
        s_s.fx         = SOneEuro{};
        s_s.fy         = SOneEuro{};
        s_s.fx.minCut = s_s.fy.minCut = highlighter ? 1.4 : 2.2;
        s_s.fx.beta = s_s.fy.beta = highlighter ? 0.015 : 0.028;
        s_s.cur        = {};
        s_s.cur.kind   = K_STROKE;
        s_s.cur.color  = palette()[s_s.color];
        s_s.cur.alpha  = highlighter ? 0.42 : 1.0;
        s_s.cur.width  = SIZES[s_s.size] * (highlighter ? 2.8 : 1.0) / z;
        s_s.cur.id     = B->nextId++;
        s_s.hasCur     = true;
        s_s.lastT      = now();
        s_s.lastScreen = global;
        s_s.speed      = 0;
        s_s.snapped    = false;
        s_s.holdAnchor = global;
        s_s.holdT0     = now();
        const Vector2D p = toCanvas(global);
        s_s.lastFiltered = {s_s.fx.filter(p.x * z, 1.0 / 120), s_s.fy.filter(p.y * z, 1.0 / 120)};
        s_s.cur.pts.push_back({p, s_s.cur.width * (highlighter ? 1.0 : 0.5)});
        s_s.g = WG_DRAW;
    }

    static void extendStroke(const Vector2D& global) {
        const double T  = now();
        const double dt = std::clamp(T - s_s.lastT, 1.0 / 1000, 0.1);
        const double z  = s_s.zAtStart;
        const Vector2D p = toCanvas(global);
        const double fxv = s_s.fx.filter(p.x * z, dt), fyv = s_s.fy.filter(p.y * z, dt);
        const Vector2D q{fxv / z, fyv / z};
        const double   instSpeed = vlen(global - s_s.lastScreen) / dt;
        s_s.speed                = lerp(s_s.speed, instSpeed, 0.25);
        s_s.lastT                = T;
        s_s.lastScreen           = global;
        if (s_s.cur.pts.empty() || vlen(q - s_s.cur.pts.back().p) * z >= 0.8) {
            double r = s_s.cur.width;
            if (s_s.cur.alpha >= 1) {
                // velocity "pressure": slow is bold, fast is fine; taper in at the start
                const double target = s_s.cur.width * std::clamp(1.22 - s_s.speed / 2200.0, 0.58, 1.22);
                const double prev   = s_s.cur.pts.empty() ? target : s_s.cur.pts.back().r;
                r                   = lerp(prev, target, 0.3);
                const size_t n      = s_s.cur.pts.size();
                if (n < 6)
                    r = std::min(r, s_s.cur.width * (0.5 + 0.5 * n / 6.0) * 1.1);
            }
            s_s.cur.pts.push_back({q, r});
        }
        // hold still to snap
        if (vlen(global - s_s.holdAnchor) > 5) {
            s_s.holdAnchor = global;
            s_s.holdT0     = T;
            if (s_s.snapped) {
                s_s.snapped = false; // moved on: back to free ink
            }
        }
        damage();
    }

    static void endStroke(const Vector2D& global) {
        auto* B = board();
        if (!B || !s_s.hasCur) {
            s_s.hasCur = false;
            return;
        }
        if (s_s.snapped) {
            pushUndo();
            SElem e   = s_s.snapElem;
            e.id      = B->nextId++;
            e.bornT   = 0;
            e.morphT0 = -1;
            e.from.clear();
            B->elems.push_back(e);
        } else {
            // close the gap to where the pointer actually stopped
            const Vector2D end = toCanvas(global);
            if (!s_s.cur.pts.empty() && vlen(end - s_s.cur.pts.back().p) * s_s.zAtStart < 6)
                s_s.cur.pts.push_back({end, s_s.cur.pts.back().r});
            if (s_s.cur.pts.size() == 1) // a dot
                s_s.cur.pts[0].r = s_s.cur.width * 1.1;
            finalizeStroke(s_s.cur, s_s.zAtStart);
            pushUndo();
            B->elems.push_back(s_s.cur);
        }
        s_s.hasCur   = false;
        s_s.cur      = {};
        s_s.snapped  = false;
        s_s.barDirty = true;
        damage();
    }

    static void beginShape(const Vector2D& global) {
        auto* B = board();
        if (!B)
            return;
        const double z = zoomNow();
        s_s.cur        = {};
        s_s.cur.id     = B->nextId++;
        s_s.cur.color  = palette()[s_s.color];
        s_s.cur.width  = SIZES[s_s.size] / z;
        s_s.cur.fill   = s_s.fill;
        switch (s_s.tool) {
            case T_LINE: s_s.cur.kind = K_LINE; break;
            case T_ARROW: s_s.cur.kind = K_ARROW; break;
            case T_RECT: s_s.cur.kind = K_RECT; break;
            case T_ELLIPSE: s_s.cur.kind = K_ELLIPSE; break;
            default: s_s.cur.kind = K_DIAMOND; break;
        }
        s_s.a        = toCanvas(global);
        s_s.cur.a    = s_s.a;
        s_s.cur.b    = s_s.a;
        s_s.hasCur   = true;
        s_s.snapped  = false;
        s_s.g        = WG_SHAPE;
    }

    static void extendShape(const Vector2D& global) {
        Vector2D     b     = toCanvas(global);
        const bool   shift = mods() & MOD_SHIFT;
        const Vector2D d   = b - s_s.a;
        if (shift) {
            if (s_s.cur.kind == K_LINE || s_s.cur.kind == K_ARROW) {
                // 15° steps
                const double ang = std::round(std::atan2(d.y, d.x) / (M_PI / 12)) * (M_PI / 12);
                const double len = vlen(d);
                b                = s_s.a + Vector2D{std::cos(ang), std::sin(ang)} * len;
            } else {
                const double s = std::max(std::abs(d.x), std::abs(d.y));
                b              = s_s.a + Vector2D{d.x < 0 ? -s : s, d.y < 0 ? -s : s};
            }
        }
        s_s.cur.b = b;
        damage();
    }

    static void endShape() {
        auto* B = board();
        if (!B || !s_s.hasCur)
            return;
        const double z   = zoomNow();
        const double len = vlen(s_s.cur.b - s_s.cur.a) * z;
        if (len > 4) {
            pushUndo();
            if (s_s.cur.kind == K_RECT || s_s.cur.kind == K_ELLIPSE || s_s.cur.kind == K_DIAMOND) {
                const CBox b = boxOf(s_s.cur.a, s_s.cur.b);
                s_s.cur.a    = b.pos();
                s_s.cur.b    = b.pos() + b.size();
            }
            B->elems.push_back(s_s.cur);
        }
        s_s.hasCur   = false;
        s_s.barDirty = true;
        damage();
    }

    static void eraseAt(const Vector2D& global) {
        auto* B = board();
        if (!B)
            return;
        const Vector2D p   = toCanvas(global);
        const double   tol = 9.0 / zoomNow();
        // sample along the segment from the last trail point so fast swipes don't skip
        std::vector<Vector2D> samples{p};
        if (!s_s.trail.empty()) {
            const Vector2D a = s_s.trail.back().first;
            const int      n = std::clamp((int)(vlen(p - a) * zoomNow() / 4), 0, 64);
            for (int i = 1; i < n; ++i)
                samples.push_back(lerpv(a, p, (double)i / n));
        }
        for (auto& e : B->elems) {
            if (s_s.doomed.contains(e.id))
                continue;
            if (!elemBounds(e).expand(tol).containsPoint(p) && samples.size() == 1)
                continue;
            for (auto& q : samples) {
                if (elemDist(e, q) <= tol) {
                    s_s.doomed.insert(e.id);
                    break;
                }
            }
        }
        s_s.trail.push_back({p, now()});
        damage();
    }

    static void endErase() {
        auto* B = board();
        if (B && !s_s.doomed.empty()) {
            pushUndo();
            std::erase_if(B->elems, [](const SElem& e) { return s_s.doomed.contains(e.id); });
            s_s.barDirty = true;
        }
        s_s.doomed.clear();
        damage();
    }

    static uint64_t hitElem(const Vector2D& canvasPt) {
        auto* B = board();
        if (!B)
            return 0;
        const double tol = 6.0 / zoomNow();
        for (auto it = B->elems.rbegin(); it != B->elems.rend(); ++it) {
            if (elemDist(*it, canvasPt) <= tol)
                return it->id;
        }
        return 0;
    }

    static CBox selectionBox() {
        CBox u;
        bool first = true;
        for (auto id : s_s.sel) {
            const SElem* e = findElem(id);
            if (!e)
                continue;
            const CBox b = e->kind == K_STROKE ? elemBounds(*e) : (e->kind <= K_DIAMOND ? boxOf(e->a, e->b) : boxOf(e->a, e->b));
            if (first) {
                u     = b;
                first = false;
            } else {
                const double x0 = std::min(u.x, b.x), y0 = std::min(u.y, b.y), x1 = std::max(u.x + u.w, b.x + b.w), y1 = std::max(u.y + u.h, b.y + b.h);
                u               = CBox{x0, y0, x1 - x0, y1 - y0};
            }
        }
        return u;
    }

    // handle index under the pointer (0 tl, 1 tr, 2 bl, 3 br) or -1
    static int handleAt(const Vector2D& global) {
        if (s_s.sel.empty() || !s_s.c)
            return -1;
        CBox u = CBox{};
        bool first = true;
        for (auto id : s_s.sel) {
            const SElem* e = findElem(id);
            if (!e)
                continue;
            const CBox b = elemBounds(*e);
            if (first) {
                u     = b;
                first = false;
            } else {
                const double x0 = std::min(u.x, b.x), y0 = std::min(u.y, b.y), x1 = std::max(u.x + u.w, b.x + b.w), y1 = std::max(u.y + u.h, b.y + b.h);
                u               = CBox{x0, y0, x1 - x0, y1 - y0};
            }
        }
        if (first)
            return -1;
        const Vector2D p0 = canvasToScreen(s_s.c, u.pos()), p1 = canvasToScreen(s_s.c, u.pos() + u.size());
        CBox           sb{p0, p1 - p0};
        sb.expand(6);
        for (int i = 0; i < 4; ++i) {
            const Vector2D h{i % 2 == 0 ? sb.x : sb.x + sb.w, i < 2 ? sb.y : sb.y + sb.h};
            if (vlen(global - h) < 9)
                return i;
        }
        return -1;
    }

    static void scaleSelection(const Vector2D& global) {
        auto* B = board();
        if (!B)
            return;
        const CBox f = s_s.selBox0;
        Vector2D   anchor{s_s.handle % 2 == 0 ? f.x + f.w : f.x, s_s.handle < 2 ? f.y + f.h : f.y};
        Vector2D   p = toCanvas(global);
        CBox       t = boxOf(anchor, p);
        if (t.w < 4 / zoomNow() || t.h < 4 / zoomNow())
            return;
        // keep proportions unless Shift is held (images and text always keep them)
        bool keep = !(mods() & MOD_SHIFT);
        for (auto& o : s_s.orig)
            if (o.kind == K_IMAGE || o.kind == K_TEXT)
                keep = true;
        if (keep && f.w > 0 && f.h > 0) {
            const double k = std::max(t.w / f.w, t.h / f.h);
            t.w            = f.w * k;
            t.h            = f.h * k;
            t.x            = p.x < anchor.x ? anchor.x - t.w : anchor.x;
            t.y            = p.y < anchor.y ? anchor.y - t.h : anchor.y;
        }
        const double ks = std::sqrt(std::max(1e-6, (t.w / std::max(1e-6, f.w)) * (t.h / std::max(1e-6, f.h))));
        for (auto& o : s_s.orig) {
            SElem* e = findElem(o.id);
            if (!e)
                continue;
            *e = o;
            for (auto& q : e->pts) {
                q.p = remap(q.p, f, t);
                q.r = o.alpha < 1 ? q.r : q.r * std::clamp(ks, 0.25, 4.0);
            }
            e->from.clear();
            e->a = remap(o.a, f, t);
            e->b = remap(o.b, f, t);
            if (e->kind == K_TEXT || e->kind == K_NOTE) {
                e->fontSize = o.fontSize * (t.h / std::max(1e-6, f.h));
                if (e->kind == K_TEXT)
                    relayout(*e);
                e->tKey.clear();
            }
        }
        damage();
    }

    bool wbMouseButton(uint32_t button, bool pressed) {
        if (!s_s.active)
            return false;
        const auto     m   = monitor();
        const Vector2D pos = g->cursor;
        if (!m || !m->logicalBox().containsPoint(pos)) {
            return false;
        }
        if (inputOwnsMouse() && s_s.g == WG_NONE)
            return false;
        if (pressed && (mods() & MOD_META))
            return false; // Super+drag still moves windows
        if (pressed && pointerOverLayer(pos) && !overBar(pos))
            return false;

        // toolbar
        if (overBar(pos) && s_s.g == WG_NONE) {
            if (pressed && button == BTN_LEFT) {
                const int i = barItemAt(pos);
                if (i >= 0) {
                    const auto it = s_s.items[i];
                    audioPlayClick(1.2);
                    switch (it.kind) {
                        case 0: setTool(it.value); break;
                        case 1: setColor(it.value); break;
                        case 2: setSize(it.value); break;
                        case 4:
                            if (it.id == "fill") {
                                s_s.fill = !s_s.fill;
                                applyToSelection([](SElem& e) { e.fill = s_s.fill; });
                            } else if (it.id == "layer") {
                                if (auto* B = board()) {
                                    B->onTop = !B->onTop;
                                    uiHint(B->onTop ? "Ink stays above windows" : "Ink goes under windows when you finish", 2.0);
                                }
                            }
                            break;
                        case 3:
                            if (it.id == "undo")
                                undo();
                            else if (it.id == "redo")
                                redo();
                            else if (it.id == "clear")
                                clearBoard();
                            else if (it.id == "close")
                                closeSession();
                            break;
                    }
                    s_s.barDirty = true;
                    damage();
                }
            }
            return true;
        }

        if (!pressed) {
            if (button != s_s.button)
                return s_s.g != WG_NONE || button == BTN_LEFT || button == BTN_RIGHT || button == BTN_MIDDLE;
            switch (s_s.g) {
                case WG_DRAW: endStroke(pos); break;
                case WG_SHAPE: endShape(); break;
                case WG_ERASE: endErase(); break;
                case WG_LASER: break;
                case WG_MOVE:
                    if (!s_s.moved) {
                        // a plain click: keep just the clicked element, and forget the undo step
                        const uint64_t id = hitElem(toCanvas(pos));
                        if (id && !(mods() & MOD_SHIFT))
                            s_s.sel = {id};
                        if (auto* B = board(); B && !B->undo.empty())
                            B->undo.pop_back();
                    }
                    break;
                case WG_RUBBER: {
                    auto* B = board();
                    if (B) {
                        const CBox r = boxOf(s_s.rubA, s_s.rubB);
                        if (!(mods() & MOD_SHIFT))
                            s_s.sel.clear();
                        for (auto& e : B->elems) {
                            const CBox eb = elemBounds(e);
                            if (r.containsPoint(eb.pos()) && r.containsPoint(eb.pos() + eb.size()) && !isSelected(e.id))
                                s_s.sel.push_back(e.id);
                        }
                    }
                    break;
                }
                default: break;
            }
            s_s.g = WG_NONE;
            updateCursor();
            damage();
            return true;
        }

        // press
        s_s.button = button;
        if (button == BTN_MIDDLE || (button == BTN_LEFT && (s_s.space || s_s.tool == T_HAND))) {
            s_s.g       = WG_PAN;
            s_s.panLast = pos;
            updateCursor();
            return true;
        }
        if (button == BTN_RIGHT) {
            // right drag erases with any tool
            commitText();
            s_s.g = WG_ERASE;
            s_s.trail.clear();
            eraseAt(pos);
            return true;
        }
        if (button != BTN_LEFT)
            return true;

        const Vector2D cp = toCanvas(pos);
        const double   T  = now();
        const bool     dbl = T - s_s.lastClickT < 0.35 && vlen(pos - s_s.lastClickPos) < 6;
        s_s.lastClickT     = T;
        s_s.lastClickPos   = pos;

        if (s_s.editing) {
            // clicking outside the text being edited finishes it
            const SElem* e = findElem(s_s.editId);
            if (e && boxOf(e->a, e->b).expand(8 / zoomNow()).containsPoint(cp))
                return true;
            commitText();
            if (s_s.tool == T_TEXT || s_s.tool == T_NOTE)
                return true; // the click only ends the edit
        }

        switch (s_s.tool) {
            case T_PEN: beginStroke(pos, false); break;
            case T_HIGHLIGHTER: beginStroke(pos, true); break;
            case T_LASER:
                s_s.g = WG_LASER;
                s_s.trail.push_back({cp, T});
                break;
            case T_ERASER:
                s_s.g = WG_ERASE;
                s_s.trail.clear();
                eraseAt(pos);
                break;
            case T_LINE:
            case T_ARROW:
            case T_RECT:
            case T_ELLIPSE:
            case T_DIAMOND: beginShape(pos); break;
            case T_TEXT: {
                const uint64_t id = hitElem(cp);
                const SElem*   e  = id ? findElem(id) : nullptr;
                if (e && (e->kind == K_TEXT || e->kind == K_NOTE)) {
                    pushUndo();
                    s_s.editing = true;
                    s_s.editId  = id;
                    s_s.caretT  = T;
                } else
                    startText(cp, false);
                break;
            }
            case T_NOTE: startText(cp, true); break;
            case T_SELECT: {
                const int h = handleAt(pos);
                if (h >= 0) {
                    pushUndo();
                    s_s.g       = WG_SCALE;
                    s_s.handle  = h;
                    s_s.selBox0 = selectionBox();
                    s_s.orig.clear();
                    for (auto id : s_s.sel)
                        if (const SElem* e = findElem(id))
                            s_s.orig.push_back(*e);
                    break;
                }
                const uint64_t id = hitElem(cp);
                if (id) {
                    const SElem* e = findElem(id);
                    if (dbl && e && (e->kind == K_TEXT || e->kind == K_NOTE)) {
                        pushUndo();
                        s_s.editing = true;
                        s_s.editId  = id;
                        s_s.caretT  = T;
                        s_s.sel.clear();
                        break;
                    }
                    if (mods() & MOD_SHIFT) {
                        if (isSelected(id))
                            std::erase(s_s.sel, id);
                        else
                            s_s.sel.push_back(id);
                    } else if (!isSelected(id))
                        s_s.sel = {id};
                    pushUndo();
                    s_s.g     = WG_MOVE;
                    s_s.dragA = cp;
                    s_s.moved = false;
                    s_s.orig.clear();
                    for (auto sid : s_s.sel)
                        if (const SElem* se = findElem(sid))
                            s_s.orig.push_back(*se);
                } else {
                    if (!(mods() & MOD_SHIFT))
                        s_s.sel.clear();
                    s_s.g    = WG_RUBBER;
                    s_s.rubA = s_s.rubB = cp;
                }
                break;
            }
            default: break;
        }
        updateCursor();
        damage();
        return true;
    }

    bool wbMouseMove(const Vector2D& pos) {
        if (!s_s.active)
            return false;
        const auto m = monitor();
        if (!m)
            return false;
        if (inputOwnsMouse() && s_s.g == WG_NONE)
            return false;
        const bool onMon = m->logicalBox().containsPoint(pos);

        // toolbar hover
        const int h = overBar(pos) && s_s.g == WG_NONE ? barItemAt(pos) : -1;
        if (h != s_s.hover) {
            s_s.hover    = h;
            s_s.hoverT   = now();
            s_s.barDirty = true;
            damage();
        }

        switch (s_s.g) {
            case WG_DRAW: extendStroke(pos); break;
            case WG_SHAPE: extendShape(pos); break;
            case WG_ERASE: eraseAt(pos); break;
            case WG_LASER:
                s_s.trail.push_back({toCanvas(pos), now()});
                damage();
                break;
            case WG_PAN: {
                const Vector2D d = pos - s_s.panLast;
                s_s.panLast      = pos;
                if (s_s.c)
                    canvasPanBy(s_s.c, d);
                break;
            }
            case WG_MOVE: {
                const Vector2D cp = toCanvas(pos);
                const Vector2D d  = cp - s_s.dragA;
                if (vlen(d) * zoomNow() > 2)
                    s_s.moved = true;
                for (auto& o : s_s.orig) {
                    if (SElem* e = findElem(o.id)) {
                        const auto keepT = e->tTex;
                        const auto keepK = e->tKey;
                        *e               = o;
                        e->tTex          = keepT;
                        e->tKey          = keepK;
                        translateElem(*e, d);
                    }
                }
                damage();
                break;
            }
            case WG_SCALE: scaleSelection(pos); break;
            case WG_RUBBER:
                s_s.rubB = toCanvas(pos);
                damage();
                break;
            default:
                if (s_s.tool == T_LASER || s_s.tool == T_PEN || s_s.tool == T_HIGHLIGHTER || s_s.tool == T_ERASER)
                    damage(); // brush preview follows the pointer
                if (s_s.tool == T_SELECT && onMon && !overBar(pos)) {
                    const int hh = handleAt(pos);
                    if (hh >= 0)
                        setCursorShape(hh == 0 || hh == 3 ? "nwse-resize" : "nesw-resize");
                    else if (hitElem(toCanvas(pos)))
                        setCursorShape("move");
                    else
                        setCursorShape("default");
                    return onMon;
                }
                break;
        }
        if (s_s.g == WG_NONE)
            updateCursor();
        // windows don't get pointer motion while the whiteboard is up
        return onMon && !(pointerOverLayer(pos) && !overBar(pos));
    }

    bool wbAxis(const IPointer::SAxisEvent& e) {
        if (!s_s.active || !s_s.c)
            return false;
        const auto m = monitor();
        if (!m || !m->logicalBox().containsPoint(g->cursor) || pointerOverLayer(g->cursor))
            return false;
        const bool finger = e.source == WL_POINTER_AXIS_SOURCE_FINGER || e.source == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
        const bool ctrl   = mods() & MOD_CTRL;
        if (finger && !ctrl) {
            const Vector2D d = e.axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? Vector2D{0.0, e.delta} : Vector2D{e.delta, 0.0};
            canvasPanBy(s_s.c, -d * 1.6);
            return true;
        }
        if (e.axis != WL_POINTER_AXIS_VERTICAL_SCROLL)
            return true;
        double factor;
        if (finger)
            factor = std::exp(-e.delta * 0.012);
        else {
            const double notches = e.deltaDiscrete != 0 ? e.deltaDiscrete / 120.0 : e.delta / 15.0;
            factor               = std::pow(1.18, -notches);
        }
        canvasZoomAt(s_s.c, g->cursor, factor, !finger);
        return true;
    }

    // ------------------------------------------------------------------ keyboard
    static void utf8Pop(std::string& s) {
        while (!s.empty()) {
            const unsigned char ch = s.back();
            s.pop_back();
            if ((ch & 0xC0) != 0x80)
                break;
        }
    }

    bool wbKey(uint32_t keycode, bool pressed) {
        if (!s_s.active)
            return false;
        if (!pressed) {
            if (keycode == 57 /* space */ && s_s.space) {
                s_s.space = false;
                updateCursor();
            }
            if (s_s.eaten.contains(keycode)) {
                s_s.eaten.erase(keycode);
                return true;
            }
            return false;
        }
        const uint32_t M = mods();
        if (M & MOD_META)
            return false; // compositor shortcuts keep working
        const uint32_t sym  = keyToSym(keycode);
        const bool     ctrl = M & MOD_CTRL, shift = M & MOD_SHIFT;
        auto           eat  = [&]() {
            s_s.eaten.insert(keycode);
            damage();
            return true;
        };

        // typing into a text box or note
        if (s_s.editing) {
            SElem* e = findElem(s_s.editId);
            if (!e) {
                s_s.editing = false;
                return eat();
            }
            s_s.caretT = now();
            if (sym == XKB_KEY_Escape || (ctrl && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter))) {
                commitText();
                return eat();
            }
            if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
                // paste text into the box
                const uint64_t id = s_s.editId;
                const std::string f = runtimeDir() + "/wb-clip-text";
                runCmdAsync({"wl-paste", "--no-newline", "--type", "text/plain;charset=utf-8"}, [id, f](bool ok) {
                    if (!ok || !s_s.active)
                        return;
                    if (SElem* el = findElem(id)) {
                        std::ifstream in(f);
                        std::string   t((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        el->text += t.substr(0, 4000);
                        relayout(*el);
                        damage();
                    }
                }, f);
                return eat();
            }
            if (sym == XKB_KEY_BackSpace) {
                if (ctrl) {
                    while (!e->text.empty() && e->text.back() == ' ')
                        e->text.pop_back();
                    while (!e->text.empty() && e->text.back() != ' ' && e->text.back() != '\n')
                        utf8Pop(e->text);
                } else
                    utf8Pop(e->text);
            } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
                e->text += "\n";
            } else if (!ctrl && !(M & MOD_ALT)) {
                const std::string t = keyToUtf8(keycode);
                if (!t.empty())
                    e->text += t;
                else
                    return eat();
            } else
                return eat();
            relayout(*e);
            return eat();
        }

        if (sym == XKB_KEY_space && !ctrl) {
            s_s.space = true;
            updateCursor();
            return eat();
        }
        if (sym == XKB_KEY_Escape) {
            if (s_s.g == WG_DRAW || s_s.g == WG_SHAPE) {
                s_s.hasCur = false;
                s_s.g      = WG_NONE;
            } else if (!s_s.sel.empty())
                s_s.sel.clear();
            else
                closeSession();
            return eat();
        }
        if (ctrl) {
            switch (sym) {
                case XKB_KEY_z:
                case XKB_KEY_Z:
                    if (shift)
                        redo();
                    else
                        undo();
                    return eat();
                case XKB_KEY_y:
                case XKB_KEY_Y: redo(); return eat();
                case XKB_KEY_a:
                case XKB_KEY_A:
                    if (auto* B = board()) {
                        s_s.sel.clear();
                        for (auto& el : B->elems)
                            s_s.sel.push_back(el.id);
                        setTool(T_SELECT);
                    }
                    return eat();
                case XKB_KEY_d:
                case XKB_KEY_D: duplicateSelection(); return eat();
                case XKB_KEY_v:
                case XKB_KEY_V: pasteClipboard(toCanvas(g->cursor)); return eat();
                case XKB_KEY_l:
                case XKB_KEY_L:
                    if (auto* B = board()) {
                        B->onTop     = !B->onTop;
                        s_s.barDirty = true;
                        uiHint(B->onTop ? "Ink stays above windows" : "Ink goes under windows when you finish", 2.0);
                    }
                    return eat();
                case XKB_KEY_Delete:
                case XKB_KEY_BackSpace: clearBoard(); return eat();
                default: return eat(); // don't leak Ctrl-combos into the focused app
            }
        }
        if (sym == XKB_KEY_Delete || sym == XKB_KEY_BackSpace) {
            deleteSelection();
            return eat();
        }
        if (!s_s.sel.empty() && (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
            const double   st = (shift ? 10.0 : 1.0) / zoomNow();
            const Vector2D d  = sym == XKB_KEY_Left ? Vector2D{-st, 0.0} : sym == XKB_KEY_Right ? Vector2D{st, 0.0} : sym == XKB_KEY_Up ? Vector2D{0.0, -st} : Vector2D{0.0, st};
            applyToSelection([d](SElem& e) { translateElem(e, d); });
            return eat();
        }
        switch (sym) {
            case XKB_KEY_v:
            case XKB_KEY_V: setTool(T_SELECT); return eat();
            case XKB_KEY_p:
            case XKB_KEY_P:
            case XKB_KEY_b:
            case XKB_KEY_B: setTool(T_PEN); return eat();
            case XKB_KEY_h:
            case XKB_KEY_H: setTool(T_HIGHLIGHTER); return eat();
            case XKB_KEY_k:
            case XKB_KEY_K: setTool(T_LASER); return eat();
            case XKB_KEY_e:
            case XKB_KEY_E: setTool(T_ERASER); return eat();
            case XKB_KEY_l:
            case XKB_KEY_L: setTool(T_LINE); return eat();
            case XKB_KEY_a:
            case XKB_KEY_A: setTool(T_ARROW); return eat();
            case XKB_KEY_r:
            case XKB_KEY_R: setTool(T_RECT); return eat();
            case XKB_KEY_o:
            case XKB_KEY_O: setTool(T_ELLIPSE); return eat();
            case XKB_KEY_d:
            case XKB_KEY_D: setTool(T_DIAMOND); return eat();
            case XKB_KEY_t:
            case XKB_KEY_T: setTool(T_TEXT); return eat();
            case XKB_KEY_n:
            case XKB_KEY_N: setTool(T_NOTE); return eat();
            case XKB_KEY_i:
            case XKB_KEY_I: setTool(T_IMAGE); return eat();
            case XKB_KEY_f:
            case XKB_KEY_F:
                s_s.fill     = !s_s.fill;
                s_s.barDirty = true;
                applyToSelection([](SElem& e) { e.fill = s_s.fill; });
                return eat();
            case XKB_KEY_bracketleft: setSize(s_s.size - 1); return eat();
            case XKB_KEY_bracketright: setSize(s_s.size + 1); return eat();
            default: break;
        }
        if (sym >= XKB_KEY_1 && sym <= XKB_KEY_8) {
            setColor(sym - XKB_KEY_1);
            return eat();
        }
        // everything else is swallowed while the board is up, so typing never lands in a window
        return eat();
    }

    // ------------------------------------------------------------------ stepping
    bool wbAnimating() {
        if (!s_s.active) {
            return false;
        }
        const double T = now();
        if (T - s_s.t0 < 0.4 || s_s.g != WG_NONE || s_s.editing || !s_s.trail.empty())
            return true;
        if (s_s.hover >= 0 && T - s_s.hoverT < 0.6)
            return true;
        if (auto* B = board())
            for (auto& e : B->elems)
                if ((e.morphT0 > 0 && T - e.morphT0 < 0.2) || (e.bornT > 0 && T - e.bornT < 0.3))
                    return true;
        return false;
    }

    void wbStep(double dt) {
        (void)dt;
        if (!s_s.active)
            return;
        // the canvas went away (toggled off, workspace switched, monitor gone)
        auto m = monitor();
        if (!m || !s_s.c || !g || std::none_of(g->canvases.begin(), g->canvases.end(), [](auto& c) { return c.get() == s_s.c; }) || !s_s.c->active || s_s.c->transition < 0 ||
            activeCanvasOn(m) != s_s.c) {
            closeSession(true);
            return;
        }
        const double T = now();
        placeBar();
        // hold-to-snap
        if (s_s.g == WG_DRAW && s_s.hasCur && !s_s.snapped && s_s.cur.alpha >= 1 && T - s_s.holdT0 > 0.5 && s_s.cur.pts.size() > 8) {
            SElem out;
            if (recognize(s_s.cur, out, s_s.zAtStart)) {
                s_s.snapped  = true;
                s_s.snapT    = T;
                s_s.snapElem = out;
                audioPlayClick(1.7);
                addRipple(m, g->cursor - m->m_position, theme.accent, 46, 0.35);
            } else
                s_s.holdT0 = T + 1e6; // don't keep trying until the pointer moves
        }
        // settle morphs
        if (auto* B = board())
            for (auto& e : B->elems)
                if (e.morphT0 > 0 && T - e.morphT0 > 0.2) {
                    e.morphT0 = -1;
                    e.from.clear();
                }
        // fade trails
        const double life = (s_s.tool == T_LASER || s_s.g == WG_LASER) ? 0.9 : 0.25;
        std::erase_if(s_s.trail, [T, life](const auto& p) { return T - p.second > life; });
        if (wbAnimating())
            damage();
    }
}

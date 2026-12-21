// On-screen UI: the region-selection HUD, its action tooltip (Send to Claude, Tile, Close,
// Copy), the Claude prompt box, and transient hints. Panels are painted with Cairo at the
// monitor's scale and composited over frosted glass.
#include "globals.hpp"

#include <thread>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <xkbcommon/xkbcommon-keysyms.h>

extern char** environ;
using namespace Render;

namespace hc {

    // ------------------------------------------------------------------ cairo helpers (shared with the whiteboard)
    void cairoRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
        r = std::min({r, w / 2, h / 2});
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
        cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
        cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
        cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
        cairo_close_path(cr);
    }

    static void src(cairo_t* cr, const CHyprColor& c, double a = -1) {
        cairo_set_source_rgba(cr, c.r, c.g, c.b, a < 0 ? c.a : a);
    }

    // glass panel body: translucent fill (blur is composited underneath), hairline border, top sheen
    void cairoGlassPanel(cairo_t* cr, double w, double h, double r, const CHyprColor& accent) {
        cairoRoundedRect(cr, 0.5, 0.5, w - 1, h - 1, r);
        cairo_pattern_t* fill = cairo_pattern_create_linear(0, 0, 0, h);
        cairo_pattern_add_color_stop_rgba(fill, 0, theme.bgLighter.r, theme.bgLighter.g, theme.bgLighter.b, 0.62);
        cairo_pattern_add_color_stop_rgba(fill, 1, theme.bgDarker.r, theme.bgDarker.g, theme.bgDarker.b, 0.74);
        cairo_set_source(cr, fill);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(fill);
        cairo_pattern_t* edge = cairo_pattern_create_linear(0, 0, w, h);
        cairo_pattern_add_color_stop_rgba(edge, 0, accent.r, accent.g, accent.b, 0.55);
        cairo_pattern_add_color_stop_rgba(edge, 0.5, theme.fg.r, theme.fg.g, theme.fg.b, 0.10);
        cairo_pattern_add_color_stop_rgba(edge, 1, accent.r, accent.g, accent.b, 0.30);
        cairo_set_source(cr, edge);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        // inner sheen
        cairoRoundedRect(cr, 1.5, 1.5, w - 3, h * 0.5, std::max(0.0, r - 1));
        cairo_pattern_t* sheen = cairo_pattern_create_linear(0, 0, 0, h * 0.5);
        cairo_pattern_add_color_stop_rgba(sheen, 0, 1, 1, 1, 0.06);
        cairo_pattern_add_color_stop_rgba(sheen, 1, 1, 1, 1, 0.0);
        cairo_set_source(cr, sheen);
        cairo_fill(cr);
        cairo_pattern_destroy(sheen);
    }

    // simple line icons, drawn centred at (cx, cy) inside a box of `s`
    void cairoIcon(cairo_t* cr, const std::string& name, double cx, double cy, double s, const CHyprColor& c) {
        cairo_save(cr);
        src(cr, c);
        cairo_set_line_width(cr, std::max(1.2, s * 0.085));
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        const double h = s / 2;
        if (name == "spark") {
            // four-point sparkle + a small one
            auto star = [&](double x, double y, double r) {
                cairo_move_to(cr, x, y - r);
                cairo_curve_to(cr, x + r * 0.12, y - r * 0.12, x + r * 0.12, y - r * 0.12, x + r, y);
                cairo_curve_to(cr, x + r * 0.12, y + r * 0.12, x + r * 0.12, y + r * 0.12, x, y + r);
                cairo_curve_to(cr, x - r * 0.12, y + r * 0.12, x - r * 0.12, y + r * 0.12, x - r, y);
                cairo_curve_to(cr, x - r * 0.12, y - r * 0.12, x - r * 0.12, y - r * 0.12, x, y - r);
                cairo_close_path(cr);
                cairo_fill(cr);
            };
            star(cx - h * 0.15, cy + h * 0.1, h * 0.8);
            star(cx + h * 0.62, cy - h * 0.58, h * 0.32);
        } else if (name == "tile") {
            const double g = s * 0.1, q = (s * 0.8 - g) / 2, x0 = cx - s * 0.4, y0 = cy - s * 0.4;
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) {
                    cairoRoundedRect(cr, x0 + i * (q + g), y0 + j * (q + g), q, q, q * 0.22);
                    cairo_stroke(cr);
                }
        } else if (name == "arrow") {
            // a dart flying up-right with fins
            cairo_move_to(cr, cx - h * 0.75, cy + h * 0.75);
            cairo_line_to(cr, cx + h * 0.7, cy - h * 0.7);
            cairo_stroke(cr);
            cairo_move_to(cr, cx + h * 0.85, cy - h * 0.85);
            cairo_line_to(cr, cx + h * 0.25, cy - h * 0.62);
            cairo_line_to(cr, cx + h * 0.62, cy - h * 0.25);
            cairo_close_path(cr);
            cairo_fill(cr);
            cairo_move_to(cr, cx - h * 0.75, cy + h * 0.75);
            cairo_line_to(cr, cx - h * 0.85, cy + h * 0.30);
            cairo_move_to(cr, cx - h * 0.75, cy + h * 0.75);
            cairo_line_to(cr, cx - h * 0.30, cy + h * 0.85);
            cairo_stroke(cr);
        } else if (name == "copy") {
            cairoRoundedRect(cr, cx - h * 0.75, cy - h * 0.45, h * 1.1, h * 1.2, h * 0.2);
            cairo_stroke(cr);
            cairo_move_to(cr, cx - h * 0.35, cy - h * 0.75);
            cairo_line_to(cr, cx + h * 0.55, cy - h * 0.75);
            cairo_arc(cr, cx + h * 0.55, cy - h * 0.55, h * 0.2, -M_PI / 2, 0);
            cairo_line_to(cr, cx + h * 0.75, cy + h * 0.35);
            cairo_stroke(cr);
        } else if (name == "send") {
            cairo_move_to(cr, cx - h * 0.8, cy - h * 0.7);
            cairo_line_to(cr, cx + h * 0.85, cy);
            cairo_line_to(cr, cx - h * 0.8, cy + h * 0.7);
            cairo_line_to(cr, cx - h * 0.45, cy);
            cairo_close_path(cr);
            cairo_stroke(cr);
        } else if (name == "camera") {
            cairoRoundedRect(cr, cx - h * 0.85, cy - h * 0.5, h * 1.7, h * 1.2, h * 0.2);
            cairo_stroke(cr);
            cairo_arc(cr, cx, cy + h * 0.1, h * 0.35, 0, 2 * M_PI);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    static PangoLayout* makeLayout(cairo_t* cr, const std::string& text, const std::string& font, double px, bool bold) {
        PangoLayout*          lay = pango_cairo_create_layout(cr);
        PangoFontDescription* fd  = pango_font_description_from_string(font.c_str());
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        if (bold)
            pango_font_description_set_weight(fd, PANGO_WEIGHT_SEMIBOLD);
        pango_layout_set_font_description(lay, fd);
        pango_font_description_free(fd);
        pango_layout_set_text(lay, text.c_str(), -1);
        return lay;
    }

    Vector2D cairoTextSize(const std::string& text, const std::string& font, double px, bool bold) {
        cairo_surface_t* s   = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t*         cr  = cairo_create(s);
        PangoLayout*     lay = makeLayout(cr, text, font, px, bold);
        int              w = 0, h = 0;
        pango_layout_get_pixel_size(lay, &w, &h);
        g_object_unref(lay);
        cairo_destroy(cr);
        cairo_surface_destroy(s);
        return {(double)w, (double)h};
    }

    void cairoText(cairo_t* cr, const std::string& text, const std::string& font, double px, double x, double y, const CHyprColor& c, bool bold) {
        PangoLayout* lay = makeLayout(cr, text, font, px, bold);
        src(cr, c);
        cairo_move_to(cr, x, y);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
    }

    // ------------------------------------------------------------------ panels
    enum eTipMode : uint8_t {
        TIP_NONE,
        TIP_ACTIONS,
        TIP_BUSY,
        TIP_PROMPT,
    };

    struct STip {
        eTipMode               mode = TIP_NONE;
        PHLMONITORREF          mon;
        CBox                   sel;      // selection, global logical
        std::vector<PHLWINDOWREF> wins;
        CBox                   box;      // panel, monitor-local logical
        std::vector<SButton>   buttons;  // boxes relative to the panel
        int                    hover = -1;
        double                 t0 = 0, hideT = -1;
        bool                   dirty = true;
        SP<ITexture>           tex;
        double                 texScale = 1;
        // prompt
        std::string            text;
        std::string            shotPath;
        SP<ITexture>           thumb;
        Vector2D               thumbSize;
        cairo_surface_t*       thumbSurf = nullptr;
        double                 caretT = 0;
        CBox                   caretBox; // relative to the panel
        double                 flashT = -1; // shutter flash after the capture
    };
    static STip s_tip;

    struct SHint {
        std::string  text;
        double       t0 = 0, dur = 2, hideT = -1;
        bool         danger = false;
        SP<ITexture> tex;
        Vector2D     size;
        double       texScale = 1;
        bool         dirty = true;
    };
    static SHint s_hint;

    static const char* FONT = "Adwaita Sans, sans-serif";

    static void damageTip() {
        if (auto m = s_tip.mon.lock()) {
            g_pHyprRenderer->damageMonitor(m);
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    void uiHint(const std::string& text, double seconds, bool danger) {
        s_hint.text   = text;
        s_hint.t0     = now();
        s_hint.dur    = seconds;
        s_hint.danger = danger;
        s_hint.hideT  = -1;
        s_hint.dirty  = true;
        for (auto& m : State::monitorState()->monitors()) {
            g_pHyprRenderer->damageMonitor(m);
            m->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
        }
    }

    static void layoutActions() {
        s_tip.buttons.clear();
        struct SDef {
            const char* id;
            const char* label;
            const char* icon;
            const char* key;
            bool        danger;
        };
        const SDef defs[] = {
            {"claude", "Send to Claude", "spark", "↵", false},
            {"tile", "Tile", "tile", "T", false},
            {"close", "Close", "arrow", "X", true},
            {"copy", "Copy", "copy", "C", false},
        };
        double x = 8;
        for (auto& d : defs) {
            const Vector2D ts = cairoTextSize(d.label, FONT, 13, true);
            const double   w  = 12 + 18 + 8 + ts.x + 10 + 18 + 10;
            SButton        b;
            b.id     = d.id;
            b.label  = d.label;
            b.icon   = d.icon;
            b.danger = d.danger;
            b.box    = CBox{x, 8, w, 38};
            b.hover  = 0;
            // keycap text stored in icon suffix
            b.label += std::string("\x1f") + d.key;
            s_tip.buttons.push_back(b);
            x += w + 4;
        }
        const double W = x + 4, H = 54;
        s_tip.box.w    = W;
        s_tip.box.h    = H;
    }

    static void layoutPrompt() {
        s_tip.buttons.clear();
        const double W = 580, H = 108;
        SButton      send;
        send.id    = "send";
        send.label = "Send";
        send.icon  = "send";
        send.box   = CBox{W - 16 - 86, 44, 86, 34};
        s_tip.buttons.push_back(send);
        s_tip.box.w = W;
        s_tip.box.h = H;
    }

    static void placeTip(PHLMONITOR m) {
        // below the selection, or above, or inside at the bottom
        const CBox   sl  = s_tip.sel.copy().translate(-m->m_position);
        const CBox   wa  = m->logicalBoxMinusReserved().translate(-m->m_position);
        double       x   = sl.middle().x - s_tip.box.w / 2;
        double       y   = sl.y + sl.h + 14;
        if (y + s_tip.box.h > wa.y + wa.h - 8)
            y = sl.y - s_tip.box.h - 14;
        if (y < wa.y + 8)
            y = sl.y + sl.h - s_tip.box.h - 14;
        x           = std::clamp(x, wa.x + 8, wa.x + wa.w - s_tip.box.w - 8);
        y           = std::clamp(y, wa.y + 8, wa.y + wa.h - s_tip.box.h - 8);
        s_tip.box.x = std::round(x);
        s_tip.box.y = std::round(y);
    }

    void uiShowSelectionTooltip(PHLMONITOR m, const CBox& rect, const std::vector<PHLWINDOW>& wins) {
        if (!m)
            return;
        uiHint("", 0);
        s_tip       = {};
        s_tip.mode  = TIP_ACTIONS;
        s_tip.mon   = m;
        s_tip.sel   = rect;
        s_tip.t0    = now();
        for (auto& w : wins)
            s_tip.wins.push_back(w);
        layoutActions();
        placeTip(m);
        s_tip.dirty = true;
        damageTip();
    }

    static void freeThumb() {
        if (s_tip.thumbSurf) {
            cairo_surface_destroy(s_tip.thumbSurf);
            s_tip.thumbSurf = nullptr;
        }
        s_tip.thumb.reset();
    }

    void uiHideTooltip() {
        if (s_tip.mode == TIP_NONE)
            return;
        damageTip();
        freeThumb();
        s_tip = {};
    }

    bool uiActive() {
        return s_tip.mode != TIP_NONE;
    }

    // ------------------------------------------------------------------ actions
    static std::string findInPath(const std::string& name) {
        if (name.empty())
            return "";
        if (name.find('/') != std::string::npos)
            return access(name.c_str(), X_OK) == 0 ? name : "";
        std::vector<std::string> dirs;
        if (const char* p = getenv("PATH")) {
            std::string s = p;
            size_t      a = 0;
            while (a <= s.size()) {
                size_t b = s.find(':', a);
                if (b == std::string::npos)
                    b = s.size();
                if (b > a)
                    dirs.push_back(s.substr(a, b - a));
                a = b + 1;
            }
        }
        const std::string H = homeDir();
        for (auto d : {H + "/.local/bin", H + "/.claude/local", H + "/.npm-global/bin", std::string("/usr/local/bin"),
                       std::string("/usr/bin")})
            dirs.push_back(d);
        for (auto& d : dirs) {
            const std::string f = d + "/" + name;
            if (access(f.c_str(), X_OK) == 0)
                return f;
        }
        return "";
    }

    void sendToClaude(const std::string& imagePath, const std::string& prompt, const CBox& canvasNear, SCanvas* c) {
        const std::string claude = findInPath(cfg.claudeCmd.empty() ? "claude" : cfg.claudeCmd);
        if (claude.empty()) {
            uiHint("Couldn't find the claude command (set plugin:canvas:claude_command)", 4, true);
            return;
        }
        const std::string dir  = std::filesystem::path(imagePath).parent_path().string();
        std::string       text = prompt;
        if (text.empty())
            text = "Take a look at this screenshot I selected on my screen and tell me what you see: " + imagePath;
        else
            text += "\n\n(Screenshot of the region I selected: " + imagePath + ")";
        const std::string stamp      = std::to_string((long long)(now() * 1000));
        const std::string promptFile = runtimeDir() + "/claude-prompt-" + stamp + ".txt";
        const std::string script     = runtimeDir() + "/claude-launch-" + stamp + ".sh";
        {
            std::ofstream f(promptFile);
            f << text;
        }
        {
            std::ofstream f(script);
            f << "#!/bin/bash\n"
              << "cd \"$HOME\"\n"
              << "PROMPT=\"$(cat " << shellQuote(promptFile) << ")\"\n"
              << "rm -f " << shellQuote(promptFile) << "\n"
              // --add-dir takes several folders, so "--" must end it or the prompt is read as one
              << "exec " << shellQuote(claude) << " --add-dir " << shellQuote(dir) << " -- \"$PROMPT\"\n";
        }
        std::filesystem::permissions(script, std::filesystem::perms::owner_all);
        if (c) {
            g_pendingPlacement   = canvasNear;
            g_pendingPlacementWs = c->ws;
            g_pendingPlacementT  = now();
        }
        const std::string term = findInPath("xdg-terminal-exec").empty() ? "kitty" : "xdg-terminal-exec";
        spawn(term + " --title=Claude bash " + shellQuote(script));
        uiHint("Opening Claude Code with your screenshot…", 2.5);
        audioPlayClick(1.6);
    }

    // run grim (and friends) off the main thread, then come back with the result
    void runCmdAsync(std::vector<std::string> args, std::function<void(bool)> done, const std::string& stdoutFile) {
        startWorker([args = std::move(args), done = std::move(done), stdoutFile]() mutable {
            std::vector<char*> argv;
            for (auto& a : args)
                argv.push_back(a.data());
            argv.push_back(nullptr);
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            if (!stdoutFile.empty())
                posix_spawn_file_actions_addopen(&fa, 1, stdoutFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
            pid_t pid = 0;
            bool  ok  = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) == 0;
            posix_spawn_file_actions_destroy(&fa);
            if (ok) {
                int st = 0;
                if (waitpid(pid, &st, 0) == pid)
                    ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
                // with SIGCHLD ignored waitpid fails: judge by the output instead
            }
            runOnMain([done = std::move(done), ok]() { done(ok); });
        });
    }

    static std::string geomArg(const CBox& b) {
        return std::format("{},{} {}x{}", (int)std::round(b.x), (int)std::round(b.y), (int)std::max(1.0, std::round(b.w)), (int)std::max(1.0, std::round(b.h)));
    }

    static wl_event_source*      s_captureTimer = nullptr;
    static std::function<void()> s_captureFn;

    // keep: the picture is for Claude and must outlive this session (otherwise a temp file)
    static void captureSelection(std::function<void(const std::string&)> done, bool keep = true) {
        const CBox sel = s_tip.sel;
        // hide the HUD first so it isn't in the picture
        g_sel.hidden = true;
        damageTip();
        const std::string dir = keep ? homeDir() + "/Pictures/canvas" : runtimeDir();
        std::filesystem::create_directories(dir);
        const auto        t    = std::time(nullptr);
        char              name[64];
        std::strftime(name, sizeof(name), "selection-%Y%m%d-%H%M%S.png", std::localtime(&t));
        const std::string path = dir + "/" + name;
        // give the compositor a couple of frames to repaint without the HUD
        s_captureFn = [sel, path, done]() {
            runCmdAsync({"grim", "-g", geomArg(sel), path}, [path, done](bool ok) {
                g_sel.hidden = false;
                std::error_code ec;
                const bool      exists = std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 0;
                done(exists ? path : "");
            });
        };
        if (!s_captureTimer)
            s_captureTimer = wl_event_loop_add_timer(
                g_pCompositor->m_wlEventLoop,
                [](void*) -> int {
                    auto fn = std::move(s_captureFn);
                    s_captureFn = nullptr;
                    if (fn)
                        fn();
                    return 0;
                },
                nullptr);
        wl_event_source_timer_update(s_captureTimer, 90);
    }

    static void finishSelection() {
        uiHideTooltip();
        selectCancel();
    }

    static void doAction(const std::string& id) {
        const auto m = s_tip.mon.lock();
        auto       c = activeCanvasOn(m);
        std::vector<PHLWINDOW> wins;
        for (auto& w : s_tip.wins) {
            if (auto l = w.lock())
                wins.push_back(l);
        }
        if (id == "claude") {
            s_tip.mode  = TIP_BUSY;
            s_tip.dirty = true;
            captureSelection([](const std::string& path) {
                if (path.empty()) {
                    uiHint("Screenshot failed (is grim installed?)", 3, true);
                    finishSelection();
                    return;
                }
                if (s_tip.mode != TIP_BUSY)
                    return;
                s_tip.shotPath = path;
                s_tip.mode     = TIP_PROMPT;
                s_tip.flashT   = now();
                s_tip.caretT   = now();
                // thumbnail
                freeThumb();
                s_tip.thumbSurf = cairo_image_surface_create_from_png(path.c_str());
                if (cairo_surface_status(s_tip.thumbSurf) != CAIRO_STATUS_SUCCESS) {
                    cairo_surface_destroy(s_tip.thumbSurf);
                    s_tip.thumbSurf = nullptr;
                }
                layoutPrompt();
                if (auto m = s_tip.mon.lock())
                    placeTip(m);
                s_tip.dirty = true;
                damageTip();
                audioPlayClick(1.8);
            });
            damageTip();
            return;
        }
        if (id == "send") {
            CBox near;
            if (c) {
                const Vector2D a = screenToCanvas(c, s_tip.sel.pos());
                const Vector2D b = screenToCanvas(c, s_tip.sel.pos() + s_tip.sel.size());
                near             = CBox{b.x + cfg.snapGap, a.y, 980, 680};
            }
            sendToClaude(s_tip.shotPath, s_tip.text, near, c);
            finishSelection();
            return;
        }
        if (id == "tile") {
            if (!c) {
                uiHint("Tiling a selection works on the canvas (Super+E)", 2.5);
                finishSelection();
                return;
            }
            if (wins.empty()) {
                uiHint("No windows in the selection", 1.8);
                return;
            }
            const Vector2D a = screenToCanvas(c, s_tip.sel.pos());
            const Vector2D b = screenToCanvas(c, s_tip.sel.pos() + s_tip.sel.size());
            canvasTileWindows(c, wins, CBox{a, b - a});
            finishSelection();
            return;
        }
        if (id == "close") {
            if (wins.empty()) {
                uiHint("No windows in the selection", 1.8);
                return;
            }
            const Vector2D from = g->cursor;
            finishSelection();
            terminateLaunch(c, wins, from);
            return;
        }
        if (id == "copy") {
            s_tip.mode  = TIP_BUSY;
            s_tip.dirty = true;
            captureSelection([](const std::string& path) {
                if (path.empty()) {
                    uiHint("Screenshot failed", 2.5, true);
                    finishSelection();
                    return;
                }
                spawn("wl-copy --type image/png < " + shellQuote(path));
                uiHint("Copied the selection to the clipboard", 2.0);
                finishSelection();
            }, false);
            return;
        }
    }

    // ------------------------------------------------------------------ input
    static int buttonAt(const Vector2D& global) {
        const auto m = s_tip.mon.lock();
        if (!m || s_tip.mode == TIP_NONE || s_tip.mode == TIP_BUSY)
            return -1;
        const Vector2D l = global - m->m_position - s_tip.box.pos();
        for (size_t i = 0; i < s_tip.buttons.size(); ++i) {
            if (s_tip.buttons[i].box.containsPoint(l))
                return i;
        }
        return -1;
    }

    static bool insideTip(const Vector2D& global) {
        const auto m = s_tip.mon.lock();
        if (!m || s_tip.mode == TIP_NONE)
            return false;
        return s_tip.box.copy().translate(m->m_position).containsPoint(global);
    }

    bool uiMouseMove(const Vector2D& p) {
        if (s_tip.mode == TIP_NONE)
            return false;
        const int h = buttonAt(p);
        if (h != s_tip.hover) {
            s_tip.hover = h;
            s_tip.dirty = true;
            damageTip();
        }
        if (insideTip(p)) {
            setCursorShape(h >= 0 ? "pointer" : "default");
            return true;
        }
        return false;
    }

    bool uiMouseButton(uint32_t button, bool pressed) {
        if (s_tip.mode == TIP_NONE)
            return false;
        if (!insideTip(g->cursor))
            return false;
        if (pressed && button == 272) {
            const int b = buttonAt(g->cursor);
            if (b >= 0) {
                audioPlayClick(1.25);
                doAction(s_tip.buttons[b].id);
            }
        }
        return true;
    }

    static void utf8PopBack(std::string& s) {
        while (!s.empty()) {
            const unsigned char ch = s.back();
            s.pop_back();
            if ((ch & 0xC0) != 0x80)
                break;
        }
    }

    bool uiKey(uint32_t keycode, bool pressed) {
        if (s_tip.mode == TIP_NONE)
            return false;
        if (mods() & MOD_META)
            return false;
        const uint32_t sym = keyToSym(keycode);
        if (s_tip.mode == TIP_PROMPT) {
            if (!pressed)
                return true;
            if (sym == XKB_KEY_Escape) {
                finishSelection();
            } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
                doAction("send");
            } else if (sym == XKB_KEY_BackSpace) {
                if (mods() & MOD_CTRL) {
                    while (!s_tip.text.empty() && s_tip.text.back() == ' ')
                        s_tip.text.pop_back();
                    while (!s_tip.text.empty() && s_tip.text.back() != ' ')
                        utf8PopBack(s_tip.text);
                } else
                    utf8PopBack(s_tip.text);
            } else if ((mods() & MOD_CTRL) && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
                s_tip.text.clear();
            } else if (!(mods() & (MOD_CTRL | MOD_ALT))) {
                const std::string t = keyToUtf8(keycode);
                if (!t.empty() && s_tip.text.size() < 2000)
                    s_tip.text += t;
            }
            s_tip.caretT = now();
            s_tip.dirty  = true;
            damageTip();
            return true;
        }
        if (s_tip.mode == TIP_ACTIONS) {
            if (!pressed)
                return sym == XKB_KEY_Escape || sym == XKB_KEY_Return || sym == XKB_KEY_t || sym == XKB_KEY_x || sym == XKB_KEY_c || sym == XKB_KEY_Delete;
            if (sym == XKB_KEY_Escape) {
                finishSelection();
                return true;
            }
            const char* id = nullptr;
            if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)
                id = "claude";
            else if (sym == XKB_KEY_t || sym == XKB_KEY_T)
                id = "tile";
            else if (sym == XKB_KEY_x || sym == XKB_KEY_X || sym == XKB_KEY_Delete)
                id = "close";
            else if (sym == XKB_KEY_c || sym == XKB_KEY_C)
                id = "copy";
            if (id) {
                audioPlayClick(1.25);
                doAction(id);
                return true;
            }
            return false;
        }
        return s_tip.mode == TIP_BUSY;
    }

    // ------------------------------------------------------------------ painting
    static void paintTip(double scale) {
        const double W = s_tip.box.w, H = s_tip.box.h;
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::ceil(W * scale), std::ceil(H * scale));
        cairo_t*         cr   = cairo_create(surf);
        cairo_scale(cr, scale, scale);
        cairoGlassPanel(cr, W, H, 14, theme.accent);

        if (s_tip.mode == TIP_ACTIONS || s_tip.mode == TIP_BUSY) {
            for (size_t i = 0; i < s_tip.buttons.size(); ++i) {
                auto&       b      = s_tip.buttons[i];
                const bool  hov    = (int)i == s_tip.hover && s_tip.mode == TIP_ACTIONS;
                const auto  accent = b.danger ? CHyprColor{0.98, 0.33, 0.36, 1} : theme.accent;
                if (hov) {
                    cairoRoundedRect(cr, b.box.x, b.box.y, b.box.w, b.box.h, 10);
                    src(cr, accent, 0.16);
                    cairo_fill_preserve(cr);
                    src(cr, accent, 0.55);
                    cairo_set_line_width(cr, 1);
                    cairo_stroke(cr);
                }
                const size_t sep   = b.label.find('\x1f');
                std::string  label = b.label.substr(0, sep);
                std::string  key   = sep == std::string::npos ? "" : b.label.substr(sep + 1);
                const auto   fg    = s_tip.mode == TIP_BUSY ? withA(theme.fg, 0.4) : (hov ? theme.fgBright : theme.fg);
                cairoIcon(cr, b.icon, b.box.x + 12 + 9, b.box.y + b.box.h / 2, 17, hov ? accent : mixc(fg, accent, 0.45));
                const Vector2D ts = cairoTextSize(label, FONT, 13, true);
                cairoText(cr, label, FONT, 13, b.box.x + 12 + 18 + 8, b.box.y + (b.box.h - ts.y) / 2, fg, true);
                if (!key.empty()) {
                    const double kx = b.box.x + b.box.w - 10 - 18, ky = b.box.y + b.box.h / 2 - 9;
                    cairoRoundedRect(cr, kx, ky, 18, 18, 5);
                    src(cr, theme.fg, hov ? 0.22 : 0.10);
                    cairo_fill(cr);
                    const Vector2D ks = cairoTextSize(key, "monospace", 10.5, true);
                    cairoText(cr, key, "monospace", 10.5, kx + (18 - ks.x) / 2, ky + (18 - ks.y) / 2, withA(fg, 0.85), true);
                }
            }
            if (s_tip.mode == TIP_BUSY) {
                const std::string t  = "Capturing…";
                const Vector2D    ts = cairoTextSize(t, FONT, 12, false);
                cairoText(cr, t, FONT, 12, W - ts.x - 14, H - ts.y - 2, withA(theme.fg, 0.6), false);
            }
        } else if (s_tip.mode == TIP_PROMPT) {
            double x0 = 16;
            // thumbnail of what will be sent
            if (s_tip.thumbSurf) {
                const double tw = cairo_image_surface_get_width(s_tip.thumbSurf), th = cairo_image_surface_get_height(s_tip.thumbSurf);
                const double bw = 76, bh = 76;
                const double k  = std::min(bw / tw, bh / th);
                const double dw = tw * k, dh = th * k;
                const double tx = x0 + (bw - dw) / 2, ty = 16 + (bh - dh) / 2;
                cairo_save(cr);
                cairoRoundedRect(cr, tx, ty, dw, dh, 6);
                cairo_clip(cr);
                cairo_translate(cr, tx, ty);
                cairo_scale(cr, k, k);
                cairo_set_source_surface(cr, s_tip.thumbSurf, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
                cairo_paint(cr);
                cairo_restore(cr);
                cairoRoundedRect(cr, tx, ty, dw, dh, 6);
                src(cr, theme.accent, 0.5);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
                x0 += bw + 14;
            }
            cairoIcon(cr, "spark", x0 + 8, 26, 15, theme.accent);
            cairoText(cr, "Ask Claude about this", FONT, 13, x0 + 22, 17, theme.fgBright, true);
            // input field (leaves room for the Send button on the same row)
            const double fx = x0, fy = 44, fw = W - 16 - 86 - 10 - x0, fh = 34;
            cairoRoundedRect(cr, fx, fy, fw, fh, 9);
            src(cr, theme.bgDarker, 0.65);
            cairo_fill_preserve(cr);
            src(cr, theme.accent, 0.45);
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
            cairo_save(cr);
            cairoRoundedRect(cr, fx + 1, fy + 1, fw - 2, fh - 2, 8);
            cairo_clip(cr);
            const bool        empty = s_tip.text.empty();
            const std::string shown = empty ? "What should Claude do with it? (optional)" : s_tip.text;
            const Vector2D    ts    = cairoTextSize(shown, FONT, 13, false);
            double            tx    = fx + 11;
            if (!empty && ts.x > fw - 26)
                tx = fx + fw - 15 - ts.x; // keep the end (and the caret) in view
            cairoText(cr, shown, FONT, 13, tx, fy + (fh - ts.y) / 2, empty ? withA(theme.fg, 0.38) : theme.fgBright, false);
            cairo_restore(cr);
            const double cx = empty ? fx + 11 : std::min(tx + ts.x + 1, fx + fw - 12);
            s_tip.caretBox = CBox{cx, fy + 8, 1.6, fh - 16};
            cairoText(cr, "Enter to send  ·  Esc to cancel  ·  Ctrl+Backspace deletes a word", FONT, 11, x0, fy + fh + 9, withA(theme.fg, 0.5), false);
            for (size_t i = 0; i < s_tip.buttons.size(); ++i) {
                auto&      b   = s_tip.buttons[i];
                const bool hov = (int)i == s_tip.hover;
                cairoRoundedRect(cr, b.box.x, b.box.y, b.box.w, b.box.h, 9);
                src(cr, theme.accent, hov ? 0.95 : 0.80);
                cairo_fill(cr);
                cairoIcon(cr, "send", b.box.x + 18, b.box.y + b.box.h / 2, 13, theme.bgDarker);
                const Vector2D ls = cairoTextSize(b.label, FONT, 13, true);
                cairoText(cr, b.label, FONT, 13, b.box.x + 32, b.box.y + (b.box.h - ls.y) / 2, theme.bgDarker, true);
            }
        }
        cairo_destroy(cr);
        s_tip.tex      = cairoToTexture(surf);
        s_tip.texScale = scale;
        cairo_surface_destroy(surf);
        s_tip.dirty = false;
    }

    static void paintHint(double scale) {
        const Vector2D ts = cairoTextSize(s_hint.text, FONT, 13, false);
        const double   W = ts.x + 40, H = 36;
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::ceil(W * scale), std::ceil(H * scale));
        cairo_t*         cr   = cairo_create(surf);
        cairo_scale(cr, scale, scale);
        const auto accent = s_hint.danger ? CHyprColor{0.98, 0.3, 0.32, 1} : theme.accent;
        cairoGlassPanel(cr, W, H, H / 2, accent);
        cairo_arc(cr, 18, H / 2, 3.2, 0, 2 * M_PI);
        src(cr, accent, 0.95);
        cairo_fill(cr);
        cairoText(cr, s_hint.text, FONT, 13, 28, (H - ts.y) / 2, theme.fgBright, false);
        cairo_destroy(cr);
        s_hint.tex      = cairoToTexture(surf);
        s_hint.size     = {W, H};
        s_hint.texScale = scale;
        cairo_surface_destroy(surf);
        s_hint.dirty = false;
    }

    static double tipAppear() {
        return easeOutBack(clamp01((now() - s_tip.t0) / 0.28), 1.6);
    }

    void uiGlassBoxes(PHLMONITOR m, std::vector<std::pair<CBox, double>>& out) {
        if (s_tip.mode != TIP_NONE && s_tip.mon.lock() == m && !g_sel.hidden) {
            const double a = clamp01((now() - s_tip.t0) / 0.18);
            if (a > 0.6)
                out.push_back({s_tip.box, 14});
        }
        if (!s_hint.text.empty() && s_hint.size.x > 0) {
            const double age = now() - s_hint.t0;
            if (age > 0.12 && age < s_hint.dur) {
                const auto   pm = State::monitorState()->query().vec(g->cursor).run();
                if (pm == m) {
                    const CBox wa = m->logicalBoxMinusReserved().translate(-m->m_position);
                    out.push_back({CBox{std::round(wa.middle().x - s_hint.size.x / 2), std::round(wa.y + wa.h - s_hint.size.y - 26 - wbBottomInset(m)), s_hint.size.x, s_hint.size.y}, s_hint.size.y / 2});
                }
            }
        }
        wbGlassBoxes(m, out);
    }

    static void drawSelectionHud(CRenderContext& ctx, PHLMONITOR m) {
        if (g_sel.state == 0 || g_sel.hidden)
            return;
        const double T = now();
        if (g_sel.state == 1) {
            // crosshair guides at the cursor
            const Vector2D c = g->cursor - m->m_position;
            if (!m->logicalBox().containsPoint(g->cursor))
                return;
            for (int axis = 0; axis < 2; ++axis) {
                SPrim p;
                p.mode      = PRIM_SEGMENT;
                p.a         = axis == 0 ? Vector2D{0.0, c.y} : Vector2D{c.x, 0.0};
                p.b         = axis == 0 ? Vector2D{m->m_size.x, c.y} : Vector2D{c.x, m->m_size.y};
                p.box       = axis == 0 ? CBox{0, c.y - 8, m->m_size.x, 16} : CBox{c.x - 8, 0, 16, m->m_size.y};
                p.thick     = 1;
                p.glow      = 3;
                p.intensity = 0.4;
                p.color     = withA(theme.accent, 0.35);
                p.additive  = true;
                drawPrim(ctx, p);
            }
            return;
        }
        const CBox R = selRect().translate(-m->m_position);
        if (R.w < 1 || R.h < 1)
            return;
        // dim everything outside the selection
        const CHyprColor dim{0.0, 0.0, 0.0, 0.5};
        auto rect = [&](const CBox& b) {
            if (b.w <= 0 || b.h <= 0)
                return;
            SPrim p;
            p.mode  = PRIM_RRECT_FILL;
            p.box   = b;
            p.color = dim;
            drawPrim(ctx, p);
        };
        rect(CBox{0, 0, m->m_size.x, R.y});
        rect(CBox{0, R.y + R.h, m->m_size.x, m->m_size.y - R.y - R.h});
        rect(CBox{0, R.y, R.x, R.h});
        rect(CBox{R.x + R.w, R.y, m->m_size.x - R.x - R.w, R.h});
        {
            SPrim in;
            in.mode  = PRIM_RRECT_FILL;
            in.box   = R;
            in.color = withA(theme.accent, 0.035);
            drawPrim(ctx, in);
        }
        // marching outline
        SPrim o;
        o.mode      = PRIM_DASHRECT;
        o.box       = R.copy().expand(10);
        o.glow      = 10;
        o.thick     = 1.5;
        o.round     = 4;
        o.dash      = 14;
        o.time      = T;
        o.intensity = 0.8;
        o.color     = withA(theme.fgBright, 0.95);
        o.color2    = withA(theme.accent, 0.55);
        drawPrim(ctx, o);
        // corner brackets
        const double L = std::min(22.0, std::min(R.w, R.h) / 3);
        for (int i = 0; i < 4; ++i) {
            const double   cx = i % 2 == 0 ? R.x : R.x + R.w, cy = i < 2 ? R.y : R.y + R.h;
            const double   sx = i % 2 == 0 ? 1 : -1, sy = i < 2 ? 1 : -1;
            for (int k = 0; k < 2; ++k) {
                SPrim p;
                p.mode      = PRIM_SEGMENT;
                p.a         = Vector2D{cx - sx * 1.5, cy - sy * 1.5};
                p.b         = k == 0 ? Vector2D{cx + sx * L, cy - sy * 1.5} : Vector2D{cx - sx * 1.5, cy + sy * L};
                p.box       = CBox{std::min(p.a.x, p.b.x) - 10, std::min(p.a.y, p.b.y) - 10, std::abs(p.a.x - p.b.x) + 20, std::abs(p.a.y - p.b.y) + 20};
                p.thick     = 3;
                p.glow      = 6;
                p.intensity = 0.7;
                p.color     = theme.fgBright;
                drawPrim(ctx, p);
            }
        }
        // size label
        static std::string lastLabel;
        static STextTex    labelTex;
        const std::string  label = std::format("{} × {}", (int)std::round(R.w), (int)std::round(R.h));
        if (label != lastLabel || !labelTex.tex) {
            labelTex  = textTexture(label, "monospace", 11, theme.fgBright, m->m_scale, 0, true);
            lastLabel = label;
        }
        if (labelTex.tex && g_sel.state == 2) {
            const CBox pill{R.x, std::max(4.0, R.y - labelTex.size.y - 12), labelTex.size.x + 14, labelTex.size.y + 6};
            SPrim      bg;
            bg.mode  = PRIM_RRECT_FILL;
            bg.box   = pill;
            bg.round = pill.h / 2;
            bg.color = withA(theme.bgDarker, 0.85);
            drawPrim(ctx, bg);
            drawTexSimple(ctx, labelTex.tex, CBox{pill.x + 7, pill.y + 3, labelTex.size.x, labelTex.size.y});
        }
        // shutter flash when the picture was taken
        if (s_tip.flashT > 0) {
            const double u = (T - s_tip.flashT) / 0.45;
            if (u < 1) {
                SPrim f;
                f.mode  = PRIM_RRECT_FILL;
                f.box   = R;
                f.color = CHyprColor(1, 1, 1, 0.55 * (1 - u) * (1 - u));
                drawPrim(ctx, f);
            }
        }
    }

    void uiDraw(CRenderContext& ctx, PHLMONITOR m) {
        drawSelectionHud(ctx, m);
        const double scale = m->m_scale;
        if (s_tip.mode != TIP_NONE && s_tip.mon.lock() == m && !g_sel.hidden) {
            if (s_tip.dirty || !s_tip.tex || s_tip.texScale != scale)
                paintTip(scale);
            const double k = tipAppear();
            const double a = clamp01((now() - s_tip.t0) / 0.18);
            {
                SPrim sh;
                sh.mode      = PRIM_SHADOW;
                sh.box       = s_tip.box.copy().expand(26).translate({0.0, 6.0});
                sh.glow      = 26;
                sh.round     = 14;
                sh.intensity = 0.55 * a;
                sh.color     = CHyprColor{0, 0, 0, 1};
                drawPrim(ctx, sh);
            }
            CBox         b = s_tip.box;
            const Vector2D ctr = b.middle();
            b.w *= 0.92 + 0.08 * k;
            b.h *= 0.92 + 0.08 * k;
            b.x = ctr.x - b.w / 2;
            b.y = ctr.y - b.h / 2 + (1 - k) * 8;
            drawTexSimple(ctx, s_tip.tex, b, a);
            if (s_tip.mode == TIP_PROMPT && k > 0.98) {
                // caret: solid while typing, then a soft blink
                const double t     = now() - s_tip.caretT;
                const double blink = t < 0.6 ? 1.0 : 0.5 + 0.5 * std::cos((t - 0.6) * M_PI * 1.9);
                SPrim        cp;
                cp.mode  = PRIM_RRECT_FILL;
                cp.box   = s_tip.caretBox.copy().translate(s_tip.box.pos());
                cp.color = withA(theme.accent, 0.95 * blink * a);
                drawPrim(ctx, cp);
            }
        }
        if (!s_hint.text.empty()) {
            const double age = now() - s_hint.t0;
            if (age > s_hint.dur + 0.3) {
                s_hint.text.clear();
                s_hint.tex.reset();
            } else {
                const auto pm = State::monitorState()->query().vec(g->cursor).run();
                if (pm == m) {
                    if (s_hint.dirty || !s_hint.tex || s_hint.texScale != scale)
                        paintHint(scale);
                    const double a  = clamp01(age / 0.15) * (1 - clamp01((age - s_hint.dur) / 0.3));
                    const CBox   wa = m->logicalBoxMinusReserved().translate(-m->m_position);
                    const double yo = (1 - easeOutCubic(clamp01(age / 0.3))) * 14;
                    drawTexSimple(ctx, s_hint.tex, CBox{std::round(wa.middle().x - s_hint.size.x / 2), std::round(wa.y + wa.h - s_hint.size.y - 26 - wbBottomInset(m) + yo), s_hint.size.x, s_hint.size.y},
                                  a);
                }
            }
        }
    }

    bool uiAnimating() {
        const double T = now();
        if (g_sel.state != 0)
            return true;
        if (s_tip.mode != TIP_NONE && (T - s_tip.t0 < 0.4 || s_tip.mode == TIP_PROMPT || s_tip.mode == TIP_BUSY))
            return true;
        if (!s_hint.text.empty())
            return true;
        return false;
    }

    void uiStep(double dt) {
        if (uiAnimating()) {
            for (auto& m : State::monitorState()->monitors()) {
                if (g_sel.state != 0 || s_tip.mon.lock() == m || !s_hint.text.empty())
                    g_pHyprRenderer->damageMonitor(m);
            }
        }
    }

    void uiDestroy() {
        if (s_captureTimer) {
            wl_event_source_remove(s_captureTimer);
            s_captureTimer = nullptr;
        }
        s_captureFn = nullptr;
        g_sel.hidden = false;
        freeThumb();
        s_tip  = {};
        s_hint = {};
    }
}

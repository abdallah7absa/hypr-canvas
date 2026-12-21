#include "globals.hpp"

#include <sys/eventfd.h>
#include <sys/stat.h>
#include <pwd.h>
#include <unistd.h>
#include <fstream>
#include <sstream>
#include <filesystem>

namespace hc {

    double now() {
        using namespace std::chrono;
        static const auto T0 = steady_clock::now();
        return duration<double>(steady_clock::now() - T0).count();
    }

    void log(const std::string& s) {
        static FILE* f = nullptr;
        if (!f) {
            const auto p = runtimeDir() + "/hypr-canvas.log";
            f            = fopen(p.c_str(), "a");
        }
        if (f) {
            fprintf(f, "[%9.3f] %s\n", now(), s.c_str());
            fflush(f);
        }
    }

    void notify(const std::string& s, const CHyprColor& c, float ms) {
        if (PHANDLE)
            HyprlandAPI::addNotification(PHANDLE, "[canvas] " + s, c, ms);
    }

    void spawn(const std::string& cmd) {
        log("spawn: " + cmd);
        Config::Supplementary::executor()->spawn(cmd);
    }

    std::string homeDir() {
        if (const char* h = getenv("HOME"); h && *h)
            return h;
        if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_dir)
            return pw->pw_dir;
        return "/tmp";
    }

    static std::string ensureDir(const std::string& p) {
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p;
    }

    std::string stateDir() {
        const char* x = getenv("XDG_STATE_HOME");
        return ensureDir((x && *x ? std::string(x) : homeDir() + "/.local/state") + "/hypr-canvas");
    }

    std::string runtimeDir() {
        const char* x = getenv("XDG_RUNTIME_DIR");
        if (x && *x)
            return ensureDir(std::string(x) + "/hypr-canvas");
        // No XDG_RUNTIME_DIR: prompt files and launch scripts are written here, so never use a
        // shared folder. Use a private per-user one, and only if we really own it.
        const std::string p = "/tmp/hypr-canvas-" + std::to_string(getuid());
        mkdir(p.c_str(), 0700);
        struct stat st;
        if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid()) {
            chmod(p.c_str(), 0700);
            return p;
        }
        return stateDir();
    }

    std::string shellQuote(const std::string& s) {
        std::string out = "'";
        for (char ch : s) {
            if (ch == '\'')
                out += "'\\''";
            else
                out += ch;
        }
        return out + "'";
    }

    double hash11(double x) {
        double v = std::sin(x * 127.1 + 311.7) * 43758.5453123;
        return v - std::floor(v);
    }

    double noise1(double x) {
        const double i = std::floor(x), f = x - i;
        const double u = f * f * (3 - 2 * f);
        return lerp(hash11(i), hash11(i + 1), u) * 2 - 1;
    }

    void SSpring::step(double dt, double omega, double zeta) {
        // sub-stepped semi-implicit euler, stable for the omegas we use
        int steps = std::max(1, (int)std::ceil(dt / (1.0 / 480.0)));
        double h  = dt / steps;
        for (int i = 0; i < steps; ++i) {
            const double a = -omega * omega * (x - goal) - 2.0 * zeta * omega * v;
            v += a * h;
            x += v * h;
        }
    }

    // ---------------------------------------------------------------- theme
    static bool parseHex(const std::string& s, CHyprColor& out) {
        auto p = s.find('#');
        if (p == std::string::npos)
            return false;
        std::string hex;
        for (size_t i = p + 1; i < s.size() && std::isxdigit((unsigned char)s[i]); ++i)
            hex += s[i];
        if (hex.size() != 6 && hex.size() != 8)
            return false;
        unsigned v = std::stoul(hex.substr(0, 6), nullptr, 16);
        out        = CHyprColor(((v >> 16) & 0xFF) / 255.0, ((v >> 8) & 0xFF) / 255.0, (v & 0xFF) / 255.0, 1.0);
        if (hex.size() == 8)
            out.a = std::stoul(hex.substr(6, 2), nullptr, 16) / 255.0;
        return true;
    }

    void themeLoad(bool force) {
        const double t = now();
        if (!force && t - theme.lastCheck < 2.0)
            return;
        theme.lastCheck = t;

        const std::string candidates[] = {
            homeDir() + "/.local/state/omarchy/current/theme/colors.toml",
            homeDir() + "/.config/omarchy/current/theme/colors.toml",
        };
        std::string path;
        for (auto& c : candidates) {
            struct stat st;
            if (stat(c.c_str(), &st) == 0) {
                path = c;
                if (!force && path == theme.path && st.st_mtime == theme.mtime)
                    return;
                theme.mtime = st.st_mtime;
                break;
            }
        }
        if (path.empty())
            return;

        std::ifstream f(path);
        if (!f)
            return;
        theme.path = path;
        std::string line;
        auto        set = [&](const std::string& key, CHyprColor& dst, const std::string& k, const std::string& v) {
            if (k == key) {
                CHyprColor c;
                if (parseHex(v, c))
                    dst = c;
            }
        };
        while (std::getline(f, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos || line[0] == '#')
                continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            k.erase(0, k.find_first_not_of(" \t"));
            k.erase(k.find_last_not_of(" \t") + 1);
            set("background", theme.bg, k, v);
            set("dark_background", theme.bgDark, k, v);
            set("darker_background", theme.bgDarker, k, v);
            set("lighter_background", theme.bgLighter, k, v);
            set("foreground", theme.fg, k, v);
            set("dark_foreground", theme.fgDark, k, v);
            set("light_foreground", theme.fgLight, k, v);
            set("bright_foreground", theme.fgBright, k, v);
            set("accent", theme.accent, k, v);
            set("muted", theme.muted, k, v);
            set("selection", theme.selection, k, v);
            set("red", theme.red, k, v);
            set("yellow", theme.yellow, k, v);
            set("orange", theme.orange, k, v);
            set("green", theme.green, k, v);
            set("cyan", theme.cyan, k, v);
            set("blue", theme.blue, k, v);
            set("magenta", theme.magenta, k, v);
        }
        theme.generation++;
        log("theme loaded from " + path);
    }

    CHyprColor mixc(const CHyprColor& a, const CHyprColor& b, double t) {
        return CHyprColor(lerp(a.r, b.r, t), lerp(a.g, b.g, t), lerp(a.b, b.b, t), lerp(a.a, b.a, t));
    }

    CHyprColor withA(const CHyprColor& c, double a) {
        return CHyprColor(c.r, c.g, c.b, a);
    }

    // ---------------------------------------------------------------- van Wijk & Nuij smooth zoom/pan
    void SFlight::setup(const Vector2D& ca, double wa, const Vector2D& cb, double wb, double t, double speed) {
        c0 = ca;
        c1 = cb;
        w0 = std::max(1e-6, wa);
        w1 = std::max(1e-6, wb);
        t0 = t;

        const double dx = c1.x - c0.x, dy = c1.y - c0.y;
        const double d2 = dx * dx + dy * dy;
        const double rho2 = rho * rho, rho4 = rho2 * rho2;

        if (d2 < 1e-6) {
            pureZoom = true;
            S        = std::log(w1 / w0) / rho;
        } else {
            pureZoom        = false;
            const double d1 = std::sqrt(d2);
            const double b0 = (w1 * w1 - w0 * w0 + rho4 * d2) / (2 * w0 * rho2 * d1);
            const double b1 = (w1 * w1 - w0 * w0 - rho4 * d2) / (2 * w1 * rho2 * d1);
            r0              = std::log(std::sqrt(b0 * b0 + 1) - b0);
            const double r1 = std::log(std::sqrt(b1 * b1 + 1) - b1);
            S               = (r1 - r0) / rho;
        }
        dur    = std::clamp(std::abs(S) * 0.42 / std::max(0.1, speed), 0.38, 1.45);
        active = true;
    }

    bool SFlight::eval(double t, Vector2D& c, double& w) const {
        double u = (t - t0) / dur;
        bool   done = u >= 1.0;
        u           = clamp01(u);
        // soften start/stop
        const double e = u < 0.5 ? 4 * u * u * u : 1 - std::pow(-2 * u + 2, 3) / 2;
        const double s = e * S;
        if (pureZoom) {
            c = lerpv(c0, c1, e);
            w = w0 * std::exp(rho * s);
        } else {
            const double dx = c1.x - c0.x, dy = c1.y - c0.y;
            const double d1 = std::sqrt(dx * dx + dy * dy);
            const double rho2 = rho * rho;
            const double coshr0 = std::cosh(r0);
            const double uu     = w0 / (rho2 * d1) * (coshr0 * std::tanh(rho * s + r0) - std::sinh(r0));
            c                   = {c0.x + uu * dx, c0.y + uu * dy};
            w                   = w0 * coshr0 / std::cosh(rho * s + r0);
        }
        if (done) {
            c = c1;
            w = w1;
        }
        return !done;
    }

    // ---------------------------------------------------------------- main thread queue
    static int                                g_efd = -1;
    static wl_event_source*                   g_efdSource = nullptr;
    static std::mutex                         g_qMutex;
    static std::vector<std::function<void()>> g_queue;

    static int onEventFd(int fd, uint32_t mask, void*) {
        uint64_t v;
        (void)!read(fd, &v, sizeof(v));
        std::vector<std::function<void()>> q;
        {
            std::lock_guard<std::mutex> lg(g_qMutex);
            q.swap(g_queue);
        }
        for (auto& f : q) {
            if (g && !g->unloading)
                f();
        }
        return 0;
    }

    void runOnMain(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lg(g_qMutex);
            g_queue.emplace_back(std::move(fn));
        }
        if (g_efd >= 0) {
            uint64_t one = 1;
            (void)!write(g_efd, &one, sizeof(one));
        }
    }

    void startWorker(std::function<void()> fn) {
        g_workers.fetch_add(1);
        std::thread([fn = std::move(fn)]() mutable {
            fn();
            fn = nullptr;
            g_workers.fetch_sub(1);
        }).detach();
    }

    void waitWorkers(double timeoutSec) {
        const double end = now() + timeoutSec;
        while (g_workers.load() > 0 && now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        // let the last thread leave our code
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }

    void mainQueueInit() {
        g_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (g_efd >= 0)
            g_efdSource = wl_event_loop_add_fd(g_pCompositor->m_wlEventLoop, g_efd, WL_EVENT_READABLE, onEventFd, nullptr);
    }

    void mainQueueDestroy() {
        if (g_efdSource)
            wl_event_source_remove(g_efdSource);
        g_efdSource = nullptr;
        if (g_efd >= 0)
            close(g_efd);
        g_efd = -1;
        std::lock_guard<std::mutex> lg(g_qMutex);
        g_queue.clear();
    }
}

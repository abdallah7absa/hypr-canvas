// Procedural sound: the killing-mode whistle (pitch follows the arrow's speed), impact thumps,
// ember crackle and soft UI ticks. Rendered to WAV files and played with pw-play.
#include "globals.hpp"

#include <fstream>
#include <random>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

extern char** environ;

namespace hc {

    static std::string        s_player;  // pw-play / paplay / aplay
    static std::vector<pid_t> s_pids;
    static std::unordered_map<int, std::string> s_clickCache;
    static std::atomic<int>   s_whistleGen{0};

    void audioSetMode(const std::string& mode) {
        if (mode == "on")
            cfg.sound = true;
        else if (mode == "off")
            cfg.sound = false;
        else if (mode == "toggle")
            cfg.sound = !cfg.sound;
        if (!cfg.sound)
            audioStopAll();
    }

    static bool haveCmd(const std::string& c) {
        const char* path = getenv("PATH");
        std::string p    = path ? path : "/usr/local/bin:/usr/bin:/bin";
        size_t      a    = 0;
        while (a <= p.size()) {
            size_t b = p.find(':', a);
            if (b == std::string::npos)
                b = p.size();
            const std::string full = p.substr(a, b - a) + "/" + c;
            if (b > a && access(full.c_str(), X_OK) == 0)
                return true;
            a = b + 1;
        }
        return false;
    }

    void audioInit() {
        for (const char* p : {"pw-play", "paplay", "aplay"}) {
            if (haveCmd(p)) {
                s_player = p;
                break;
            }
        }
        log("audio player: " + (s_player.empty() ? std::string("none") : s_player));
    }

    static void reap() {
        std::erase_if(s_pids, [](pid_t p) {
            int st = 0;
            const pid_t r = waitpid(p, &st, WNOHANG);
            return r == p || (r < 0 && errno == ECHILD);
        });
    }

    void audioStopAll() {
        ++s_whistleGen; // a whistle still being synthesized won't start
        for (pid_t p : s_pids)
            kill(p, SIGTERM);
        reap();
    }

    void audioDestroy() {
        audioStopAll();
        s_pids.clear();
    }

    static void play(const std::string& file, double volume) {
        if (!cfg.sound || s_player.empty())
            return;
        reap();
        std::vector<std::string> args;
        args.push_back(s_player);
        if (s_player == "pw-play") {
            args.push_back("--volume=" + std::to_string(std::clamp(volume, 0.0, 1.5)));
            args.push_back("--media-role=Game");
        } else if (s_player == "paplay")
            args.push_back("--volume=" + std::to_string((int)(65536 * std::clamp(volume, 0.0, 1.5))));
        else
            args.push_back("-q");
        args.push_back(file);
        std::vector<char*> argv;
        for (auto& a : args)
            argv.push_back(a.data());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        pid_t pid = 0;
        if (posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) == 0)
            s_pids.push_back(pid);
        posix_spawn_file_actions_destroy(&fa);
    }

    static bool writeWav(const std::string& path, const std::vector<float>& samples, int rate) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f)
            return false;
        auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
        auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
        const uint32_t dataBytes = samples.size() * 2;
        f.write("RIFF", 4);
        u32(36 + dataBytes);
        f.write("WAVEfmt ", 8);
        u32(16);
        u16(1);
        u16(1);
        u32(rate);
        u32(rate * 2);
        u16(2);
        u16(16);
        f.write("data", 4);
        u32(dataBytes);
        std::vector<int16_t> pcm(samples.size());
        for (size_t i = 0; i < samples.size(); ++i)
            pcm[i] = (int16_t)std::lround(std::clamp(samples[i], -1.f, 1.f) * 32000.f);
        f.write((const char*)pcm.data(), pcm.size() * 2);
        return (bool)f;
    }

    static void normalize(std::vector<float>& s, float peak) {
        float m = 1e-6f;
        for (float v : s)
            m = std::max(m, std::abs(v));
        const float k = peak / m;
        for (float& v : s)
            v *= k;
    }

    // ------------------------------------------------------------------ whistle
    // speed curve sampled over the flight; the sound starts `lead` seconds before t=0
    static constexpr int RATE = 48000;
    static constexpr double WHISTLE_LEAD = 0.55; // Yondu whistles before the arrow moves

    static std::vector<float> synthWhistle(const std::vector<SWhistleSample>& curve, const std::vector<double>& impacts, double duration) {
        const double  lead  = WHISTLE_LEAD;
        const double  tail  = 1.6;
        const double  total = lead + duration + tail;
        const size_t  N     = (size_t)(total * RATE);
        std::vector<float> out(N, 0.f);
        std::mt19937       rng(1234);
        std::uniform_real_distribution<float> uni(-1.f, 1.f);

        auto speedAt = [&](double t) -> double {
            if (t <= curve.front().t)
                return curve.front().speed;
            if (t >= curve.back().t)
                return curve.back().speed;
            size_t lo = 0, hi = curve.size() - 1;
            while (hi - lo > 1) {
                const size_t mid = (lo + hi) / 2;
                if (curve[mid].t <= t)
                    lo = mid;
                else
                    hi = mid;
            }
            const double u = (t - curve[lo].t) / std::max(1e-6, curve[hi].t - curve[lo].t);
            return lerp(curve[lo].speed, curve[hi].speed, u);
        };

        double phase = 0, fSmooth = 1200, bpState1 = 0, bpState2 = 0;
        for (size_t i = 0; i < N; ++i) {
            const double t  = (double)i / RATE - lead; // flight time
            double       f  = 0, amp = 0;
            if (t < 0) {
                // the call: a quick low-high "whit-wheee" that rises into the launch
                const double u = (t + lead) / lead;
                if (u < 0.30)
                    f = 1350 + 500 * smoothstep(0.0, 0.3, u);
                else if (u < 0.42)
                    f = 1250;
                else
                    f = 1300 + 1200 * smoothstep(0.42, 1.0, u);
                const double gate = smoothstep(0.0, 0.04, u) * (u > 0.30 && u < 0.40 ? 0.35 : 1.0);
                amp               = 0.55 * gate;
            } else if (t < duration) {
                const double s = std::clamp(speedAt(t), 0.0, 1.0);
                f              = 950 + 1750 * std::pow(s, 0.8);
                amp            = 0.35 + 0.55 * s;
                // fade the whistle out as the arrow comes home
                amp *= 1.0 - smoothstep(duration - 0.25, duration, t) * 0.85;
            } else {
                const double u = (t - duration) / 0.35;
                f              = 1000;
                amp            = 0.15 * (1.0 - clamp01(u));
            }
            // portamento + vibrato
            fSmooth += (f - fSmooth) * 0.0025;
            const double vib = 1.0 + 0.011 * std::sin(2 * M_PI * 5.7 * ((double)i / RATE)) + 0.004 * std::sin(2 * M_PI * 0.9 * ((double)i / RATE));
            const double fi  = fSmooth * vib;
            phase += 2 * M_PI * fi / RATE;
            if (phase > 2 * M_PI)
                phase -= 2 * M_PI;
            double v = std::sin(phase) + 0.10 * std::sin(2 * phase + 0.3) + 0.025 * std::sin(3 * phase);
            // breath: noise through a resonant band-pass centred on the whistle
            const double w0 = 2 * M_PI * fi / RATE, q = 6.0;
            const double alpha = std::sin(w0) / (2 * q);
            const double n     = uni(rng);
            // state-variable approximation of a band-pass
            bpState1 += alpha * 2.0 * (n - bpState1 - bpState2 * 0.5);
            bpState2 += alpha * 2.0 * bpState1;
            v += 0.35 * bpState1;
            out[i] += (float)(v * amp * 0.5);
        }

        // impacts: a hard "thwk" + low thump + a bright sting, then ember crackle
        for (double ti : impacts) {
            const size_t start = (size_t)((ti + lead) * RATE);
            for (size_t k = 0; k < (size_t)(0.5 * RATE) && start + k < N; ++k) {
                const double tt    = (double)k / RATE;
                const double thump = std::sin(2 * M_PI * (55 + 70 * std::exp(-tt * 30)) * tt) * std::exp(-tt * 14) * 0.9;
                const double click = uni(rng) * std::exp(-tt * 180) * 0.9;
                const double sting = std::sin(2 * M_PI * 2900 * tt) * std::exp(-tt * 40) * 0.18;
                out[start + k] += (float)(thump + click + sting);
            }
            // crackle while the window burns
            std::uniform_real_distribution<double> when(0.05, 1.35);
            for (int c = 0; c < 34; ++c) {
                const double tc = ti + when(rng);
                const size_t s0 = (size_t)((tc + lead) * RATE);
                const double a  = 0.08 + 0.18 * std::abs(uni(rng));
                for (size_t k = 0; k < 480 && s0 + k < N; ++k) {
                    const double tt = (double)k / RATE;
                    out[s0 + k] += (float)(uni(rng) * a * std::exp(-tt * 900));
                }
            }
        }
        normalize(out, 0.85f);
        return out;
    }

    void audioPlayWhistle(const std::vector<SWhistleSample>& curve, const std::vector<double>& impacts, double duration) {
        if (curve.empty() || !cfg.sound || s_player.empty())
            return;
        const double t0   = now();
        const double vol  = cfg.volume;
        const int    gen  = ++s_whistleGen;
        const std::string path = runtimeDir() + "/terminate-whistle-" + std::to_string(gen % 4) + ".wav";
        startWorker([curve, impacts, duration, t0, vol, gen, path]() {
            auto samples = synthWhistle(curve, impacts, duration);
            // the arrow is already charging: drop what elapsed (plus the player's start-up)
            // so the whistle stays locked to the flight
            const double late = now() - t0 + 0.045;
            const size_t skip = std::min(samples.size(), (size_t)std::max(0.0, late * RATE));
            samples.erase(samples.begin(), samples.begin() + skip);
            for (size_t i = 0; i < std::min<size_t>(96, samples.size()); ++i)
                samples[i] *= (float)i / 96.f;
            if (!writeWav(path, samples, RATE))
                return;
            runOnMain([gen, path, vol]() {
                if (gen != s_whistleGen.load())
                    return;
                play(path, vol);
            });
        });
    }

    // ------------------------------------------------------------------ ui tick
    void audioPlayClick(double pitch) {
        if (!cfg.sound || s_player.empty())
            return;
        const int key = (int)std::lround(pitch * 100);
        auto      it  = s_clickCache.find(key);
        if (it == s_clickCache.end()) {
            constexpr int      RATE = 48000;
            const size_t       N    = RATE * 0.16;
            std::vector<float> s(N);
            for (size_t i = 0; i < N; ++i) {
                const double t = (double)i / RATE;
                // a soft glassy "tink": two partials, fast attack, airy decay
                const double env = (1 - std::exp(-t * 900)) * std::exp(-t * 32);
                const double f   = 1320 * pitch;
                s[i]             = (float)(env * (0.7 * std::sin(2 * M_PI * f * t) + 0.3 * std::sin(2 * M_PI * f * 2.76 * t) * std::exp(-t * 40)));
            }
            normalize(s, 0.5f);
            const std::string path = runtimeDir() + "/tick-" + std::to_string(key) + ".wav";
            if (!writeWav(path, s, RATE))
                return;
            it = s_clickCache.emplace(key, path).first;
        }
        play(it->second, cfg.volume * 0.35);
    }
}

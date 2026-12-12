// gap_watch: when does Windows stop a pinned, high-priority thread, and for how long?
//
// E15d's noise run once stopped with "worker threads did not finish in 300 ms": a pinned thread at
// THREAD_PRIORITY_HIGHEST (the dispatcher on LP 2 or a worker on LPs 4..22) made no progress for
// 300 ms, while every other token of that run took at most 42 ms. This probe spins one such thread on
// each of those LPs (no GPU) and records every gap in its own progress over 0.2 ms with the wall-clock
// time, so the gaps can be lined up with other events on the PC (the event logs). Optional background
// load as e15c_diag's heavy noise: unpinned normal-priority threads, 30 ms busy, 30 ms asleep.
//
//   gap_watch [--seconds 180] [--noise 12] [--lps 2,4,6,...] [--normal]
//
// Output: JSON lines. {"test":"gap"} for every gap over 1 ms (LP, local time, length); then per LP
// the number of gaps over 0.2 / 1 / 10 / 100 ms and the longest. CPU only; ends by itself.
#include "probe_common.h"

#include <chrono>
#include <ctime>
#include <thread>

using namespace probe;

int main(int argc, char** argv) {
    double seconds = 180;
    int noise_n = 12;
    bool high = true;
    std::vector<int> lps = {2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22};
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
        else if (a == "--noise" && i + 1 < argc) noise_n = std::atoi(argv[++i]);
        else if (a == "--normal") high = false;
        else if (a == "--lps" && i + 1 < argc) {
            lps.clear();
            std::string s = argv[++i];
            for (size_t p = 0; p < s.size();) {
                size_t q = s.find(',', p);
                lps.push_back(std::atoi(s.substr(p, q - p).c_str()));
                p = q == std::string::npos ? s.size() : q + 1;
            }
        }
    }
    if (seconds > 600) seconds = 600;
    // wall clock at the start, to print each gap's local time
    auto wall0 = std::chrono::system_clock::now();
    double t_start = now_us();
    auto local = [&](double t_us) {
        auto w = wall0 + std::chrono::microseconds((long long)(t_us - t_start));
        std::time_t tt = std::chrono::system_clock::to_time_t(w);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &tt);
#else
        localtime_r(&tt, &tm);
#endif
        long ms = (long)(std::chrono::duration_cast<std::chrono::milliseconds>(w.time_since_epoch()).count() % 1000);
        char b[32];
        std::snprintf(b, sizeof(b), "%02d:%02d:%02d.%03ld", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
        return std::string(b);
    };
    std::printf("{\"test\":\"start\",\"probe\":\"gap-watch-1\",\"local\":\"%s\",\"seconds\":%.0f,\"noise_threads\":%d,"
                "\"priority\":\"%s\",\"lps\":%zu}\n",
                local(t_start).c_str(), seconds, noise_n, high ? "highest" : "normal", lps.size());
    std::fflush(stdout);

    std::atomic<bool> quit{false};
    std::vector<std::thread> noise;
    for (int i = 0; i < noise_n; ++i)
        noise.emplace_back([&] {
            while (!quit.load(std::memory_order_relaxed)) {
                double h0 = now_us();
                while (now_us() - h0 < 30000) {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
        });

    struct Gap {
        double at, len;
    };
    std::vector<std::vector<Gap>> gaps(lps.size());
    std::vector<long> n02(lps.size()), n1(lps.size()), n10(lps.size()), n100(lps.size());
    std::vector<double> longest(lps.size());
    std::vector<std::thread> th;
    for (size_t k = 0; k < lps.size(); ++k)
        th.emplace_back([&, k] {
            if (!pin_to(lps[k])) return;
#ifdef _WIN32
            if (high) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
            gaps[k].reserve(100000);
            double end = t_start + seconds * 1e6, last = now_us();
            for (;;) {
                double t = now_us();
                double g = t - last;
                if (g > 200) {
                    ++n02[k];
                    if (g > 1000) ++n1[k];
                    if (g > 10000) ++n10[k];
                    if (g > 100000) ++n100[k];
                    if (g > longest[k]) longest[k] = g;
                    if (g > 1000 && gaps[k].size() < gaps[k].capacity()) gaps[k].push_back({last, g});
                }
                last = t;
                if (t > end) break;
            }
        });
    for (auto& t : th) t.join();
    quit = true;
    for (auto& t : noise) t.join();

    for (size_t k = 0; k < lps.size(); ++k)
        for (auto& g : gaps[k])
            std::printf("{\"test\":\"gap\",\"lp\":%d,\"local\":\"%s\",\"ms\":%.2f}\n", lps[k], local(g.at).c_str(), g.len / 1000);
    for (size_t k = 0; k < lps.size(); ++k)
        std::printf("{\"test\":\"lp\",\"lp\":%d,\"gaps_over_0.2ms\":%ld,\"over_1ms\":%ld,\"over_10ms\":%ld,\"over_100ms\":%ld,"
                    "\"longest_ms\":%.2f}\n",
                    lps[k], n02[k], n1[k], n10[k], n100[k], longest[k] / 1000);
    std::printf("{\"test\":\"done\",\"local\":\"%s\"}\n", local(now_us()).c_str());
    return 0;
}

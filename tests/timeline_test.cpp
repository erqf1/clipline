// Prüft die Ton-Zeitachse des Windows-Mischers (src/avtimeline.h) ohne Soundkarte: Jeder Klick muss dort landen, wo er
// aufgenommen wurde - auch bei Uhren-Drift über lange Zeit, Hängern des Mischers, Pausen und ungenauen Zeitstempeln.
//   g++ -std=c++17 -O2 -Isrc tests/timeline_test.cpp -o timeline_test && ./timeline_test
#include <cstdio>
#include <random>
#include "avtimeline.h"

namespace {
constexpr int kRate = 48000, kPacket = 480;
struct Case {
    const char* name;
    double drift;       // Soundkarte läuft um diesen Anteil schneller als die PC-Uhr
    double jitterMs;    // Ungenauigkeit der Zeitstempel
    double stallEvery;  // alle so viele Sekunden hängt der Mischer ...
    double stallSecs;   // ... so lange
    bool gaps;          // zwischendurch spielt nichts (Loopback liefert dann keine Pakete)
    int secs;
    double limitMs;
};

// Größter Abstand (ms) zwischen dem Zeitpunkt eines Klicks und seiner Stelle in der Ausgabe
double worst(const Case& c, size_t* clicks, double* rate) {
    TimedTrack t;
    std::mt19937 rng(1);
    std::normal_distribution<double> jit(0, c.jitterMs * kRate / 1000);
    std::vector<float> pkt(kPacket * 2), out;
    std::vector<int64_t> expect, got;
    int64_t written = 0, dev = 0;     // dev = Sample-Zähler der Soundkarte
    double wake = 0;                  // nächster Durchlauf des Mischers (Sekunden)
    double nextStall = c.stallEvery;
    int64_t lastClick = 0;  // erster Klick nach 1 s: genau bei 0 könnte ihn ein ungenauer Zeitstempel vor den Anfang schieben
    std::vector<std::pair<std::vector<float>, int64_t>> device;  // was die Soundkarte puffert
    for (double now = 0; now < c.secs; now += 0.005) {
        while (double(dev + kPacket) / (kRate * (1 + c.drift)) <= now) {
            const double at = double(dev) / (kRate * (1 + c.drift));  // echter Zeitpunkt des ersten Samples
            const bool silent = c.gaps && std::fmod(at, 7.0) > 4.0;
            std::fill(pkt.begin(), pkt.end(), 0.f);
            if (!silent && dev - lastClick >= kRate) {
                pkt[0] = pkt[1] = 1.f;
                expect.push_back(int64_t(at * kRate));
                lastClick = dev;
            }
            if (!silent) device.push_back({pkt, int64_t(at * kRate + jit(rng))});
            dev += kPacket;
        }
        if (now < wake) continue;
        for (auto& [d, pos] : device) t.push(d.data(), kPacket, pos);
        device.clear();
        const int64_t due = int64_t(now * kRate) - kRate * 60 / 1000 - written;
        if (due > 0) {
            out.assign(size_t(due) * 2, 0.f);
            t.mix(out.data(), size_t(due), written, 1.f);
            for (int64_t i = 0; i < due; ++i)
                if (out[size_t(i) * 2] > 0.5f && (got.empty() || written + i - got.back() > 10)) got.push_back(written + i);
            written += due;
        }
        if (c.stallEvery > 0 && now > nextStall) {
            wake = now + c.stallSecs;
            nextStall += c.stallEvery;
        }
    }
    *clicks = got.size();
    *rate = expect.empty() ? 0 : double(got.size()) / double(expect.size());
    double w = 0;
    for (int64_t e : expect) {
        if (e > written - kRate) continue;
        int64_t best = kRate;
        for (int64_t g : got) best = std::min(best, std::abs(g - e));
        w = std::max(w, double(best) * 1000 / kRate);
    }
    return w;
}
}  // namespace

int main() {
    const Case cases[] = {
        {"steady", 0, 0, 0, 0, false, 60, 1},
        {"30 min, sound card 0.02 % fast", 0.0002, 0.5, 0, 0, false, 1800, 8},
        {"30 min, sound card 0.02 % slow", -0.0002, 0.5, 0, 0, false, 1800, 8},
        {"mixer stalls 1.5 s every 5 s", 0, 0.2, 5, 1.5, false, 120, 5},
        {"pauses in playback", 0, 0.2, 0, 0, true, 120, 5},
        {"inexact timestamps (3 ms)", 0.0001, 3, 0, 0, false, 300, 10},
        {"everything at once", 0.0002, 2, 9, 0.8, true, 600, 12},
    };
    int fails = 0;
    for (const Case& c : cases) {
        size_t n = 0;
        double rate = 0;
        const double w = worst(c, &n, &rate);
        const bool ok = w <= c.limitMs && n > 10 && rate > 0.97;
        fails += !ok;
        std::printf("%s timeline: %s - worst %.1f ms (limit %.0f), %zu clicks, %.0f %% found\n", ok ? "PASS" : "FAIL", c.name, w, c.limitMs, n, rate * 100);
    }
    return fails;
}

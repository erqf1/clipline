#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// Eine Tonquelle auf der gemeinsamen Zeitachse der Aufnahme (Stereo, float, Position in Frames seit dem Nullpunkt).
// Jedes Stück kommt mit dem Zeitpunkt, zu dem das Gerät es aufgenommen hat, und landet genau dort. Früher wurden die
// Stücke einfach hintereinandergehängt: Hing der Mischer kurz (überlasteter PC), saß der Ton danach bis zu 250 ms
// daneben, und über lange Aufnahmen liefen die Uhren von Soundkarte und PC auseinander.
class TimedTrack {
public:
    // Abweichungen bis kJump werden unhörbar nachgezogen (höchstens ein Frame pro kSlewEvery), größere sind Lücken/Sprünge
    static constexpr int64_t kJump = 48000 * 40 / 1000, kTolerance = 48000 * 2 / 1000, kSlewEvery = 240;

    int64_t end() const { return base_ + int64_t(buf_.size() / 2); }
    bool empty() const { return buf_.empty(); }

    void push(const float* s, size_t frames, int64_t pos) {
        if (!frames) return;
        if (!started_) {
            started_ = true;
            base_ = pos;
            err_ = 0;
        }
        const int64_t e = pos - end();
        if (e > kJump) {  // Lücke (z. B. es wurde nichts abgespielt): Stille, begrenzt durch den Nullpunkt der Ausgabe
            if (buf_.empty()) base_ = pos;
            else buf_.resize(buf_.size() + size_t(e) * 2, 0.f);
            err_ = 0;
        } else if (e < -kJump) {  // schon vorhandene Zeit nochmal: den überlappenden Anfang weglassen
            const size_t skip = std::min(frames, size_t(-e));
            s += skip * 2;
            frames -= skip;
            err_ = 0;
        } else {
            err_ += (double(e) - err_) * 0.05;  // geglättet: einzelne ungenaue Zeitstempel stören nicht
        }
        int64_t fix = std::abs(err_) > double(kTolerance) ? std::min<int64_t>(int64_t(frames) / kSlewEvery, int64_t(std::abs(err_))) : 0;
        if (fix == 0) {
            buf_.insert(buf_.end(), s, s + frames * 2);
            return;
        }
        // Nachziehen: gleichmäßig verteilt einzelne Frames verdoppeln (Ton zu früh) oder weglassen (Ton zu spät)
        const bool longer = err_ > 0;
        const size_t every = frames / size_t(fix);
        size_t next = every / 2;
        for (size_t f = 0; f < frames; ++f) {
            const bool hit = fix > 0 && f == next;
            if (hit) {
                next += every;
                --fix;
                err_ += longer ? -1 : 1;
                if (!longer) continue;
                buf_.insert(buf_.end(), s + f * 2, s + f * 2 + 2);
            }
            buf_.insert(buf_.end(), s + f * 2, s + f * 2 + 2);
        }
    }

    // Addiert [from, from + frames) auf out und vergisst alles davor
    void mix(float* out, size_t frames, int64_t from, float gain) {
        const int64_t to = from + int64_t(frames);
        const int64_t a = std::max(from, base_), b = std::min(to, end());
        for (int64_t f = a; f < b; ++f) {
            out[(f - from) * 2] += buf_[size_t(f - base_) * 2] * gain;
            out[(f - from) * 2 + 1] += buf_[size_t(f - base_) * 2 + 1] * gain;
        }
        const int64_t drop = std::min<int64_t>(to - base_, int64_t(buf_.size() / 2));
        if (drop > 0) {
            buf_.erase(buf_.begin(), buf_.begin() + size_t(drop) * 2);
            base_ += drop;
        }
        if (base_ < to && buf_.empty()) base_ = to;
    }

    double error() const { return err_; }

private:
    std::vector<float> buf_;
    int64_t base_ = 0;  // Position des ersten Frames in buf_
    double err_ = 0;    // geglättete Abweichung in Frames
    bool started_ = false;
};

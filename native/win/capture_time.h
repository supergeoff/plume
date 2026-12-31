// capture_time.h : conversion des dates de capture WASAPI, sans appel système pour être testable seule.
#pragma once

#include <stdbool.h>
#include <stdint.h>

static inline uint64_t capture_scale(uint64_t v, uint64_t mul, uint64_t div) {
    return (v / div) * mul + ((v % div) * mul) / div;
}

// WASAPI date un bloc en unités de 100 ns, pas en tops de QueryPerformanceCounter. Les deux ne
// coïncident que si le compteur tourne à 10 MHz : ailleurs, le son était placé hors de la piste et
// remplacé par du silence. Une date absente ou éloignée de plus de 2 s est remplacée par l'heure de
// lecture, moins la durée du bloc. Le résultat est en tops.
static inline uint64_t capture_time_to_qpc(uint64_t hundred_ns, bool valid, uint64_t now_qpc,
                                           uint32_t frames, uint32_t rate, uint64_t freq) {
    uint64_t block = rate > 0 ? capture_scale(frames, freq, rate) : 0;
    uint64_t fallback = now_qpc > block ? now_qpc - block : now_qpc;
    if (!valid || hundred_ns == 0) return fallback;
    uint64_t t = capture_scale(hundred_ns, freq, 10000000ULL);
    uint64_t distance = t > now_qpc ? t - now_qpc : now_qpc - t;
    return distance > 2ULL * freq ? fallback : t;
}

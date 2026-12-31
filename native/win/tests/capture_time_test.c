// Contrôle de capture_time.h, compilé et lancé par la CI Windows.
#include "../capture_time.h"

#include <stdio.h>

static int failures = 0;

static void expect(const char *name, uint64_t freq, uint64_t got, uint64_t want) {
    if (got != want) {
        printf("ECHEC %s, horloge %llu : %llu au lieu de %llu\n", name, (unsigned long long)freq,
               (unsigned long long)got, (unsigned long long)want);
        failures++;
    }
}

int main(void) {
    // Fréquences réelles de QueryPerformanceCounter : ACPI, ancien Intel, Windows 10/11, HPET, ARM.
    const uint64_t freqs[] = {3579545u, 2400000u, 10000000u, 14318180u, 24000000u};
    for (int i = 0; i < 5; i++) {
        uint64_t f = freqs[i];
        uint64_t now = 86400u * f;                       // PC allumé depuis un jour
        uint64_t t = 86400ULL * 10000000ULL - 100000ULL; // bloc capté il y a 10 ms
        expect("date WASAPI", f, capture_time_to_qpc(t, true, now, 480, 48000, f), now - f / 100 - (f % 100 ? 1 : 0));
        expect("date signalée fausse", f, capture_time_to_qpc(t, false, now, 480, 48000, f), now - f / 100);
        expect("date absente", f, capture_time_to_qpc(0, true, now, 480, 48000, f), now - f / 100);
        expect("date aberrante", f, capture_time_to_qpc(t / 2, true, now, 480, 48000, f), now - f / 100);
    }
    if (failures == 0) printf("ok: dates de capture\n");
    return failures == 0 ? 0 : 1;
}

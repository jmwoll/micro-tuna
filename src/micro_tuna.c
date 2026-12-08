/*
 * micro-tuna: a small, dark guitar tuner for the browser.
 *
 * One C99 file. raylib draws everything; Emscripten builds it for the web.
 *
 * Build modes
 *   web     (emcc)              microphone through a small Web Audio bridge (EM_JS)
 *   native  (cc + raylib)       a synthetic "demo" guitar signal, for UI work on the desktop
 *   MT_SELFTEST (cc, no raylib) runs the pitch detector on synthetic signals and exits
 *
 * Sections
 *   1. Configuration and music helpers
 *   2. DSP: FFT and the McLeod pitch method (MPM)
 *   3. Self-test (MT_SELFTEST only)
 *   4. Audio input (web bridge / native demo)
 *   5. Tuner state
 *   6. Drawing helpers: palette, fonts, background, ornaments
 *   7. Screens: start, tuner, oscilloscope, spectrum
 *   8. Main loop
 *
 * See README.md for the plan and STYLE.md for the look.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MT_SELFTEST
#include "raylib.h"
#endif

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

/* ========================================================================
 * 1. Configuration and music helpers
 * ===================================================================== */

#define MT_PI 3.14159265358979323846

#define MIN_FREQ          60.0f   /* lowest pitch we look for (Hz) */
#define MAX_FREQ          1200.0f /* highest pitch we look for (Hz) */
#define MAX_PITCH_WINDOW  4096    /* largest pitch analysis window (samples) */
#define SPEC_N            8192    /* FFT size of the spectrum view */
#define RING_SIZE         32768   /* input history, power of two */
#define RING_MASK         (RING_SIZE - 1)

#define MPM_K             0.90f   /* MPM: pick the first peak >= K * highest peak */
#define CLARITY_MIN       0.80f   /* below this the sound is not a clear note */
#define GATE_DB           -55.0f  /* ignore input quieter than this (dBFS RMS) */
#define IN_TUNE_CENTS     5.0f    /* |cents| below this counts as in tune */
#define IN_TUNE_HOLD      0.6f    /* seconds a string must stay in tune */
#define OUT_OF_TUNE_CENTS 15.0f   /* a tuned string drifting past this is unmarked */
#define HOLD_SECONDS      1.2     /* keep showing the last note this long */
#define FRESH_SECONDS     0.2     /* a reading younger than this is "live" */

/* Guitar tunings, strings low to high, as MIDI note numbers (E2 = 40). */
typedef struct {
    const char *name;
    int         midi[6];
    int         flats;   /* name black keys as flats (Eb) rather than sharps (D#) */
} Tuning;

static const Tuning kTunings[] = {
    { "Standard",        { 40, 45, 50, 55, 59, 64 }, 0 }, /* E  A  D  G  B  E  */
    { "Half step down",  { 39, 44, 49, 54, 58, 63 }, 1 }, /* Eb Ab Db Gb Bb Eb */
    { "Whole step down", { 38, 43, 48, 53, 57, 62 }, 0 }, /* D  G  C  F  A  D  */
    { "Drop D",          { 38, 45, 50, 55, 59, 64 }, 0 }, /* D  A  D  G  B  E  */
    { "Double drop D",   { 38, 45, 50, 55, 59, 62 }, 0 }, /* D  A  D  G  B  D  */
    { "Drop C",          { 36, 43, 48, 53, 57, 62 }, 0 }, /* C  G  C  F  A  D  */
    { "DADGAD",          { 38, 45, 50, 55, 57, 62 }, 0 }, /* D  A  D  G  A  D  */
    { "Open D",          { 38, 45, 50, 54, 57, 62 }, 0 }, /* D  A  D  F# A  D  */
    { "Open G",          { 38, 43, 50, 55, 59, 62 }, 0 }, /* D  G  D  G  B  D  */
    { "Open E",          { 40, 47, 52, 56, 59, 64 }, 0 }, /* E  B  E  G# B  E  */
    { "Open C",          { 36, 43, 48, 55, 60, 64 }, 0 }, /* C  G  C  G  C  E  */
};
#define NUM_TUNINGS ((int)(sizeof kTunings / sizeof kTunings[0]))

static const char *kSharpNames[12] = { "C", "C#", "D", "D#", "E", "F",
                                       "F#", "G", "G#", "A", "A#", "B" };
static const char *kFlatNames[12]  = { "C", "Db", "D", "Eb", "E", "F",
                                       "Gb", "G", "Ab", "A", "Bb", "B" };

static float g_a4 = 440.0f;  /* reference pitch, adjustable in a later phase */
#ifndef MT_SELFTEST
static int   g_tuning;       /* index into kTunings */
static int   g_chromatic;    /* 1: measure against the nearest semitone, not the nearest string */
#endif

static float freq_to_midi(float f) { return 69.0f + 12.0f * log2f(f / g_a4); }
static float midi_to_freq(float m) { return g_a4 * powf(2.0f, (m - 69.0f) / 12.0f); }

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* Index of the string whose target is closest to the given (fractional) MIDI note. */
static int nearest_string(const Tuning *tu, float midi)
{
    int best = 0;
    for (int i = 1; i < 6; i++)
        if (fabsf(midi - tu->midi[i]) < fabsf(midi - tu->midi[best])) best = i;
    return best;
}

static int pitch_class(int n) { return ((n % 12) + 12) % 12; }

/* 1 for the black keys, which have a sharp and a flat name. */
static int has_accidental(int n)
{
    int pc = pitch_class(n);
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

/* Note name without octave, e.g. "F#" or "Gb". */
static const char *pitch_name(int n, int flats)
{
    return (flats ? kFlatNames : kSharpNames)[pitch_class(n)];
}

/* Writes e.g. "F#2" (or "Gb2" with flats) into buf for a (fractional) MIDI note number. */
static void note_name(float midi, int flats, char *buf, size_t size)
{
    int n = (int)lrintf(midi);
    int octave = (n - pitch_class(n)) / 12 - 1;
    snprintf(buf, size, "%s%d", pitch_name(n, flats), octave);
}

#if defined(MT_SELFTEST) || !defined(__EMSCRIPTEN__)
/* Small deterministic random generator (for the demo signal and the self-test). */
static float frand(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) / 16777216.0f; /* [0, 1) */
}
#endif

/* ========================================================================
 * 2. DSP: FFT and the McLeod pitch method
 * ===================================================================== */

/* In-place iterative radix-2 complex FFT. n must be a power of two.
 * The inverse transform is scaled by 1/n. */
static void fft(float *re, float *im, int n, int inverse)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * MT_PI / len * (inverse ? 1.0 : -1.0);
        double wr = cos(ang), wi = sin(ang);
        int half = len >> 1;
        for (int i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (int k = 0; k < half; k++) {
                int a = i + k, b = a + half;
                float tr = (float)(re[b] * cr - im[b] * ci);
                float ti = (float)(re[b] * ci + im[b] * cr);
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
                double ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
    if (inverse) {
        float s = 1.0f / (float)n;
        for (int i = 0; i < n; i++) { re[i] *= s; im[i] *= s; }
    }
}

/* Pitch analysis window for a sample rate: about 40 ms, so at least
 * three periods of the low E string (82.4 Hz) fit in. */
static int pitch_window_for(float sample_rate)
{
    return sample_rate > 60000.0f ? 4096 : 2048;
}

static float s_mpm_re[2 * MAX_PITCH_WINDOW];
static float s_mpm_im[2 * MAX_PITCH_WINDOW];
static float s_nsdf[MAX_PITCH_WINDOW / 2 + 2];

/*
 * McLeod pitch method (McLeod & Wyvill, "A Smarter Way to Find Pitch", 2005).
 *
 *   NSDF(tau) = 2 * r(tau) / m(tau)
 *     r(tau) = sum x[j] * x[j+tau]              (autocorrelation, via FFT)
 *     m(tau) = sum x[j]^2 + x[j+tau]^2          (updated incrementally)
 *
 * NSDF runs from -1 to 1. After it first goes negative, we take the highest
 * point of every positive lobe ("key maxima") and choose the first one that
 * reaches MPM_K times the highest. Parabolic interpolation refines the lag.
 *
 * Returns 1 and sets *freq and *clarity (peak height, 0..1) on success.
 * n must be a power of two and at most MAX_PITCH_WINDOW.
 */
static int mpm_detect(const float *x, int n, float sample_rate, float *freq, float *clarity)
{
    int nfft = 2 * n;

    double mean = 0.0;
    for (int i = 0; i < n; i++) mean += x[i];
    mean /= n;

    double m = 0.0;
    for (int i = 0; i < n; i++) {
        float v = (float)(x[i] - mean);
        s_mpm_re[i] = v;
        s_mpm_im[i] = 0.0f;
        m += 2.0 * v * v;
    }
    if (m < 1e-12) return 0;
    for (int i = n; i < nfft; i++) { s_mpm_re[i] = 0.0f; s_mpm_im[i] = 0.0f; }

    /* Autocorrelation: inverse FFT of the power spectrum (zero-padded, so no wrap-around). */
    fft(s_mpm_re, s_mpm_im, nfft, 0);
    for (int i = 0; i < nfft; i++) {
        s_mpm_re[i] = s_mpm_re[i] * s_mpm_re[i] + s_mpm_im[i] * s_mpm_im[i];
        s_mpm_im[i] = 0.0f;
    }
    fft(s_mpm_re, s_mpm_im, nfft, 1);

    int tau_max = (int)(sample_rate / MIN_FREQ);
    if (tau_max > n / 2) tau_max = n / 2;
    int tau_min = (int)(sample_rate / MAX_FREQ);
    if (tau_min < 2) tau_min = 2;

    for (int tau = 0; tau <= tau_max; tau++) {
        if (tau > 0) {
            double a = x[tau - 1] - mean, b = x[n - tau] - mean;
            m -= a * a + b * b;
        }
        s_nsdf[tau] = m > 1e-12 ? (float)(2.0 * s_mpm_re[tau] / m) : 0.0f;
    }

    /* Skip the lobe around tau = 0, then collect key maxima. */
    int tau = 1;
    while (tau < tau_max && s_nsdf[tau] > 0.0f) tau++;

    int keys[64];
    int nkeys = 0;
    float highest = 0.0f;
    while (tau < tau_max && nkeys < 64) {
        while (tau < tau_max && s_nsdf[tau] <= 0.0f) tau++;
        int best = -1;
        while (tau < tau_max && s_nsdf[tau] > 0.0f) {
            if (best < 0 || s_nsdf[tau] > s_nsdf[best]) best = tau;
            tau++;
        }
        if (best < 0) break;
        /* Only real peaks: the lobe may be cut off at tau_max. */
        if (best >= tau_min && s_nsdf[best + 1] <= s_nsdf[best]) {
            keys[nkeys++] = best;
            if (s_nsdf[best] > highest) highest = s_nsdf[best];
        }
    }
    if (nkeys == 0) return 0;

    int chosen = keys[0];
    for (int k = 0; k < nkeys; k++) {
        if (s_nsdf[keys[k]] >= MPM_K * highest) { chosen = keys[k]; break; }
    }

    float y0 = s_nsdf[chosen - 1], y1 = s_nsdf[chosen], y2 = s_nsdf[chosen + 1];
    float denom = y0 - 2.0f * y1 + y2;
    float delta = fabsf(denom) > 1e-12f ? 0.5f * (y0 - y2) / denom : 0.0f;
    float peak = y1 - 0.25f * (y0 - y2) * delta;

    *freq = sample_rate / ((float)chosen + delta);
    *clarity = clampf(peak, 0.0f, 1.0f);
    return 1;
}

/* Median of up to 8 values (small insertion sort on a copy). */
static float median(const float *v, int n)
{
    float t[8];
    for (int i = 0; i < n; i++) {
        float x = v[i];
        int j = i;
        while (j > 0 && t[j - 1] > x) { t[j] = t[j - 1]; j--; }
        t[j] = x;
    }
    return (n & 1) ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2]);
}

#if defined(MT_SELFTEST) || !defined(__EMSCRIPTEN__)
/* A plucked-string-like tone: weak fundamental, strong 2nd and 3rd harmonics,
 * exponential decay, plus a little noise. Used by the demo and the self-test. */
static const float kPluckHarmonics[8] = { 0.35f, 1.0f, 0.7f, 0.45f, 0.3f, 0.2f, 0.12f, 0.08f };
#endif

/* ========================================================================
 * 3. Self-test (build with -DMT_SELFTEST, no raylib needed)
 * ===================================================================== */

#ifdef MT_SELFTEST

static float s_test_buf[MAX_PITCH_WINDOW];

static void synth_pluck(float *dst, int n, float sr, float freq, float t0, float noise, uint32_t *seed)
{
    double ph[8];
    for (int h = 0; h < 8; h++) ph[h] = frand(seed) * 2.0 * MT_PI;
    for (int i = 0; i < n; i++) {
        double t = t0 + (double)i / sr;
        double v = 0.0;
        for (int h = 0; h < 8; h++) v += kPluckHarmonics[h] * sin(ph[h] + 2.0 * MT_PI * freq * (h + 1) * t);
        dst[i] = (float)(0.2 * exp(-t / 1.6) * v) + noise * (frand(seed) * 2.0f - 1.0f);
    }
}

int main(void)
{
    const float rates[2] = { 44100.0f, 48000.0f };
    const float detunes[6] = { -37.0f, -12.5f, -4.2f, 0.0f, 2.5f, 18.0f };
    uint32_t seed = 1234;
    int failures = 0, checks = 0;
    float worst = 0.0f;

    /* Every open-string note of every tuning, once. */
    int notes[128], nnotes = 0;
    for (int m = 0; m < 128; m++) {
        int used = 0;
        for (int k = 0; k < NUM_TUNINGS; k++)
            for (int i = 0; i < 6; i++) used |= kTunings[k].midi[i] == m;
        if (used) notes[nnotes++] = m;
    }

    printf("micro-tuna self-test: McLeod pitch method on synthetic plucked strings\n\n");
    printf("  rate   note    detune   expected     measured   error   clarity\n");

    for (int r = 0; r < 2; r++) {
        float sr = rates[r];
        int n = pitch_window_for(sr);
        for (int s = 0; s < nnotes; s++) {
            char name[8];
            note_name((float)notes[s], 0, name, sizeof name);
            for (int d = 0; d < 6; d++) {
                float expected = midi_to_freq(notes[s] + detunes[d] / 100.0f);
                synth_pluck(s_test_buf, n, sr, expected, 0.3f, 0.002f, &seed);
                float f = 0.0f, c = 0.0f;
                int ok = mpm_detect(s_test_buf, n, sr, &f, &c);
                float err = ok ? 1200.0f * log2f(f / expected) : 1e9f;
                int pass = ok && c >= CLARITY_MIN && fabsf(err) < 1.0f;
                checks++;
                if (!pass) failures++;
                if (ok && fabsf(err) > worst) worst = fabsf(err);
                if (!pass || d == 0)
                    printf("  %5.0f  %-6s  %+6.1f  %8.3f Hz  %8.3f Hz  %+6.3f  %.3f  %s\n",
                           sr, name, detunes[d], expected, f, err, c, pass ? "ok" : "FAIL");
            }
        }
    }

    /* Silence must not produce a pitch. */
    memset(s_test_buf, 0, sizeof s_test_buf);
    {
        float f, c;
        checks++;
        if (mpm_detect(s_test_buf, 2048, 48000.0f, &f, &c)) { failures++; printf("  silence: FAIL (got %.2f Hz)\n", f); }
        else printf("  silence: ok (no pitch)\n");
    }

    /* White noise must not produce a confident pitch. */
    for (int i = 0; i < 2048; i++) s_test_buf[i] = 0.1f * (frand(&seed) * 2.0f - 1.0f);
    {
        float f = 0.0f, c = 0.0f;
        int ok = mpm_detect(s_test_buf, 2048, 48000.0f, &f, &c);
        checks++;
        if (ok && c >= CLARITY_MIN) { failures++; printf("  noise:   FAIL (%.2f Hz, clarity %.3f)\n", f, c); }
        else printf("  noise:   ok (clarity %.3f)\n", ok ? c : 0.0f);
    }

    /* Helpers: string assignment, note names, median. */
    {
        char sharp[8], flat[8], low[8];
        const float v[5] = { 3.0f, 1.0f, 100.0f, 2.0f, 4.0f };
        const Tuning *std = &kTunings[0], *dadgad = &kTunings[6];
        note_name(42.2f, 0, sharp, sizeof sharp);
        note_name(42.2f, 1, flat, sizeof flat);
        note_name(35.9f, 0, low, sizeof low);
        checks++;
        if (nearest_string(std, 40.3f) != 0 || nearest_string(std, 57.4f) != 4 || nearest_string(std, 61.6f) != 5 ||
            nearest_string(dadgad, 38.4f) != 0 || nearest_string(dadgad, 57.2f) != 4 ||
            strcmp(sharp, "F#2") != 0 || strcmp(flat, "Gb2") != 0 || strcmp(low, "C2") != 0 ||
            !has_accidental(42) || has_accidental(40) || strcmp(dadgad->name, "DADGAD") != 0 ||
            median(v, 5) != 3.0f || median(v, 4) != 2.5f ||
            fabsf(freq_to_midi(440.0f) - 69.0f) > 1e-4f) {
            failures++;
            printf("  helpers: FAIL\n");
        } else {
            printf("  helpers: ok\n");
        }
    }

    printf("\n%d/%d checks passed, worst pitch error %.3f cents\n", checks - failures, checks, worst);
    return failures ? 1 : 0;
}

#else /* !MT_SELFTEST: the application */

/* ========================================================================
 * 4. Audio input
 *
 * The web build talks to the browser through EM_JS. A listener for the
 * first tap or key press (a user gesture, which browsers require) creates an
 * AudioContext, asks for the microphone and taps the stream with an
 * AudioWorklet (ScriptProcessor as a fallback). Samples collect in a JS ring
 * buffer that C drains every frame with mt_audio_read().
 *
 * Audio state: 0 idle, 1 asking for the microphone, 2 running,
 *              3 suspended (needs a tap), -1 error (see mt_audio_error).
 * Errors:      1 permission denied, 2 no microphone, 3 unsupported or
 *              insecure page, 4 other.
 *
 * Note for editing the JS below: it passes through the C preprocessor, so use
 * only double-quoted strings and end every statement with a semicolon.
 * ===================================================================== */

#if defined(__EMSCRIPTEN__)

EM_JS(void, mt_audio_install, (), {
    if (window.mt) return;
    var mt = { state: 0, error: 0, ring: new Float32Array(65536), w: 0, r: 0, sr: 48000, ctx: null, stream: null };
    window.mt = mt;

    function push(buf) {
        var ring = mt.ring, mask = ring.length - 1;
        for (var i = 0; i < buf.length; i++) ring[(mt.w + i) & mask] = buf[i];
        mt.w += buf.length;
    }

    var workletCode =
        "class MtTap extends AudioWorkletProcessor {" +
        "  constructor() { super(); this.buf = new Float32Array(512); this.n = 0; }" +
        "  process(inputs) {" +
        "    var ch = inputs[0] && inputs[0][0];" +
        "    if (ch) for (var i = 0; i < ch.length; i++) {" +
        "      this.buf[this.n++] = ch[i];" +
        "      if (this.n === 512) { this.port.postMessage(this.buf.slice(0)); this.n = 0; }" +
        "    }" +
        "    return true;" +
        "  }" +
        "}" +
        "registerProcessor(\"mt-tap\", MtTap);";

    async function start() {
        if (mt.state === 1) return;
        if (mt.state === 2) {
            if (mt.ctx && mt.ctx.state !== "running") mt.ctx.resume();
            return;
        }
        mt.state = 1;
        mt.error = 0;
        try {
            var AC = window.AudioContext || window.webkitAudioContext;
            if (!window.isSecureContext || !AC || !navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
                mt.state = -1;
                mt.error = 3;
                return;
            }
            if (mt.ctx) { try { mt.ctx.close(); } catch (e) {} }
            var ctx = new AC({ latencyHint: "interactive" });
            mt.ctx = ctx;
            mt.sr = ctx.sampleRate;
            ctx.resume();

            var stream = await navigator.mediaDevices.getUserMedia({
                audio: { echoCancellation: false, noiseSuppression: false, autoGainControl: false },
                video: false
            });
            mt.stream = stream;
            var src = ctx.createMediaStreamSource(stream);
            var sink = ctx.createGain();
            sink.gain.value = 0;
            sink.connect(ctx.destination);

            if (ctx.audioWorklet && window.AudioWorkletNode) {
                var url = URL.createObjectURL(new Blob([workletCode], { type: "application/javascript" }));
                await ctx.audioWorklet.addModule(url);
                URL.revokeObjectURL(url);
                var node = new AudioWorkletNode(ctx, "mt-tap");
                node.port.onmessage = function (e) { push(e.data); };
                src.connect(node);
                node.connect(sink);
                mt.node = node;
            } else {
                var sp = ctx.createScriptProcessor(1024, 1, 1);
                sp.onaudioprocess = function (e) { push(e.inputBuffer.getChannelData(0)); };
                src.connect(sp);
                sp.connect(sink);
                mt.node = sp;
            }
            mt.r = mt.w;
            mt.state = 2;
        } catch (err) {
            var name = err && err.name;
            mt.state = -1;
            if (name === "NotAllowedError" || name === "SecurityError") mt.error = 1;
            else if (name === "NotFoundError" || name === "OverconstrainedError") mt.error = 2;
            else mt.error = 4;
        }
    }

    /* Presses on the canvas, queued for C. raylib only sees a press that lasts
     * into the next frame, and a quick trackpad tap can be shorter than that. */
    mt.clicks = [];
    window.addEventListener("pointerdown", function (e) {
        var cv = document.getElementById("canvas");
        if (!cv || e.button !== 0 || mt.state !== 2 || !mt.ctx || mt.ctx.state !== "running") return;
        var r = cv.getBoundingClientRect();
        if (r.width <= 0 || r.height <= 0 || mt.clicks.length >= 8) return;
        mt.clicks.push([(e.clientX - r.left) * cv.width / r.width, (e.clientY - r.top) * cv.height / r.height]);
    });

    var onGesture = function () { start(); };
    window.addEventListener("pointerdown", onGesture);
    window.addEventListener("touchend", onGesture);
    window.addEventListener("keydown", onGesture);
});

EM_JS(int, mt_audio_state, (), {
    var mt = window.mt;
    if (!mt) return 0;
    if (mt.state === 2 && mt.ctx && mt.ctx.state !== "running") return 3;
    return mt.state;
});

EM_JS(int, mt_audio_error, (), {
    return window.mt ? window.mt.error : 0;
});

EM_JS(double, mt_audio_sample_rate, (), {
    return window.mt ? window.mt.sr : 48000;
});

/* Copies up to max new samples into dst; returns how many. */
EM_JS(int, mt_audio_read, (float *dst, int max), {
    var mt = window.mt;
    if (!mt) return 0;
    var ring = mt.ring, mask = ring.length - 1;
    var avail = mt.w - mt.r;
    if (avail > ring.length) { mt.r = mt.w - ring.length; avail = ring.length; }
    var n = avail < max ? avail : max;
    var base = dst >> 2;
    for (var i = 0; i < n; i++) HEAPF32[base + i] = ring[(mt.r + i) & mask];
    mt.r += n;
    return n;
});

/* Takes the oldest queued press: writes its canvas position to xy[0..1], returns 1. */
EM_JS(int, mt_take_click, (float *xy), {
    var mt = window.mt;
    if (!mt || !mt.clicks || mt.clicks.length === 0) return 0;
    var c = mt.clicks.shift();
    HEAPF32[xy >> 2] = c[0];
    HEAPF32[(xy >> 2) + 1] = c[1];
    return 1;
});

/* Small settings kept in localStorage between visits (key 0: tuning, 1: chromatic). */
EM_JS(int, mt_pref_load, (int key, int fallback), {
    try {
        var v = window.localStorage.getItem("micro-tuna.pref" + key);
        if (v !== null && /^-?[0-9]+$/.test(v)) return parseInt(v, 10);
    } catch (e) {}
    return fallback;
});

EM_JS(void, mt_pref_save, (int key, int value), {
    try { window.localStorage.setItem("micro-tuna.pref" + key, String(value)); } catch (e) {}
});

EM_JS(int, mt_browser_width, (), { return window.innerWidth | 0; });
EM_JS(int, mt_browser_height, (), { return window.innerHeight | 0; });
/* The canvas backing size. Emscripten's GLFW resets it to its own stored window
 * size when devicePixelRatio changes (browser zoom), after raylib has already
 * resized for the window, so it can disagree with GetScreenWidth/Height. */
EM_JS(int, mt_canvas_width, (), { var c = document.getElementById("canvas"); return c ? c.width | 0 : 0; });
EM_JS(int, mt_canvas_height, (), { var c = document.getElementById("canvas"); return c ? c.height | 0 : 0; });

#else /* native desktop build: a synthetic guitar instead of a microphone */

#define DEMO_RATE 48000.0

static uint64_t g_demo_produced;

static void mt_audio_install(void) {}
static int mt_audio_state(void) { return 2; }
static int mt_audio_error(void) { return 0; }
static double mt_audio_sample_rate(void) { return DEMO_RATE; }
static int mt_pref_load(int key, int fallback) { (void)key; return fallback; }
static void mt_pref_save(int key, int value) { (void)key; (void)value; }

/* Plays each string in turn, starting out of tune and drifting into tune. */
static void demo_generate(float *dst, int n, float sr)
{
    static double note_t = 1e9;
    static int string = -1;
    static float detune0 = 0.0f;
    static double ph[8];
    static uint32_t seed = 4242;
    const double note_len = 3.5;

    for (int i = 0; i < n; i++) {
        if (note_t >= note_len) {
            string = (string + 1) % 6;
            note_t = 0.0;
            detune0 = (frand(&seed) * 2.0f - 1.0f) * 45.0f;
            for (int h = 0; h < 8; h++) ph[h] = frand(&seed) * 2.0 * MT_PI;
        }
        float cents = detune0 * expf(-(float)note_t / 1.1f);
        double f = midi_to_freq(kTunings[g_tuning].midi[string] + cents / 100.0f);
        double env = (1.0 - exp(-note_t * 200.0)) * exp(-note_t / 1.6);
        double v = 0.0;
        for (int h = 0; h < 8; h++) {
            v += kPluckHarmonics[h] * sin(ph[h]);
            ph[h] += 2.0 * MT_PI * f * (h + 1) / sr;
            if (ph[h] > 2.0 * MT_PI) ph[h] -= 2.0 * MT_PI;
        }
        dst[i] = (float)(0.25 * env * v) + 0.002f * (frand(&seed) * 2.0f - 1.0f);
        note_t += 1.0 / sr;
    }
}

static int mt_audio_read(float *dst, int max)
{
    uint64_t target = (uint64_t)(GetTime() * DEMO_RATE);
    if (target <= g_demo_produced) return 0;
    uint64_t want = target - g_demo_produced;
    if (want > (uint64_t)max) want = (uint64_t)max;
    demo_generate(dst, (int)want, (float)DEMO_RATE);
    g_demo_produced += want;
    return (int)want;
}

#endif

/* Input history shared by the tuner and the visualizers. */
static float    g_ring[RING_SIZE];
static uint64_t g_ring_w; /* total samples written */

static void ring_push(const float *x, int n)
{
    for (int i = 0; i < n; i++) g_ring[(g_ring_w + (uint64_t)i) & RING_MASK] = x[i];
    g_ring_w += (uint64_t)n;
}

/* Copies the newest n samples (n <= RING_SIZE) into dst, oldest first.
 * Zero-fills the start if fewer samples exist yet. */
static void ring_last(float *dst, int n)
{
    int have = g_ring_w < (uint64_t)n ? (int)g_ring_w : n;
    int pad = n - have;
    for (int i = 0; i < pad; i++) dst[i] = 0.0f;
    uint64_t start = g_ring_w - (uint64_t)have;
    for (int i = 0; i < have; i++) dst[pad + i] = g_ring[(start + (uint64_t)i) & RING_MASK];
}

/* ========================================================================
 * 5. Tuner state
 * ===================================================================== */

#define HIST_LEN 5

typedef struct {
    float  sample_rate;
    int    window;              /* pitch analysis window (samples) */

    float  level_db;            /* input level (dBFS RMS) */
    float  hist[HIST_LEN];      /* recent raw readings as MIDI numbers */
    int    hist_count, hist_pos;

    int    has_pitch;           /* a reading is being shown (live or held) */
    double last_pitch_time;     /* when the last good reading arrived */
    float  midi;                /* smoothed pitch as a fractional MIDI note */
    float  freq;                /* same, in Hz */
    int    string;              /* nearest string of the current tuning, 0 = lowest */
    int    target;              /* MIDI note the cents refer to: the string's note, or in
                                   chromatic mode the nearest semitone */
    int    on_string;           /* target is that string's own note */
    float  cents;               /* offset from target */

    float  needle;              /* displayed needle position (cents, eased) */
    float  in_tune_time[6];     /* how long each string has held in tune */
    int    tuned[6];            /* strings already marked as tuned */
} Tuner;

static Tuner g_tuner;

static void tuner_init(Tuner *t, float sample_rate)
{
    memset(t, 0, sizeof *t);
    t->sample_rate = sample_rate;
    t->window = pitch_window_for(sample_rate);
    t->level_db = -120.0f;
}

/* Works out string, target and cents from the current pitch, tuning and mode. */
static void tuner_retarget(Tuner *t)
{
    const Tuning *tu = &kTunings[g_tuning];
    t->string = nearest_string(tu, t->midi);
    t->target = g_chromatic ? (int)lrintf(t->midi) : tu->midi[t->string];
    t->on_string = t->target == tu->midi[t->string];
    t->cents = (t->midi - (float)t->target) * 100.0f;
}

static int tuner_fresh(const Tuner *t, double now)
{
    return t->has_pitch && (now - t->last_pitch_time) < FRESH_SECONDS;
}

/* Runs pitch detection on the newest window of samples.
 * dt is the time since the last analysis; smoothing is time-based so it
 * behaves the same at any frame rate. */
static void tuner_analyze(Tuner *t, const float *x, double now, float dt)
{
    double sum = 0.0;
    for (int i = 0; i < t->window; i++) sum += (double)x[i] * x[i];
    t->level_db = 10.0f * log10f((float)(sum / t->window) + 1e-12f);

    float f = 0.0f, clarity = 0.0f;
    int ok = t->level_db > GATE_DB && mpm_detect(x, t->window, t->sample_rate, &f, &clarity);

    if (ok && clarity >= CLARITY_MIN && f >= MIN_FREQ && f <= MAX_FREQ) {
        /* After a gap, start a fresh history so the old note does not linger. */
        if (now - t->last_pitch_time > 0.15) t->hist_count = 0;

        t->hist[t->hist_pos] = freq_to_midi(f);
        t->hist_pos = (t->hist_pos + 1) % HIST_LEN;
        if (t->hist_count < HIST_LEN) t->hist_count++;

        float med = median(t->hist, t->hist_count);
        if (!t->has_pitch || fabsf(med - t->midi) > 0.5f) t->midi = med;  /* new note: jump */
        else t->midi += (med - t->midi) * (1.0f - expf(-dt / 0.05f));     /* same note: smooth */

        t->has_pitch = 1;
        t->last_pitch_time = now;
        t->freq = midi_to_freq(t->midi);
        tuner_retarget(t);
    } else if (t->has_pitch && now - t->last_pitch_time > HOLD_SECONDS) {
        t->has_pitch = 0;
        t->hist_count = 0;
    }
}

/* Per-frame bookkeeping: needle easing and the in-tune markers. */
static void tuner_update(Tuner *t, double now, float dt)
{
    int fresh = tuner_fresh(t, now);
    float target = t->has_pitch ? clampf(t->cents, -50.0f, 50.0f) : 0.0f;
    float k = 1.0f - expf(-dt * (fresh ? 14.0f : 2.5f));
    t->needle += (target - t->needle) * k;

    if (!fresh) return;
    int s = t->string;
    for (int i = 0; i < 6; i++)
        if (i != s) t->in_tune_time[i] = 0.0f;

    /* Chromatic mode, and a note that is not this string's: leave its marker alone. */
    if (!t->on_string) {
        t->in_tune_time[s] = 0.0f;
        return;
    }

    if (fabsf(t->cents) < IN_TUNE_CENTS) {
        t->in_tune_time[s] += dt;
        if (t->in_tune_time[s] >= IN_TUNE_HOLD) t->tuned[s] = 1;
    } else {
        t->in_tune_time[s] = 0.0f;
        if (fabsf(t->cents) > OUT_OF_TUNE_CENTS) t->tuned[s] = 0;
    }
}

static void tuner_reset_marks(Tuner *t)
{
    memset(t->tuned, 0, sizeof t->tuned);
    memset(t->in_tune_time, 0, sizeof t->in_tune_time);
}

static void set_tuning(int index)
{
    g_tuning = ((index % NUM_TUNINGS) + NUM_TUNINGS) % NUM_TUNINGS;
    tuner_reset_marks(&g_tuner);
    if (g_tuner.has_pitch) tuner_retarget(&g_tuner);
    mt_pref_save(0, g_tuning);
}

static void set_chromatic(int on)
{
    g_chromatic = on != 0;
    if (g_tuner.has_pitch) tuner_retarget(&g_tuner);
    mt_pref_save(1, g_chromatic);
}

/* Spectrum: Hann-windowed FFT with peak-hold that falls slowly. */
static float s_spec_re[SPEC_N], s_spec_im[SPEC_N];
static float g_spec_win[SPEC_N];
static float g_spec_win_sum;
static float g_spec_db[SPEC_N / 2];

static void spectrum_init(void)
{
    g_spec_win_sum = 0.0f;
    for (int i = 0; i < SPEC_N; i++) {
        g_spec_win[i] = 0.5f - 0.5f * cosf(2.0f * (float)MT_PI * i / (SPEC_N - 1));
        g_spec_win_sum += g_spec_win[i];
    }
    for (int k = 0; k < SPEC_N / 2; k++) g_spec_db[k] = -120.0f;
}

static void spectrum_update(const float *x, float dt)
{
    for (int i = 0; i < SPEC_N; i++) { s_spec_re[i] = x[i] * g_spec_win[i]; s_spec_im[i] = 0.0f; }
    fft(s_spec_re, s_spec_im, SPEC_N, 0);
    float norm = 2.0f / g_spec_win_sum;
    float fall = 45.0f * dt; /* dB per frame */
    for (int k = 0; k < SPEC_N / 2; k++) {
        float mag = sqrtf(s_spec_re[k] * s_spec_re[k] + s_spec_im[k] * s_spec_im[k]) * norm;
        float db = 20.0f * log10f(mag + 1e-9f);
        float held = g_spec_db[k] - fall;
        g_spec_db[k] = db > held ? db : held;
    }
}

/* ========================================================================
 * 6. Drawing helpers (see STYLE.md)
 * ===================================================================== */

static const Color COL_INK       = {  12,   8,   5, 255 };
static const Color COL_UMBER     = {  42,  26,  12, 255 };
static const Color COL_BRASS     = { 224, 168,  72, 255 };
static const Color COL_EMBER     = { 214, 112,  42, 255 };
static const Color COL_PARCHMENT = { 222, 202, 168, 255 };
static const Color COL_WALNUT    = { 140, 112,  80, 255 };
static const Color COL_RULE      = {  96,  70,  44, 255 };
static const Color COL_SAGE      = { 156, 190,  90, 255 };
static const Color COL_AMBER     = { 226, 170,  60, 255 };
static const Color COL_RUST      = { 196,  78,  46, 255 };

static Color state_color(float cents)
{
    float a = fabsf(cents);
    if (a < IN_TUNE_CENTS) return COL_SAGE;
    if (a < OUT_OF_TUNE_CENTS) return COL_AMBER;
    return COL_RUST;
}

typedef enum { FONT_DISPLAY, FONT_BODY } FontRole;
typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;

static Font g_fonts[2];
static int  g_font_custom[2];

static void load_fonts(void)
{
    const char *paths[2] = { "assets/fonts/display.ttf", "assets/fonts/body.ttf" };
    const int   sizes[2] = { 128, 64 };
    for (int i = 0; i < 2; i++) {
        g_font_custom[i] = FileExists(paths[i]);
        if (g_font_custom[i]) {
            g_fonts[i] = LoadFontEx(paths[i], sizes[i], NULL, 0);
            SetTextureFilter(g_fonts[i].texture, TEXTURE_FILTER_BILINEAR);
        } else {
            g_fonts[i] = GetFontDefault();
        }
    }
}

static float text_spacing(FontRole role, float size)
{
    return g_font_custom[role] ? size * 0.01f : size / 10.0f;
}

static float text_width(FontRole role, const char *s, float size)
{
    return MeasureTextEx(g_fonts[role], s, size, text_spacing(role, size)).x;
}

static void draw_text(FontRole role, const char *s, float x, float y, float size, Color c, Align al)
{
    /* Below 10 px text is unreadable; the built-in pixel font also needs whole sizes. */
    size = fmaxf(10.0f, g_font_custom[role] ? size : roundf(size));
    if (al != ALIGN_LEFT) {
        float w = text_width(role, s, size);
        x -= al == ALIGN_CENTER ? w * 0.5f : w;
    }
    DrawTextEx(g_fonts[role], s, (Vector2){ roundf(x), roundf(y) }, size, text_spacing(role, size), c);
}

/* Text with a soft halo behind it. */
static void draw_text_glow(FontRole role, const char *s, float x, float y, float size, Color c, Align al)
{
    float o = fmaxf(1.0f, size * 0.03f);
    Color halo = Fade(c, 0.10f);
    draw_text(role, s, x - o, y, size, halo, al);
    draw_text(role, s, x + o, y, size, halo, al);
    draw_text(role, s, x, y - o, size, halo, al);
    draw_text(role, s, x, y + o, size, halo, al);
    draw_text(role, s, x, y, size, c, al);
}

static Texture2D g_tex_cloud, g_tex_grain;

static void init_textures(void)
{
    Image cloud = GenImagePerlinNoise(512, 512, 37, 11, 3.0f);
    g_tex_cloud = LoadTextureFromImage(cloud);
    UnloadImage(cloud);
    SetTextureFilter(g_tex_cloud, TEXTURE_FILTER_BILINEAR);

    Image grain = GenImageWhiteNoise(128, 128, 0.5f);
    g_tex_grain = LoadTextureFromImage(grain);
    UnloadImage(grain);
    SetTextureWrap(g_tex_grain, TEXTURE_WRAP_REPEAT);
}

/* Ink, a lamp glow from the top left, mottled texture, grain, vignette. */
static void draw_background(int w, int h)
{
    ClearBackground(COL_INK);
    DrawCircleGradient((int)(w * 0.18f), (int)(h * 0.12f), fmaxf((float)w, (float)h) * 0.95f, COL_UMBER, COL_INK);

    DrawTexturePro(g_tex_cloud, (Rectangle){ 0, 0, 512, 512 }, (Rectangle){ 0, 0, (float)w, (float)h },
                   (Vector2){ 0, 0 }, 0.0f, (Color){ 150, 96, 45, 40 });
    DrawTexturePro(g_tex_grain, (Rectangle){ 0, 0, (float)w, (float)h }, (Rectangle){ 0, 0, (float)w, (float)h },
                   (Vector2){ 0, 0 }, 0.0f, (Color){ 255, 230, 200, 10 });

    int v = (int)(fminf((float)w, (float)h) * 0.22f);
    DrawRectangleGradientV(0, 0, w, v, Fade(BLACK, 0.55f), BLANK);
    DrawRectangleGradientV(0, h - v, w, v, BLANK, Fade(BLACK, 0.65f));
    DrawRectangleGradientH(0, 0, v, h, Fade(BLACK, 0.5f), BLANK);
    DrawRectangleGradientH(w - v, 0, v, h, BLANK, Fade(BLACK, 0.5f));
}

/* Ornamental divider: tapered lines, rings and a diamond. */
static void draw_flourish(float cx, float y, float half, float s, Color c)
{
    float gap = 16.0f * s;
    for (int side = -1; side <= 1; side += 2) {
        const int segs = 8;
        for (int i = 0; i < segs; i++) {
            float a0 = gap + (half - gap) * i / segs;
            float a1 = gap + (half - gap) * (i + 1) / segs;
            DrawLineEx((Vector2){ cx + side * a0, y }, (Vector2){ cx + side * a1, y },
                       fmaxf(1.0f, 1.2f * s), Fade(c, 0.9f * (1.0f - (float)i / segs)));
        }
        DrawRing((Vector2){ cx + side * (gap - 1.0f * s), y - 4.0f * s }, 2.6f * s, 3.8f * s, 0, 360, 20, c);
        DrawCircleV((Vector2){ cx + side * half * 0.55f, y }, 1.8f * s, Fade(c, 0.6f));
    }
    DrawPoly((Vector2){ cx, y }, 4, 6.0f * s, 0.0f, c);
    DrawPoly((Vector2){ cx, y }, 4, 2.4f * s, 0.0f, COL_INK);
}

/* Framed panel with a heading above it. */
static void draw_panel(Rectangle r, const char *title, float s)
{
    draw_text(FONT_DISPLAY, title, r.x + 2.0f * s, r.y - 26.0f * s, 22.0f * s, COL_EMBER, ALIGN_LEFT);
    DrawRectangleRec(r, Fade(BLACK, 0.28f));
    DrawRectangleLinesEx(r, 1.0f, Fade(COL_RULE, 0.9f));
    float in = 4.0f * s;
    DrawRectangleLinesEx((Rectangle){ r.x + in, r.y + in, r.width - 2 * in, r.height - 2 * in }, 1.0f, Fade(COL_RULE, 0.35f));
    Vector2 corners[4] = { { r.x, r.y }, { r.x + r.width, r.y }, { r.x, r.y + r.height }, { r.x + r.width, r.y + r.height } };
    for (int i = 0; i < 4; i++) DrawPoly(corners[i], 4, 3.5f * s, 0.0f, Fade(COL_BRASS, 0.8f));
}

static Vector2 polar(Vector2 c, float r, float deg)
{
    return (Vector2){ c.x + cosf(deg * DEG2RAD) * r, c.y + sinf(deg * DEG2RAD) * r };
}

/* ========================================================================
 * 7. Screens
 * ===================================================================== */

#define GAUGE_SWEEP 60.0f /* degrees from 0 to +-50 cents */

static float cents_to_angle(float c) { return -90.0f + c * (GAUGE_SWEEP / 50.0f); }

static void draw_gauge(Vector2 hub, float R, const Tuner *t, double now, float s)
{
    int fresh = tuner_fresh(t, now);

    /* Arc, in-tune zone, ticks. */
    DrawRing(hub, R - 2.0f * s, R, cents_to_angle(-50), cents_to_angle(50), 96, COL_RULE);
    DrawRing(hub, R - 12.0f * s, R + 3.0f * s, cents_to_angle(-IN_TUNE_CENTS), cents_to_angle(IN_TUNE_CENTS), 16,
             Fade(COL_SAGE, fresh && fabsf(t->cents) < IN_TUNE_CENTS ? 0.85f : 0.40f));
    for (int c = -50; c <= 50; c += 5) {
        int major = c % 25 == 0, mid = c % 10 == 0;
        float len = (major ? 18.0f : (mid ? 11.0f : 6.0f)) * s;
        float a = cents_to_angle((float)c);
        DrawLineEx(polar(hub, R - 4.0f * s, a), polar(hub, R - 4.0f * s - len, a),
                   (major ? 2.2f : 1.2f) * s, major ? COL_BRASS : COL_WALNUT);
        if (major) {
            Vector2 p = polar(hub, R + 18.0f * s, a);
            draw_text(FONT_BODY, c == 0 ? "0" : TextFormat("%+d", c), p.x, p.y - 8.0f * s, 16.0f * s, COL_WALNUT, ALIGN_CENTER);
        }
    }
    Vector2 lo = polar(hub, R * 0.80f, cents_to_angle(-50)), hi = polar(hub, R * 0.80f, cents_to_angle(50));
    draw_text(FONT_DISPLAY, "flat", lo.x + 6.0f * s, lo.y + 6.0f * s, 18.0f * s, COL_EMBER, ALIGN_CENTER);
    draw_text(FONT_DISPLAY, "sharp", hi.x - 6.0f * s, hi.y + 6.0f * s, 18.0f * s, COL_EMBER, ALIGN_CENTER);

    /* Needle with a glow, and the hub. */
    Color nc = t->has_pitch ? state_color(t->cents) : COL_WALNUT;
    if (t->has_pitch && !fresh) nc = Fade(nc, 0.6f);
    float a = cents_to_angle(clampf(t->needle, -50.0f, 50.0f));
    Vector2 tip = polar(hub, R - 10.0f * s, a), tail = polar(hub, -R * 0.10f, a);
    DrawLineEx(tail, tip, 9.0f * s, Fade(nc, 0.12f));
    DrawLineEx(tail, tip, 2.6f * s, nc);
    DrawCircleV(hub, 10.0f * s, Fade(COL_BRASS, 0.85f));
    DrawCircleV(hub, 6.0f * s, COL_INK);
    DrawCircleV(hub, 2.5f * s, COL_BRASS);
}

static void draw_readout(float cx, float y, float R, const Tuner *t, double now, float s)
{
    float big = fmaxf(36.0f * s, R * 0.40f);
    if (!t->has_pitch) {
        draw_text_glow(FONT_DISPLAY, "pluck a string", cx, y + big * 0.25f, big * 0.55f, COL_EMBER, ALIGN_CENTER);
        float pulse = 0.5f + 0.5f * sinf((float)now * 2.4f);
        draw_text(FONT_BODY, "listening...", cx, y + big * 0.25f + big * 0.70f, 18.0f * s,
                  Fade(COL_WALNUT, 0.55f + 0.45f * pulse), ALIGN_CENTER);
        return;
    }

    int fresh = tuner_fresh(t, now);
    Color sc = state_color(t->cents);
    float alpha = fresh ? 1.0f : 0.6f;

    int flats = kTunings[g_tuning].flats;
    char target[8], other[8];
    note_name((float)t->target, flats, target, sizeof target);
    draw_text_glow(FONT_DISPLAY, target, cx, y, big, Fade(COL_PARCHMENT, alpha), ALIGN_CENTER);
    y += big * 1.02f;

    /* String mode: the note actually heard. Chromatic mode: the other name of a black key. */
    const char *info = TextFormat("%.1f Hz   %+.1f cents", t->freq, t->cents);
    if (!g_chromatic) {
        note_name(t->midi, flats, other, sizeof other);
        info = TextFormat("%s   (%s)", info, other);
    } else if (has_accidental(t->target)) {
        note_name((float)t->target, !flats, other, sizeof other);
        info = TextFormat("%s   (= %s)", info, other);
    }
    draw_text(FONT_BODY, info, cx, y, 18.0f * s, Fade(COL_PARCHMENT, 0.85f * alpha), ALIGN_CENTER);
    y += 26.0f * s;

    const char *hint = fabsf(t->cents) < IN_TUNE_CENTS ? "in tune" : (t->cents < 0 ? "tune up" : "tune down");
    draw_text(FONT_DISPLAY, hint, cx, y, 24.0f * s, Fade(sc, alpha), ALIGN_CENTER);
}

static void draw_strings(Rectangle r, const Tuner *t, double now, float s)
{
    float slot = r.width / 6.0f;
    float rad = fminf(slot * 0.30f, r.height * 0.34f);
    int fresh = tuner_fresh(t, now);
    const Tuning *tu = &kTunings[g_tuning];
    for (int i = 0; i < 6; i++) {
        Vector2 c = { r.x + slot * (i + 0.5f), r.y + r.height * 0.40f };
        int active = t->has_pitch && t->string == i && t->on_string;
        Color ring = t->tuned[i] ? COL_SAGE : (active ? COL_BRASS : COL_RULE);

        if (active) DrawCircleGradient((int)c.x, (int)c.y, rad * 1.9f, Fade(COL_BRASS, fresh ? 0.22f : 0.10f), Fade(COL_BRASS, 0.0f));
        DrawCircleV(c, rad, Fade(BLACK, 0.45f));
        if (t->tuned[i]) DrawCircleV(c, rad, Fade(COL_SAGE, 0.16f));
        DrawRing(c, rad - (active ? 2.5f : 1.5f) * s, rad, 0, 360, 48, ring);

        if (active && !t->tuned[i] && t->in_tune_time[i] > 0.0f) {
            float p = clampf(t->in_tune_time[i] / IN_TUNE_HOLD, 0.0f, 1.0f);
            DrawRing(c, rad + 2.5f * s, rad + 5.0f * s, -90.0f, -90.0f + 360.0f * p, 48, COL_SAGE);
        }

        Color label = t->tuned[i] ? COL_SAGE : (active ? COL_BRASS : COL_PARCHMENT);
        float size = rad * 0.72f;
        char name[8];
        note_name((float)tu->midi[i], tu->flats, name, sizeof name);
        draw_text(FONT_DISPLAY, name, c.x, c.y - size * 0.5f, size, label, ALIGN_CENTER);
        draw_text(FONT_BODY, TextFormat("%d", 6 - i), c.x, c.y + rad + 6.0f * s, 14.0f * s, COL_WALNUT, ALIGN_CENTER);
    }
}

static float g_scope_buf[RING_SIZE / 2];
static float g_scope_gain = 1.0f;

static void draw_scope(Rectangle r, const Tuner *t, float s)
{
    draw_panel(r, "Oscilloscope", s);
    float pad = 10.0f * s;
    Rectangle in = { r.x + pad, r.y + pad, r.width - 2 * pad, r.height - 2 * pad };
    float sr = t->sample_rate;
    float mid = in.y + in.height * 0.5f;

    /* Grid: center line and a tick every 5 ms. */
    const float span_ms = 30.0f;
    DrawLineEx((Vector2){ in.x, mid }, (Vector2){ in.x + in.width, mid }, 1.0f, Fade(COL_RULE, 0.7f));
    for (float ms = 5.0f; ms < span_ms; ms += 5.0f) {
        float x = in.x + in.width * ms / span_ms;
        DrawLineEx((Vector2){ x, in.y }, (Vector2){ x, in.y + in.height }, 1.0f, Fade(COL_RULE, 0.25f));
    }
    draw_text(FONT_BODY, "30 ms", in.x + in.width, in.y + in.height - 16.0f * s, 14.0f * s, COL_WALNUT, ALIGN_RIGHT);
    if (sr <= 0.0f) return;

    /* Trigger on the steepest rising zero crossing within one long period. */
    int span = (int)(sr * span_ms / 1000.0f);
    int search = (int)(sr / MIN_FREQ);
    if (span + search > (int)(sizeof g_scope_buf / sizeof g_scope_buf[0])) return;
    ring_last(g_scope_buf, span + search);
    int trig = 0;
    float best = 0.0f;
    for (int i = 1; i < search; i++) {
        if (g_scope_buf[i - 1] < 0.0f && g_scope_buf[i] >= 0.0f) {
            float slope = g_scope_buf[i] - g_scope_buf[i - 1];
            if (slope > best) { best = slope; trig = i; }
        }
    }

    float peak = 1e-4f;
    for (int i = 0; i < span; i++) peak = fmaxf(peak, fabsf(g_scope_buf[trig + i]));
    float target_gain = clampf(0.85f / peak, 1.0f, 60.0f);
    g_scope_gain += (target_gain - g_scope_gain) * 0.08f;

    enum { MAX_POINTS = 2048 };
    static Vector2 pts[MAX_POINTS];
    int n = (int)in.width;
    if (n > MAX_POINTS) n = MAX_POINTS;
    if (n < 2) return;
    for (int x = 0; x < n; x++) {
        float pos = trig + (float)x * (span - 1) / (n - 1);
        int i0 = (int)pos;
        float fr = pos - i0;
        float v = g_scope_buf[i0] * (1.0f - fr) + g_scope_buf[i0 + 1] * fr;
        v = clampf(v * g_scope_gain, -1.0f, 1.0f);
        pts[x] = (Vector2){ in.x + x, mid - v * in.height * 0.46f };
    }
    DrawSplineLinear(pts, n, 5.0f * s, Fade(COL_BRASS, 0.12f));
    DrawSplineLinear(pts, n, 1.6f * s, COL_BRASS);
}

static void draw_spectrum(Rectangle r, const Tuner *t, double now, float s)
{
    draw_panel(r, "Spectrum", s);
    float pad = 10.0f * s;
    Rectangle in = { r.x + pad, r.y + pad + 14.0f * s, r.width - 2 * pad, r.height - 2 * pad - 30.0f * s };
    const float fmin = 50.0f, fmax = 2000.0f, dbmin = -100.0f, dbmax = -10.0f;
    float lr = logf(fmax / fmin);
    float bottom = in.y + in.height;

    /* String guides and frequency labels. */
    const Tuning *tu = &kTunings[g_tuning];
    for (int i = 0; i < 6; i++) {
        float f = midi_to_freq((float)tu->midi[i]);
        float x = in.x + in.width * logf(f / fmin) / lr;
        char name[8];
        note_name((float)tu->midi[i], tu->flats, name, sizeof name);
        DrawLineEx((Vector2){ x, in.y }, (Vector2){ x, bottom }, 1.0f, Fade(COL_RULE, 0.55f));
        draw_text(FONT_BODY, name, x, in.y - 16.0f * s, 13.0f * s, COL_WALNUT, ALIGN_CENTER);
    }
    const float marks[4] = { 100.0f, 200.0f, 500.0f, 1000.0f };
    const char *mark_names[4] = { "100 Hz", "200", "500", "1 kHz" };
    for (int i = 0; i < 4; i++) {
        float x = in.x + in.width * logf(marks[i] / fmin) / lr;
        draw_text(FONT_BODY, mark_names[i], x, bottom + 4.0f * s, 13.0f * s, COL_WALNUT, ALIGN_CENTER);
    }
    if (t->sample_rate <= 0.0f) return;

    /* Magnitude per pixel column, log frequency axis. */
    enum { MAX_POINTS = 2048 };
    static Vector2 pts[MAX_POINTS];
    int n = (int)in.width;
    if (n > MAX_POINTS) n = MAX_POINTS;
    if (n < 2) return;
    float bin_hz = t->sample_rate / SPEC_N;
    for (int x = 0; x < n; x++) {
        float f0 = fmin * expf(lr * x / (n - 1));
        float f1 = fmin * expf(lr * (x + 1) / (n - 1));
        float b0 = f0 / bin_hz, b1 = f1 / bin_hz;
        int k0 = (int)b0, k1 = (int)b1;
        float db;
        if (k1 - k0 >= 2) {
            db = -200.0f;
            for (int k = k0; k <= k1 && k < SPEC_N / 2; k++) db = fmaxf(db, g_spec_db[k]);
        } else {
            float fr = b0 - k0;
            int ka = k0 < SPEC_N / 2 - 1 ? k0 : SPEC_N / 2 - 2;
            db = g_spec_db[ka] * (1.0f - fr) + g_spec_db[ka + 1] * fr;
        }
        float v = clampf((db - dbmin) / (dbmax - dbmin), 0.0f, 1.0f);
        float y = bottom - v * in.height;
        pts[x] = (Vector2){ in.x + x, y };
        if (v > 0.0f) DrawRectangleGradientV((int)(in.x + x), (int)y, 1, (int)(bottom - y) + 1, Fade(COL_EMBER, 0.45f), Fade(COL_EMBER, 0.04f));
    }
    DrawSplineLinear(pts, n, 1.4f * s, Fade(COL_BRASS, 0.9f));

    /* Detected pitch. */
    if (t->has_pitch && t->freq > fmin && t->freq < fmax) {
        float x = in.x + in.width * logf(t->freq / fmin) / lr;
        Color c = Fade(state_color(t->cents), tuner_fresh(t, now) ? 0.9f : 0.45f);
        DrawLineEx((Vector2){ x, in.y }, (Vector2){ x, bottom }, 1.6f * s, c);
    }
}

static float ui_scale(int w, int h)
{
    return clampf(fminf((float)w, (float)h) / 720.0f, 0.55f, 2.2f);
}

/* ---- Controls: tuning picker, string/chromatic switch, reset ----------- */

static int       g_menu_open;      /* the tuning list is showing */
static Rectangle g_menu_button;    /* where the tuning button was drawn */

/* Space-separated note names of a tuning, e.g. "D A D G A D". */
static const char *tuning_notes(const Tuning *tu)
{
    return TextFormat("%s %s %s %s %s %s", pitch_name(tu->midi[0], tu->flats), pitch_name(tu->midi[1], tu->flats),
                      pitch_name(tu->midi[2], tu->flats), pitch_name(tu->midi[3], tu->flats),
                      pitch_name(tu->midi[4], tu->flats), pitch_name(tu->midi[5], tu->flats));
}

/* This frame's press, if any (see poll_click). */
static int     g_click;
static Vector2 g_click_pos;

static void poll_click(void)
{
#if defined(__EMSCRIPTEN__)
    float xy[2];
    g_click = mt_take_click(xy);
    g_click_pos = (Vector2){ xy[0], xy[1] };
#else
    g_click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    g_click_pos = GetMousePosition();
#endif
}

static int clicked(Rectangle r)
{
    return g_click && CheckCollisionPointRec(g_click_pos, r);
}

/* A framed button. selected fills it; enabled = 0 ignores the mouse. Returns 1 when clicked. */
static int ui_button(Rectangle b, const char *label, float size, int selected, int enabled)
{
    int hover = enabled && CheckCollisionPointRec(GetMousePosition(), b);
    if (selected) DrawRectangleRec(b, Fade(COL_BRASS, 0.16f));
    DrawRectangleLinesEx(b, 1.0f, selected || hover ? COL_BRASS : COL_RULE);
    Color c = selected ? COL_BRASS : (hover ? COL_PARCHMENT : COL_WALNUT);
    draw_text(FONT_BODY, label, b.x + b.width * 0.5f, b.y + (b.height - size) * 0.5f, size, c, ALIGN_CENTER);
    return enabled && clicked(b);
}

/* Draws the header and the control row; returns the bottom edge. */
static float draw_header(int w, float s, float m)
{
    float title = 46.0f * s;
    float tag = fmaxf(10.0f, 17.0f * s);
    const char *tagline = "tune your guitar anywhere";
    draw_text_glow(FONT_DISPLAY, "micro-tuna", m, m, title, COL_BRASS, ALIGN_LEFT);
    draw_text(FONT_DISPLAY, tagline, m + 2.0f * s, m + title * 1.02f, tag, COL_EMBER, ALIGN_LEFT);

    float rx = (float)w - m;
    draw_text(FONT_BODY, TextFormat("A4 = %.0f Hz", g_a4), rx, m + 4.0f * s, 16.0f * s, COL_WALNUT, ALIGN_RIGHT);
    float head_bottom = m + title * 1.02f + tag;

    /* Control sizes. The tuning button is as wide as the longest name, so it never jumps. */
    float size = fmaxf(10.0f, 16.0f * s);
    float pad = 10.0f * s, gap = 10.0f * s, arrow = size * 0.9f;
    float bh = size + 12.0f * s;
    float tw = 0.0f;
    for (int i = 0; i < NUM_TUNINGS; i++) tw = fmaxf(tw, text_width(FONT_BODY, kTunings[i].name, size));
    tw += 2.0f * pad + arrow;
    float mw0 = text_width(FONT_BODY, "strings", size) + 2.0f * pad;
    float mw1 = text_width(FONT_BODY, "chromatic", size) + 2.0f * pad;
    float rw = text_width(FONT_BODY, "reset", size) + 2.0f * pad;
    float row2w = mw0 + mw1 + gap + rw;
    float total = tw + gap + row2w;

    /* Wide screens: right-aligned beside the title. Narrow: centered below it,
     * on two lines if one is not enough. */
    float leftw = fmaxf(text_width(FONT_DISPLAY, "micro-tuna", title), text_width(FONT_DISPLAY, tagline, tag));
    float x1, y1, x2, y2, bottom;
    if (m + leftw + 30.0f * s + total <= rx) {
        x1 = rx - total;
        y1 = y2 = head_bottom - bh;
        x2 = x1 + tw + gap;
        bottom = head_bottom;
    } else if (total <= w - 2.0f * m) {
        x1 = (w - total) * 0.5f;
        y1 = y2 = head_bottom + 10.0f * s;
        x2 = x1 + tw + gap;
        bottom = y1 + bh + 6.0f * s;
    } else {
        x1 = (w - tw) * 0.5f;
        y1 = head_bottom + 10.0f * s;
        x2 = (w - row2w) * 0.5f;
        y2 = y1 + bh + 8.0f * s;
        bottom = y2 + bh + 6.0f * s;
    }

    /* Clicks go to the tuning list while it is open; only its own button stays live. */
    int enabled = !g_menu_open;

    Rectangle tb = { x1, y1, tw, bh };
    g_menu_button = tb;
    int hover = CheckCollisionPointRec(GetMousePosition(), tb);
    DrawRectangleLinesEx(tb, 1.0f, hover || g_menu_open ? COL_BRASS : COL_RULE);
    draw_text(FONT_BODY, kTunings[g_tuning].name, tb.x + pad, tb.y + (bh - size) * 0.5f, size,
              hover || g_menu_open ? COL_PARCHMENT : COL_BRASS, ALIGN_LEFT);
    {
        float ax = tb.x + tb.width - pad - arrow * 0.5f, ay = tb.y + bh * 0.5f, a = arrow * 0.32f;
        Vector2 p0 = { ax - a, ay - a * 0.5f }, p1 = { ax, ay + a * 0.6f }, p2 = { ax + a, ay - a * 0.5f };
        if (g_menu_open) { p0.y = ay + a * 0.5f; p1.y = ay - a * 0.6f; p2.y = ay + a * 0.5f; }
        if (g_menu_open) DrawTriangle(p0, p2, p1, COL_BRASS);
        else DrawTriangle(p0, p1, p2, COL_BRASS);
    }
    if (clicked(tb)) g_menu_open = !g_menu_open;

    if (ui_button((Rectangle){ x2, y2, mw0, bh }, "strings", size, !g_chromatic, enabled)) set_chromatic(0);
    if (ui_button((Rectangle){ x2 + mw0, y2, mw1, bh }, "chromatic", size, g_chromatic, enabled)) set_chromatic(1);
    if (ui_button((Rectangle){ x2 + mw0 + mw1 + gap, y2, rw, bh }, "reset", size, 0, enabled)) tuner_reset_marks(&g_tuner);
    return bottom;
}

/* The list of tunings under the tuning button. was_open: it was open before this
 * frame's clicks, so a click now is meant for it (or closes it). */
static void draw_tuning_menu(int w, int h, float s, int was_open)
{
    float size = fmaxf(10.0f, 16.0f * s);
    float pad = 12.0f * s, row = size + 14.0f * s;
    float namew = 0.0f, notesw = 0.0f;
    for (int i = 0; i < NUM_TUNINGS; i++) {
        namew = fmaxf(namew, text_width(FONT_BODY, kTunings[i].name, size));
        notesw = fmaxf(notesw, text_width(FONT_BODY, tuning_notes(&kTunings[i]), size));
    }
    float mw = fmaxf(g_menu_button.width, pad * 3.0f + namew + 24.0f * s + notesw);
    float mh = row * NUM_TUNINGS + pad;
    Rectangle r = { g_menu_button.x, g_menu_button.y + g_menu_button.height + 4.0f * s, mw, mh };
    if (r.x + r.width > w - 4.0f) r.x = w - 4.0f - r.width;
    if (r.x < 4.0f) r.x = 4.0f;
    if (r.y + r.height > h - 4.0f) r.y = fmaxf(4.0f, h - 4.0f - r.height);

    DrawRectangleRec((Rectangle){ r.x + 6.0f * s, r.y + 8.0f * s, r.width, r.height }, Fade(BLACK, 0.35f));
    DrawRectangleRec(r, Fade(COL_INK, 0.97f));
    DrawRectangleLinesEx(r, 1.0f, COL_RULE);
    Vector2 corners[4] = { { r.x, r.y }, { r.x + r.width, r.y }, { r.x, r.y + r.height }, { r.x + r.width, r.y + r.height } };
    for (int i = 0; i < 4; i++) DrawPoly(corners[i], 4, 3.5f * s, 0.0f, Fade(COL_BRASS, 0.8f));

    int choice = -1;
    Vector2 mouse = GetMousePosition();
    for (int i = 0; i < NUM_TUNINGS; i++) {
        Rectangle rr = { r.x, r.y + pad * 0.5f + row * i, r.width, row };
        int sel = i == g_tuning, hover = CheckCollisionPointRec(mouse, rr);
        if (hover) DrawRectangleRec(rr, Fade(COL_BRASS, 0.10f));
        float ty = rr.y + (row - size) * 0.5f;
        if (sel) DrawPoly((Vector2){ rr.x + pad * 0.75f, rr.y + row * 0.5f }, 4, 3.5f * s, 0.0f, COL_BRASS);
        draw_text(FONT_BODY, kTunings[i].name, rr.x + pad * 1.6f, ty, size, sel ? COL_BRASS : COL_PARCHMENT, ALIGN_LEFT);
        draw_text(FONT_BODY, tuning_notes(&kTunings[i]), rr.x + rr.width - pad, ty, size, sel ? COL_BRASS : COL_WALNUT, ALIGN_RIGHT);
        if (clicked(rr)) choice = i;
    }

    if (!was_open || !g_click) return;
    if (choice >= 0) {
        set_tuning(choice);
        g_menu_open = 0;
    } else if (!clicked(r) && !clicked(g_menu_button)) {
        g_menu_open = 0;
    }
}

/* Keyboard: T / Shift+T next / previous tuning, C chromatic on/off, R reset. */
static void handle_keys(void)
{
    int shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (IsKeyPressed(KEY_T)) set_tuning(g_tuning + (shift ? -1 : 1));
    if (IsKeyPressed(KEY_C)) set_chromatic(!g_chromatic);
    if (IsKeyPressed(KEY_R)) tuner_reset_marks(&g_tuner);
}

static void draw_tuner_screen(int w, int h, double now)
{
    float s = ui_scale(w, h);
    float m = fmaxf(12.0f, fminf((float)w, (float)h) * 0.025f);

    int menu_was_open = g_menu_open;
    poll_click();
    handle_keys();
    float y = draw_header(w, s, m) + 12.0f * s;

    draw_flourish(w * 0.5f, y, fminf(w * 0.32f, 240.0f * s), s, Fade(COL_BRASS, 0.75f));
    y += 14.0f * s;

    int portrait = h > w * 1.1f;
    float strings_h = 78.0f * s;
    float title_space = 30.0f * s;
    float viz_total = portrait ? (h - y) * 0.40f : (h - y) * 0.34f;
    float gauge_h = h - y - viz_total - strings_h - m;

    /* Gauge: the arc (radius R, labels above it) and the readout below the hub.
     * Its height is about 38s (labels) + R + 0.42 R + 80s (readout). When the
     * width limits R, the spare height goes to the visualizers instead. */
    const float top = 38.0f * s, below = 80.0f * s;
    float R = fminf((gauge_h - top - below) / 1.42f, w * 0.30f);
    R = fmaxf(R, 60.0f * s);
    gauge_h = fminf(gauge_h, top + R * 1.42f + below);
    Vector2 hub = { w * 0.5f, y + top + R };
    draw_gauge(hub, R, &g_tuner, now, s);
    draw_readout(hub.x, hub.y + 16.0f * s, R, &g_tuner, now, s);

    float sw = fminf(w - 2.0f * m, 600.0f * s);
    Rectangle strings = { (w - sw) * 0.5f, y + gauge_h, sw, strings_h };
    draw_strings(strings, &g_tuner, now, s);

    float vy = strings.y + strings.height + title_space;
    float vh = h - vy - m;
    if (portrait) {
        float ph = (vh - title_space) * 0.5f;
        draw_scope((Rectangle){ m, vy, w - 2 * m, ph }, &g_tuner, s);
        draw_spectrum((Rectangle){ m, vy + ph + title_space, w - 2 * m, ph }, &g_tuner, now, s);
    } else {
        float gap = 2.0f * m;
        float pw = (w - 2 * m - gap) * 0.5f;
        draw_scope((Rectangle){ m, vy, pw, vh }, &g_tuner, s);
        draw_spectrum((Rectangle){ m + pw + gap, vy, pw, vh }, &g_tuner, now, s);
    }

#if !defined(__EMSCRIPTEN__)
    draw_text(FONT_BODY, "demo signal (native build)", w - m, h - m * 0.5f - 14.0f * s, 14.0f * s, Fade(COL_WALNUT, 0.8f), ALIGN_RIGHT);
#endif

    if (g_menu_open) draw_tuning_menu(w, h, s, menu_was_open);
}

static void draw_start_screen(int w, int h, double now, int state, int err)
{
    float s = ui_scale(w, h);
    float cx = w * 0.5f, cy = h * 0.40f;

    /* Slowly breathing rings, like sound spreading out. */
    for (int i = 0; i < 6; i++) {
        float phase = fmodf((float)now * 0.12f + i / 6.0f, 1.0f);
        float r = (80.0f + phase * 420.0f) * s;
        DrawRing((Vector2){ cx, cy }, r, r + 1.5f * s, 0, 360, 128, Fade(COL_BRASS, 0.10f * (1.0f - phase)));
    }

    float title = 76.0f * s;
    draw_text_glow(FONT_DISPLAY, "micro-tuna", cx, cy - title * 0.75f, title, COL_BRASS, ALIGN_CENTER);
    draw_text(FONT_DISPLAY, "tune your guitar anywhere", cx, cy + 22.0f * s, 22.0f * s, COL_EMBER, ALIGN_CENTER);
    draw_flourish(cx, cy + 62.0f * s, fminf(w * 0.35f, 220.0f * s), s, Fade(COL_BRASS, 0.75f));

    const char *line1 = NULL, *line2 = NULL;
    switch (state) {
    case 1:  line1 = "Waiting for the microphone..."; line2 = "Allow access when your browser asks."; break;
    case 3:  line1 = "Tap anywhere to resume listening"; break;
    case -1:
        switch (err) {
        case 1:  line1 = "Microphone access was blocked."; line2 = "Allow it in the address bar, then tap to try again."; break;
        case 2:  line1 = "No microphone was found."; line2 = "Connect one, then tap to try again."; break;
        case 3:  line1 = "This page cannot record audio here."; line2 = "Open it over https or on localhost."; break;
        default: line1 = "The microphone could not be started."; line2 = "Tap to try again."; break;
        }
        break;
    default: line1 = "Tap anywhere to start listening"; line2 = "micro-tuna needs your microphone to hear the guitar."; break;
    }

    float pulse = 0.5f + 0.5f * sinf((float)now * 2.4f);
    Color c1 = state == -1 ? COL_RUST : Fade(COL_PARCHMENT, 0.55f + 0.45f * pulse);
    draw_text(FONT_BODY, line1, cx, cy + 96.0f * s, 24.0f * s, c1, ALIGN_CENTER);
    if (line2) draw_text(FONT_BODY, line2, cx, cy + 130.0f * s, 17.0f * s, COL_WALNUT, ALIGN_CENTER);

    draw_text(FONT_BODY, "Your audio is analysed on this device and never leaves it.", cx, h - 36.0f * s, 14.0f * s,
              Fade(COL_WALNUT, 0.8f), ALIGN_CENTER);
}

/* ========================================================================
 * 8. Main loop
 * ===================================================================== */

static float g_read_buf[4096];
static float g_analysis[SPEC_N > MAX_PITCH_WINDOW ? SPEC_N : MAX_PITCH_WINDOW];

static void frame(void)
{
#if defined(__EMSCRIPTEN__)
    int bw = mt_browser_width(), bh = mt_browser_height();
    if (bw > 0 && bh > 0 && (bw != GetScreenWidth() || bh != GetScreenHeight() ||
                             bw != mt_canvas_width() || bh != mt_canvas_height()))
        SetWindowSize(bw, bh);
#endif
    double now = GetTime();
    float dt = fminf(GetFrameTime(), 0.1f);
    int state = mt_audio_state();

    if (state == 2) {
        float sr = (float)mt_audio_sample_rate();
        if (sr != g_tuner.sample_rate) tuner_init(&g_tuner, sr);

        /* Drain everything that arrived, so the analysis always sees the newest
         * audio even when frames are slow (the JS ring caps the backlog). */
        int got, total = 0;
        while ((got = mt_audio_read(g_read_buf, (int)(sizeof g_read_buf / sizeof g_read_buf[0]))) > 0) {
            ring_push(g_read_buf, got);
            total += got;
        }
        if (total > 0) {
            if (g_ring_w >= (uint64_t)g_tuner.window) {
                ring_last(g_analysis, g_tuner.window);
                tuner_analyze(&g_tuner, g_analysis, now, dt);
            }
            ring_last(g_analysis, SPEC_N);
            spectrum_update(g_analysis, dt);
        }
        tuner_update(&g_tuner, now, dt);
    }

    int w = GetScreenWidth(), h = GetScreenHeight();
    BeginDrawing();
    draw_background(w, h);
    if (state == 2) draw_tuner_screen(w, h, now);
    else draw_start_screen(w, h, now, state, mt_audio_error());
    EndDrawing();
}

int main(void)
{
    int w = 1100, h = 760;
    mt_audio_install();
#if defined(__EMSCRIPTEN__)
    if (mt_browser_width() > 0) w = mt_browser_width();
    if (mt_browser_height() > 0) h = mt_browser_height();
#endif
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_RESIZABLE);
    InitWindow(w, h, "micro-tuna");

    load_fonts();
    init_textures();
    spectrum_init();
    tuner_init(&g_tuner, 0.0f);
    g_tuning = mt_pref_load(0, 0);
    if (g_tuning < 0 || g_tuning >= NUM_TUNINGS) g_tuning = 0;
    g_chromatic = mt_pref_load(1, 0) != 0;

#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop(frame, 0, 1);
#else
    SetTargetFPS(60);
    while (!WindowShouldClose()) frame();
    UnloadTexture(g_tex_cloud);
    UnloadTexture(g_tex_grain);
    for (int i = 0; i < 2; i++)
        if (g_font_custom[i]) UnloadFont(g_fonts[i]);
    CloseWindow();
#endif
    return 0;
}

#endif /* MT_SELFTEST */

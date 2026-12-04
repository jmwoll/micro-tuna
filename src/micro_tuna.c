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

/* Standard tuning, low to high, as MIDI note numbers: E2 A2 D3 G3 B3 E4. */
static const int   kStringMidi[6] = { 40, 45, 50, 55, 59, 64 };
static const char *kStringName[6] = { "E2", "A2", "D3", "G3", "B3", "E4" };
static const char *kNoteNames[12] = { "C", "C#", "D", "D#", "E", "F",
                                      "F#", "G", "G#", "A", "A#", "B" };

static float g_a4 = 440.0f; /* reference pitch, adjustable in a later phase */

static float freq_to_midi(float f) { return 69.0f + 12.0f * log2f(f / g_a4); }
static float midi_to_freq(float m) { return g_a4 * powf(2.0f, (m - 69.0f) / 12.0f); }

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* Index of the string whose target is closest to the given (fractional) MIDI note. */
static int nearest_string(float midi)
{
    int best = 0;
    for (int i = 1; i < 6; i++)
        if (fabsf(midi - kStringMidi[i]) < fabsf(midi - kStringMidi[best])) best = i;
    return best;
}

/* Writes e.g. "F#2" into buf for a (fractional) MIDI note number. */
static void note_name(float midi, char *buf, size_t size)
{
    int n = (int)lrintf(midi);
    int pc = ((n % 12) + 12) % 12;
    snprintf(buf, size, "%s%d", kNoteNames[pc], n / 12 - 1);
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

    printf("micro-tuna self-test: McLeod pitch method on synthetic plucked strings\n\n");
    printf("  rate   string  detune   expected     measured   error   clarity\n");

    for (int r = 0; r < 2; r++) {
        float sr = rates[r];
        int n = pitch_window_for(sr);
        for (int s = 0; s < 6; s++) {
            for (int d = 0; d < 6; d++) {
                float expected = midi_to_freq(kStringMidi[s] + detunes[d] / 100.0f);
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
                           sr, kStringName[s], detunes[d], expected, f, err, c, pass ? "ok" : "FAIL");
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
        char name[8];
        const float v[5] = { 3.0f, 1.0f, 100.0f, 2.0f, 4.0f };
        note_name(42.2f, name, sizeof name);
        checks++;
        if (nearest_string(40.3f) != 0 || nearest_string(57.4f) != 4 || nearest_string(61.6f) != 5 ||
            strcmp(name, "F#2") != 0 || median(v, 5) != 3.0f || median(v, 4) != 2.5f ||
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

EM_JS(int, mt_browser_width, (), { return window.innerWidth | 0; });
EM_JS(int, mt_browser_height, (), { return window.innerHeight | 0; });

#else /* native desktop build: a synthetic guitar instead of a microphone */

#define DEMO_RATE 48000.0

static uint64_t g_demo_produced;

static void mt_audio_install(void) {}
static int mt_audio_state(void) { return 2; }
static int mt_audio_error(void) { return 0; }
static double mt_audio_sample_rate(void) { return DEMO_RATE; }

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
        double f = midi_to_freq(kStringMidi[string] + cents / 100.0f);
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
    int    string;              /* nearest string, 0 = low E */
    float  cents;               /* offset from that string's target */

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
        t->string = nearest_string(t->midi);
        t->cents = (t->midi - (float)kStringMidi[t->string]) * 100.0f;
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

    if (fabsf(t->cents) < IN_TUNE_CENTS) {
        t->in_tune_time[s] += dt;
        if (t->in_tune_time[s] >= IN_TUNE_HOLD) t->tuned[s] = 1;
    } else {
        t->in_tune_time[s] = 0.0f;
        if (fabsf(t->cents) > OUT_OF_TUNE_CENTS) t->tuned[s] = 0;
    }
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

    draw_text_glow(FONT_DISPLAY, kStringName[t->string], cx, y, big, Fade(COL_PARCHMENT, alpha), ALIGN_CENTER);
    y += big * 1.02f;

    char played[8];
    note_name(t->midi, played, sizeof played);
    draw_text(FONT_BODY, TextFormat("%.1f Hz   %+.1f cents   (%s)", t->freq, t->cents, played),
              cx, y, 18.0f * s, Fade(COL_PARCHMENT, 0.85f * alpha), ALIGN_CENTER);
    y += 26.0f * s;

    const char *hint = fabsf(t->cents) < IN_TUNE_CENTS ? "in tune" : (t->cents < 0 ? "tune up" : "tune down");
    draw_text(FONT_DISPLAY, hint, cx, y, 24.0f * s, Fade(sc, alpha), ALIGN_CENTER);
}

static void draw_strings(Rectangle r, const Tuner *t, double now, float s)
{
    float slot = r.width / 6.0f;
    float rad = fminf(slot * 0.30f, r.height * 0.34f);
    int fresh = tuner_fresh(t, now);
    for (int i = 0; i < 6; i++) {
        Vector2 c = { r.x + slot * (i + 0.5f), r.y + r.height * 0.40f };
        int active = t->has_pitch && t->string == i;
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
        draw_text(FONT_DISPLAY, kStringName[i], c.x, c.y - size * 0.5f, size, label, ALIGN_CENTER);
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
    for (int i = 0; i < 6; i++) {
        float f = midi_to_freq((float)kStringMidi[i]);
        float x = in.x + in.width * logf(f / fmin) / lr;
        DrawLineEx((Vector2){ x, in.y }, (Vector2){ x, bottom }, 1.0f, Fade(COL_RULE, 0.55f));
        draw_text(FONT_BODY, kStringName[i], x, in.y - 16.0f * s, 13.0f * s, COL_WALNUT, ALIGN_CENTER);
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

/* Draws the header; returns its bottom edge. *reset is set when the reset button was clicked. */
static float draw_header(int w, float s, float m, int *reset)
{
    float title = 46.0f * s;
    float tag = fmaxf(10.0f, 17.0f * s);
    draw_text_glow(FONT_DISPLAY, "micro-tuna", m, m, title, COL_BRASS, ALIGN_LEFT);
    draw_text(FONT_DISPLAY, "the gentle art of standard tuning", m + 2.0f * s, m + title * 1.02f, tag, COL_EMBER, ALIGN_LEFT);

    float rx = (float)w - m;
    draw_text(FONT_BODY, TextFormat("A4 = %.0f Hz", g_a4), rx, m + 4.0f * s, 16.0f * s, COL_WALNUT, ALIGN_RIGHT);
    draw_text(FONT_BODY, "E  A  D  G  B  E", rx, m + 24.0f * s, 16.0f * s, COL_WALNUT, ALIGN_RIGHT);

    const char *label = "reset";
    float size = 16.0f * s;
    float bw = text_width(FONT_BODY, label, size) + 20.0f * s, bh = size + 10.0f * s;
    Rectangle b = { rx - bw, m + 48.0f * s, bw, bh };
    int hover = CheckCollisionPointRec(GetMousePosition(), b);
    DrawRectangleLinesEx(b, 1.0f, hover ? COL_BRASS : COL_RULE);
    draw_text(FONT_BODY, label, b.x + bw * 0.5f, b.y + 5.0f * s, size, hover ? COL_BRASS : COL_WALNUT, ALIGN_CENTER);
    *reset = hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    return fmaxf(m + title * 1.02f + tag, b.y + bh);
}

static void draw_tuner_screen(int w, int h, double now)
{
    float s = ui_scale(w, h);
    float m = fmaxf(12.0f, fminf((float)w, (float)h) * 0.025f);

    int reset = 0;
    float y = draw_header(w, s, m, &reset) + 12.0f * s;
    if (reset || IsKeyPressed(KEY_R)) {
        memset(g_tuner.tuned, 0, sizeof g_tuner.tuned);
        memset(g_tuner.in_tune_time, 0, sizeof g_tuner.in_tune_time);
    }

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
    draw_text(FONT_DISPLAY, "the gentle art of standard tuning", cx, cy + 22.0f * s, 22.0f * s, COL_EMBER, ALIGN_CENTER);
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
    if (bw > 0 && bh > 0 && (bw != GetScreenWidth() || bh != GetScreenHeight())) SetWindowSize(bw, bh);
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

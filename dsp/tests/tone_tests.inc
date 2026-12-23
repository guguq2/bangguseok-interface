// tone_tests.inc - phase 5 tests (VoiceTone, ToneMatcher). Included into test_main.cpp inside its
// anonymous namespace (uses check / fmt / kPi / kFs from there). Reference values come from the
// RBJ analog prototypes and an independent BS.1770 K-weighting written out here, not from the
// library's own helpers (except where a test compares "processed" with "designed").

// ------------------------------------------------------------------ helpers
std::vector<float> runTone(const ToneParams& p, const std::vector<float>& in, int block = 256) {
    VoiceTone t;
    t.prepare(kFs, block, 1);
    t.setParams(p);
    std::vector<float> out = in;
    for (size_t i = 0; i < out.size(); i += (size_t) block) {
        float* ch[1] = {out.data() + i};
        t.process(ch, 1, (int) std::min<size_t>((size_t) block, out.size() - i));
    }
    return out;
}

double rmsOf(const std::vector<float>& x, size_t from, size_t to) {
    double s = 0.0;
    for (size_t i = from; i < to; ++i) s += (double) x[i] * x[i];
    return std::sqrt(s / std::max<size_t>(1, to - from));
}

// steady-state gain of the running filter at hz (dB), measured with a sine
double toneSineGainDb(const ToneParams& p, double hz) {
    const int n = (int) (kFs * 0.6);
    std::vector<float> x((size_t) n);
    for (int i = 0; i < n; ++i) x[(size_t) i] = (float) (0.25 * std::sin(2.0 * kPi * hz * i / kFs));
    const auto y = runTone(p, x);
    // whole periods in the last 0.3 s
    const size_t len = (size_t) (std::floor(0.3 * hz) * kFs / hz);
    return 20.0 * std::log10(rmsOf(y, (size_t) n - len, (size_t) n) / rmsOf(x, (size_t) n - len, (size_t) n));
}

ToneParams oneBand(int band, double hz, double gainDb, double q) {
    ToneParams p;
    auto& b = p.bands[(size_t) band];
    b.on = true;
    b.freqHz = (float) hz;
    b.gainDb = (float) gainDb;
    b.q = (float) q;
    p.autoLevel = false;
    return p;
}

// BS.1770 K-weighted mean square (48 kHz coefficients, written out independently)
double kLoudness(const std::vector<float>& x, size_t from, size_t to) {
    const double b1[3] = {1.53512485958697, -2.69169618940638, 1.19839281085285}, a1[3] = {1, -1.69065929318241, 0.73248077421585};
    const double b2[3] = {1.0, -2.0, 1.0}, a2[3] = {1, -1.99004745483398, 0.99007225036621};
    double s1[4] = {}, s2[4] = {}, acc = 0.0;
    for (size_t i = 0; i < to; ++i) {
        const double v = x[i];
        const double y1 = b1[0] * v + b1[1] * s1[0] + b1[2] * s1[1] - a1[1] * s1[2] - a1[2] * s1[3];
        s1[1] = s1[0]; s1[0] = v; s1[3] = s1[2]; s1[2] = y1;
        const double y2 = b2[0] * y1 + b2[1] * s2[0] + b2[2] * s2[1] - a2[1] * s2[2] - a2[2] * s2[3];
        s2[1] = s2[0]; s2[0] = y1; s2[3] = s2[2]; s2[2] = y2;
        if (i >= from) acc += y2 * y2;
    }
    return -0.691 + 10.0 * std::log10(acc / (double) (to - from) + 1e-30);
}

// synthetic speech: harmonic source (-6 dB/oct, slow intonation), 4 formant resonators,
// syllables (180 ms on, 70 ms gap, a longer pause every 2 s), white noise floor at -80 dBFS.
// The level is the RMS of the voiced (syllable) part.
enum class Vowel { A, I, U };
std::vector<float> speech(Vowel v, double f0, double levelDb, double seconds, unsigned seed = 3, bool pauses = true) {
    const int n = (int) (seconds * kFs);
    std::vector<double> src((size_t) n, 0.0);
    std::vector<double> env((size_t) n, 0.0);
    std::mt19937 rng(seed);
    std::normal_distribution<double> gauss(0.0, 1.0);
    // envelope
    for (int i = 0; i < n; ++i) {
        const double t = i / kFs;
        const double inSent = std::fmod(t, 2.0);
        if (!pauses) { env[(size_t) i] = 1.0; continue; }   // talking on without a break
        if (inSent > 1.7) continue;   // 300 ms pause every 2 s
        const double ph = std::fmod(inSent, 0.25);
        double e = 0.0;
        if (ph < 0.18) {
            e = 1.0;
            if (ph < 0.02) e = 0.5 - 0.5 * std::cos(kPi * ph / 0.02);
            if (ph > 0.16) e = 0.5 + 0.5 * std::cos(kPi * (ph - 0.16) / 0.02);
        }
        env[(size_t) i] = e;
    }
    // harmonics of a gliding F0 with amplitudes from a spectral envelope: -6 dB/oct above 400 Hz
    // (the long-term slope of speech) times four formant peaks (Peterson & Barney, adult male),
    // refreshed every 32 samples
    double F[4], B[4] = {80, 100, 140, 180}, G[4] = {4.0, 2.5, 1.5, 1.0};
    if (v == Vowel::A) { F[0] = 730; F[1] = 1090; F[2] = 2440; F[3] = 3400; }
    else if (v == Vowel::I) { F[0] = 270; F[1] = 2290; F[2] = 3010; F[3] = 3700; }
    else { F[0] = 300; F[1] = 870; F[2] = 2240; F[3] = 3300; }
    auto envelope = [&](double f) {
        double e = 1.0;
        for (int k = 0; k < 4; ++k) e += G[k] / (1.0 + std::pow((f - F[k]) / B[k], 2.0));
        return e / std::sqrt(1.0 + std::pow(f / 400.0, 2.0));
    };
    const int H = (int) (12000.0 / (f0 * 0.9));
    std::vector<double> ph((size_t) H + 1, 0.0), amp((size_t) H + 1, 0.0);
    for (int i = 0; i < n; ++i) {
        const double t = i / kFs;
        const double f = f0 * (1.0 + 0.06 * std::sin(2.0 * kPi * 0.45 * t) + 0.01 * std::sin(2.0 * kPi * 5.5 * t));
        if (i % 32 == 0)
            for (int h = 1; h <= H; ++h) amp[(size_t) h] = h * f > 12000.0 ? 0.0 : envelope(h * f);
        double s = 0.0;
        for (int h = 1; h <= H; ++h) {
            if (amp[(size_t) h] == 0.0) break;
            ph[(size_t) h] += h * f / kFs;
            ph[(size_t) h] -= std::floor(ph[(size_t) h]);
            s += amp[(size_t) h] * std::sin(2.0 * kPi * ph[(size_t) h]);
        }
        src[(size_t) i] = s * env[(size_t) i];
    }
    double s = 0.0, cnt = 0.0;
    for (int i = 0; i < n; ++i)
        if (env[(size_t) i] > 0.5) { s += src[(size_t) i] * src[(size_t) i]; cnt += 1.0; }
    const double gain = std::pow(10.0, levelDb / 20.0) / std::sqrt(s / std::max(1.0, cnt));
    std::vector<float> out((size_t) n);
    const double nf = std::pow(10.0, -80.0 / 20.0);
    for (int i = 0; i < n; ++i) out[(size_t) i] = (float) (src[(size_t) i] * gain + nf * gauss(rng));
    return out;
}

ToneMatchResult matchOn(const std::vector<float>& x, float gateDb = -45.0f) {
    ToneMatcher m;
    m.prepare(kFs);
    m.setGateDb(gateDb);
    for (size_t i = 0; i < x.size(); i += 480) m.push(x.data() + i, (int) std::min<size_t>(480, x.size() - i));
    return m.result(ToneParams());
}

// 4th-order Butterworth high-pass at 8 kHz (two RBJ sections), peak of the output after it settles
double hfResidualPeak(const std::vector<float>& y, size_t from) {
    double peak = 0.0;
    double st[2][4] = {};
    const double qs[2] = {0.54119610014619698, 1.30656296487637652};
    double b[2][3], a[2][3];
    for (int s = 0; s < 2; ++s) {
        const double w0 = 2.0 * kPi * 8000.0 / kFs, c = std::cos(w0), al = std::sin(w0) / (2.0 * qs[s]);
        const double a0 = 1 + al;
        b[s][0] = (1 + c) / 2 / a0; b[s][1] = -(1 + c) / a0; b[s][2] = (1 + c) / 2 / a0;
        a[s][1] = -2 * c / a0; a[s][2] = (1 - al) / a0;
    }
    for (size_t i = 0; i < y.size(); ++i) {
        double x = y[i];
        for (int s = 0; s < 2; ++s) {
            const double o = b[s][0] * x + b[s][1] * st[s][0] + b[s][2] * st[s][1] - a[s][1] * st[s][2] - a[s][2] * st[s][3];
            st[s][1] = st[s][0]; st[s][0] = x; st[s][3] = st[s][2]; st[s][2] = o;
            x = o;
        }
        if (i >= from) peak = std::max(peak, std::abs(x));
    }
    return peak;
}

// ------------------------------------------------------------------ tests
void testToneDesignTable() {
    std::printf("[voice tone: response vs RBJ analog prototype, 20 Hz ... 20 kHz, fs 48 kHz]\n");
    std::printf("    kind   f0      worst |err| dB: decramped  cookbook  | centre err dB\n");
    struct K { ToneBandKind k; const char* name; int band; std::vector<double> qs; };
    const K kinds[] = {{ToneBandKind::Bell, "bell", 2, {0.3, 0.5, 1.0, 2.0, 4.0, 8.0}},
                       {ToneBandKind::LowShelf, "lshelf", 1, {0.3, 0.5, 0.71, 1.0, 1.5, 2.0}},
                       {ToneBandKind::HighShelf, "hshelf", 5, {0.3, 0.5, 0.71, 1.0, 1.5, 2.0}}};
    const double gains[] = {-12.0, -6.0, 3.0, 6.0, 12.0};
    bool lowOk = true, highOk = true, better = true;
    double worstLow = 0.0, worstHigh = 0.0;
    for (const auto& k : kinds) {
        for (double f0 : {100.0, 1000.0, 10000.0, 16000.0}) {
            double em = 0.0, ec = 0.0, centre = 0.0;
            for (double q : k.qs)
                for (double g : gains) {
                    ToneParams p = oneBand(k.band, f0, g, q);
                    for (int i = 0; i <= 300; ++i) {
                        const double hz = 20.0 * std::pow(1000.0, i / 300.0);
                        const double ref = VoiceTone::analogResponseDb(p, hz);
                        em = std::max(em, std::abs(VoiceTone::responseDb(p, hz, kFs) - ref));
                        ec = std::max(ec, std::abs(VoiceTone::bilinearResponseDb(p, hz, kFs) - ref));
                    }
                    centre = std::max(centre, std::abs(VoiceTone::responseDb(p, f0, kFs) - VoiceTone::analogResponseDb(p, f0)));
                }
            std::printf("    %-6s %6.0f  %25.3f  %8.3f  | %.3f\n", k.name, f0, em, ec, centre);
            if (f0 <= 1000.0) { lowOk = lowOk && em <= 0.1; worstLow = std::max(worstLow, em); }
            else { highOk = highOk && em <= 1.0; worstHigh = std::max(worstHigh, em); better = better && em <= 0.35 * ec; }
        }
    }
    check(lowOk, "bands at 100 Hz / 1 kHz: within 0.1 dB of the analog prototype (all Q, +-12 dB)", fmt("worst %.3f dB", worstLow));
    check(highOk && better, "bands at 10 / 16 kHz: within 1 dB and at most 0.35 x the plain Cookbook error (decramped)",
          fmt("worst %.3f dB", worstHigh));
    // low cut: Butterworth 12 / 24 dB/oct
    {
        double worst = 0.0, at3 = 0.0;
        for (int slope : {12, 24})
            for (double fc : {20.0, 80.0, 300.0}) {
                ToneParams p;
                p.autoLevel = false;
                p.bands[0].on = true;
                p.bands[0].freqHz = (float) fc;
                p.lowCutSlope = slope;
                for (int i = 0; i <= 300; ++i) {
                    const double hz = 20.0 * std::pow(1000.0, i / 300.0);
                    worst = std::max(worst, std::abs(VoiceTone::responseDb(p, hz, kFs) - VoiceTone::analogResponseDb(p, hz)));
                }
                at3 = std::max(at3, std::abs(VoiceTone::responseDb(p, fc, kFs) + 3.0103));
            }
        check(worst <= 0.1 && at3 <= 0.1, "low cut 12/24 dB/oct at 20/80/300 Hz: Butterworth within 0.1 dB, -3 dB at the corner",
              fmt("worst %.3f dB, corner off by %.3f dB", worst, at3));
    }
}

void testToneProcessedMatchesDesign() {
    std::printf("[voice tone: running filter = designed response]\n");
    ToneParams p;
    p.autoLevel = false;
    p.bands[0].on = true;
    p.bands[0].freqHz = 90.0f;
    p.lowCutSlope = 24;
    const float g[6] = {0, 5, -4, 3, 6, 8};
    for (int b = 1; b < 6; ++b) p.bands[(size_t) b].gainDb = g[b];
    double worst = 0.0;
    for (double hz : {60.0, 120.0, 300.0, 1200.0, 4000.0, 9000.0, 14000.0})
        worst = std::max(worst, std::abs(toneSineGainDb(p, hz) - VoiceTone::responseDb(p, hz, kFs)));
    check(worst < 0.05, "sine gains of the running EQ equal responseDb() (7 frequencies)", fmt("worst %.4f dB", worst));
}

void testToneNeutral() {
    std::printf("[voice tone: neutral = bit-exact]\n");
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> uni(-0.7f, 0.7f);
    std::vector<float> noise(96000);
    for (float& v : noise) v = uni(rng);
    ToneParams d;   // defaults: 0 dB, low cut off, autoLevel on
    check(runTone(d, noise) == noise, "default ToneParams (all 0 dB, low cut off, level match on) is a bit-exact pass-through");
    ToneParams by = oneBand(3, 1200, 9, 1);
    by.bypass = true;
    check(runTone(by, noise) == noise, "compare (bypass) from the start is a bit-exact pass-through");
    // moved and moved back: exact again once the glides have settled
    VoiceTone t;
    t.prepare(kFs, 256, 2);
    std::vector<float> l = noise, r = noise;
    ToneParams p = oneBand(4, 4000, 10, 2);
    p.bands[0].on = true;
    p.autoLevel = true;
    bool exact = true;
    for (size_t i = 0; i + 256 <= noise.size(); i += 256) {
        if (i == 0) t.setParams(p);
        if (i == 188 * 256) t.setParams(ToneParams());
        float* ch[2] = {l.data() + i, r.data() + i};
        t.process(ch, 2, 256);
        if (i >= 282 * 256)   // half a second after the move back
            for (size_t k = i; k < i + 256; ++k) exact = exact && l[k] == noise[k] && r[k] == noise[k];
    }
    check(exact, "after moving every band (and the low cut) back to neutral, the output is bit-exact again");
}

void testToneLatency() {
    std::printf("[voice tone: no latency]\n");
    std::mt19937 rng(5);
    std::normal_distribution<float> gs(0.0f, 0.1f);
    std::vector<float> noise(48000);
    for (float& v : noise) v = gs(rng);
    bool ok = true;
    std::string detail;
    for (int c = 0; c < 4; ++c) {
        ToneParams p;
        p.autoLevel = false;
        if (c == 0) { p.bands[2].gainDb = 12; }
        if (c == 1) { p.bands[1].gainDb = -12; p.bands[5].gainDb = 12; }
        if (c == 2) { p.bands[0].on = true; p.bands[0].freqHz = 300; p.lowCutSlope = 24; p.bands[4].gainDb = 9; }
        if (c == 3) { p.bands[3].gainDb = -12; p.bands[3].q = 8; }
        const auto y = runTone(p, noise);
        int bestLag = 0;
        double best = -1e9;
        for (int lag = -20; lag <= 20; ++lag) {
            double s = 0.0;
            for (size_t i = 100; i + 100 < noise.size(); ++i) s += (double) noise[i] * y[(size_t) ((int) i + lag)];
            if (s > best) { best = s; bestLag = lag; }
        }
        ok = ok && bestLag == 0;
        detail += fmt("%d ", bestLag);
    }
    VoiceTone t;
    check(ok && t.latencySamples() == 0, "latencySamples() 0; input/output cross-correlation peaks at lag 0 (4 settings)",
          "lags " + detail);
}

void testToneNoClicks() {
    std::printf("[voice tone: fast parameter moves without clicks]\n");
    const int n = (int) (kFs * 4.0);
    std::vector<float> x((size_t) n);
    const double amp1 = 0.2, amp2 = 0.1;
    for (int i = 0; i < n; ++i)
        x[(size_t) i] = (float) (amp1 * std::sin(2 * kPi * 200.0 * i / kFs) + amp2 * std::sin(2 * kPi * 1000.0 * i / kFs));
    // two ways of moving every control, a new setting every 128 samples (2.7 ms, faster than a screen):
    //   jumps: a random setting every 10.7 ms (gains +-12, any frequency / Q, on/off, compare, low cut)
    //   sweep: hands on every control at once: gains swing +-12 dB twice a second, frequencies two
    //          octaves, Q, compare every 0.5 s, low cut every 0.7 s
    // the click detector listens above 8 kHz, so its input is one 200 Hz tone (a steady tone leaks
    // nothing up there: 5 octaves under a 24 dB/oct high-pass); the step check uses both tones
    std::vector<float> xh((size_t) n);
    for (int i = 0; i < n; ++i) xh[(size_t) i] = (float) (amp1 * std::sin(2 * kPi * 200.0 * i / kFs));
    auto run = [&](const std::vector<float>& in, int how, bool autoLevel) {
        VoiceTone t;
        t.prepare(kFs, 128, 1);
        std::vector<float> y = in;
        std::mt19937 rng(9);
        std::uniform_real_distribution<double> u(0.0, 1.0);
        for (int i = 0, blk = 0; i < n; i += 128, ++blk) {
            ToneParams p;
            p.autoLevel = autoLevel;
            const double tt = i / kFs;
            if (how == 0) {
                if (blk % 4 == 0) {
                    p.bypass = u(rng) < 0.1;
                    p.bands[0].on = u(rng) < 0.5;
                    p.bands[0].freqHz = (float) (20.0 * std::pow(15.0, u(rng)));
                    p.lowCutSlope = u(rng) < 0.5 ? 12 : 24;
                    for (int b = 1; b < 6; ++b) {
                        p.bands[(size_t) b].on = u(rng) < 0.9;
                        p.bands[(size_t) b].freqHz = (float) (50.0 * std::pow(300.0, u(rng)));
                        p.bands[(size_t) b].gainDb = (float) (-12.0 + 24.0 * u(rng));
                        p.bands[(size_t) b].q = (float) (0.3 * std::pow(b == 1 || b == 5 ? 6.0 : 26.0, u(rng)));
                    }
                    t.setParams(p);
                }
            } else {
                p.bypass = std::fmod(tt, 1.0) >= 0.5;
                p.bands[0].on = std::fmod(tt, 1.4) >= 0.7;
                p.bands[0].freqHz = (float) (60.0 * std::pow(2.0, 1.5 + 1.5 * std::sin(2 * kPi * 0.6 * tt)));
                for (int b = 1; b < 6; ++b) {
                    const auto d = ToneParams::defaultBand(b);
                    p.bands[(size_t) b].freqHz = (float) (d.freqHz * std::pow(2.0, std::sin(2 * kPi * 0.7 * tt + b)));
                    p.bands[(size_t) b].gainDb = (float) (12.0 * std::sin(2 * kPi * 2.0 * tt + 1.3 * b));
                    p.bands[(size_t) b].q = (float) (d.q * std::pow(2.0, std::sin(2 * kPi * 0.9 * tt + b)));
                }
                t.setParams(p);
            }
            float* ch[1] = {y.data() + i};
            t.process(ch, 1, std::min(128, n - i));
        }
        return y;
    };
    auto stepPeak = [&](const std::vector<float>& y) {
        double p = 0.0;
        for (int i = 4800; i < n; ++i) p = std::max(p, (double) std::abs(y[(size_t) i] - y[(size_t) i - 1]));
        return p;
    };
    // a sine of amplitude a at f moves at most 2 a sin(pi f / fs) per sample; two overlapping +12 dB bands
    // (x3.98 each) and a level correction of up to +18 dB (x7.94) on top
    const double slope1 = 2 * amp1 * std::sin(kPi * 200.0 / kFs) + 2 * amp2 * std::sin(kPi * 1000.0 / kFs);
    const double bound0 = slope1 * 3.98 * 3.98 * 1.1, bound1 = bound0 * 7.94;
    double d[2][2], h[2][2];
    for (int how = 0; how < 2; ++how)
        for (int al = 0; al < 2; ++al) {
            d[how][al] = stepPeak(run(x, how, al == 1));
            h[how][al] = hfResidualPeak(run(xh, how, al == 1), 4800);
        }
    // reference: the same signal switched hard between two settled filters (a real click)
    double hRef;
    {
        const auto a = runTone(oneBand(2, 200, -12, 4), xh), b = runTone(oneBand(2, 200, 12, 4), xh);
        std::vector<float> y(a);
        for (int i = n / 2; i < n; ++i) y[(size_t) i] = b[(size_t) i];
        hRef = hfResidualPeak(y, 4800);
    }
    auto db = [&](double v) { return 20 * std::log10(v / amp1 + 1e-12); };
    check(d[0][0] <= bound0 && d[0][1] <= bound1 && d[1][0] <= bound0 && d[1][1] <= bound1,
          "every control moved fast (random jumps / sweeps): sample-to-sample step within the steady-state bound",
          fmt("max step jumps %.4f / %.4f, sweep %.4f / %.4f (level match off / on; bounds %.4f / %.4f)", d[0][0], d[0][1], d[1][0],
              d[1][1], bound0, bound1));
    // The pass mark for clicks is the sample-to-sample step above (as specified). This one shows the
    // zipper residue is far from a click: level match lifts a deeply cut tone (up to +18 dB) and the
    // residue with it, so it is judged against a real click, not against an absolute floor.
    check(db(hRef) > std::max(db(h[1][0]), db(h[1][1])) + 20.0,
          "sweeping every control: energy above 8 kHz stays 20 dB under a hard switch (detector checked on a real click)",
          fmt("sweep %.1f / %.1f dB re the 200 Hz tone, hard switch %.1f dB (random jumps, for the record: %.1f / %.1f dB)", db(h[1][0]),
              db(h[1][1]), db(hRef), db(h[0][0]), db(h[0][1])));
}

void testToneAutoLevel() {
    std::printf("[voice tone: level correction keeps the K-weighted loudness]\n");
    const auto sp = speech(Vowel::A, 134.0, -22.0, 12.0);
    struct S { const char* name; ToneParams p; };
    std::vector<S> cases;
    auto mk = [](std::initializer_list<std::pair<int, float>> g) {
        ToneParams p;
        for (auto [b, v] : g) p.bands[(size_t) b].gainDb = v;
        return p;
    };
    cases.push_back({"tilt to highs", mk({{1, -1.5f}, {2, -1.5f}, {4, 4.0f}, {5, 4.5f}})});
    cases.push_back({"tilt to body", mk({{1, 4.0f}, {2, 3.5f}, {4, -1.5f}, {5, -1.5f}})});
    cases.push_back({"presence +12", mk({{4, 12.0f}})});
    cases.push_back({"mud -12", mk({{2, -12.0f}})});
    cases.push_back({"all +12", mk({{1, 12.f}, {2, 12.f}, {3, 12.f}, {4, 12.f}, {5, 12.f}})});
    {
        auto p = mk({{3, 9.0f}});
        p.bands[3].q = 4.0f;
        p.bands[0].on = true;
        p.bands[0].freqHz = 150.0f;
        cases.push_back({"1.2 kHz +9 Q4, low cut 150", p});
    }
    const double lin = kLoudness(sp, (size_t) (6 * kFs), sp.size());
    double worst = 0.0, worstOff = 0.0;
    for (const auto& c : cases) {
        auto on = c.p, off = c.p;
        off.autoLevel = false;
        const auto y = runTone(on, sp), z = runTone(off, sp);
        const double lout = kLoudness(y, (size_t) (6 * kFs), y.size()), loff = kLoudness(z, (size_t) (6 * kFs), z.size());
        std::printf("    %-28s  without %+6.2f LU   with %+6.2f LU\n", c.name, loff - lin, lout - lin);
        worst = std::max(worst, std::abs(lout - lin));
        worstOff = std::max(worstOff, std::abs(loff - lin));
    }
    check(worst <= 0.5, "auto level on: loudness after = before within 0.5 LU (6 EQ settings, vowel /a/ 134 Hz)",
          fmt("worst %.2f LU (without it up to %.2f LU)", worst, worstOff));
}

// the correction curve a fit stands for (bands 1-5 at the fitted gains, inside the filters' +-12 dB)
double fitCurveDb(const ToneMatchResult& r, double hz) {
    ToneParams p;
    for (int b = 1; b < 6; ++b) p.bands[(size_t) b].gainDb = std::clamp(r.rawDb[(size_t) b], -12.0f, 12.0f);
    double db = 0.0;
    for (int b = 1; b < 6; ++b) db += VoiceTone::bandResponseDb(p, b, hz, kFs);
    return db;
}

void testToneMatch() {
    std::printf("[tone match: synthetic speech with a known tilt]\n");
    // Ground truth: a voice put through a known EQ (+-6 dB at 300 Hz or 4 kHz) has gained exactly that
    // EQ's curve, so the fit on it must move by the opposite curve. Judged on what the user hears - the
    // change of the whole correction curve on the bands the voice covers (rms vs. -EQ) - and on the
    // band itself (sign, 75 ... 110 % of the size; neighbours may share the work where their curves
    // overlap below 300 Hz). Where a fit runs past the filters' +-12 dB only the sign is judged.
    struct Dev { const char* name; int band; float db; };
    const Dev devs[] = {{"low-mid +6", 2, 6.0f}, {"low-mid -6", 2, -6.0f}, {"presence -6", 4, -6.0f}, {"presence +6", 4, 6.0f}};
    const Vowel vowels[] = {Vowel::A, Vowel::I, Vowel::U};
    const char* vn[] = {"a", "i", "u"};
    const double f0s[] = {110.0, 134.0, 230.0};
    const double levels[] = {-42.0, -22.0, -13.0};
    int okAll = 0, total = 0, judged = 0, pastRange = 0;
    double worstCurve = 0.0, worstApplied = 0.0, worstIdeal = 0.0, worstLevel = 0.0, worstTopLevel = 0.0, minShare = 9.0, maxShare = 0.0;
    int signWrong = 0, refused = 0;
    std::printf("    vowel F0   level | applied gains 1..5            | dev            raw d(band)  share  curve rms  applied d (expect)\n");
    for (int vi = 0; vi < 3; ++vi)
        for (double f0 : f0s) {
            const auto base = speech(vowels[vi], f0, -22.0, 10.0, 100 + vi);
            ToneMatchResult ref;
            for (double lv : levels) {
                std::vector<float> x(base);
                const float s = (float) std::pow(10.0, (lv + 22.0) / 20.0);
                for (auto& v : x) v *= s;
                const auto r0 = matchOn(x);
                ++total;
                if (r0.status != ToneMatchResult::Status::Ok) { ++refused; continue; }
                if (lv == -22.0) ref = r0;
                for (int b = 1; b < 6; ++b)
                    if (lv != -22.0 && ref.status == ToneMatchResult::Status::Ok) {
                        const double dl = std::abs(r0.rawDb[(size_t) b] - ref.rawDb[(size_t) b]);
                        if (b < 5) worstLevel = std::max(worstLevel, dl);
                        else worstTopLevel = std::max(worstTopLevel, dl);
                    }
                std::printf("    /%s/   %3.0f  %4.0f  | %+5.1f %+5.1f %+5.1f %+5.1f %+5.1f  (%s F0 %.0f)\n", vn[vi], f0, lv,
                            r0.gainDb[1], r0.gainDb[2], r0.gainDb[3], r0.gainDb[4], r0.gainDb[5], r0.highVoice ? "high" : "low", r0.f0Hz);
                for (const auto& d : devs) {
                    ToneParams p;
                    p.autoLevel = false;
                    p.bands[(size_t) d.band].gainDb = d.db;
                    const auto y = runTone(p, x);
                    const auto r1 = matchOn(y);
                    ++total;
                    if (r1.status != ToneMatchResult::Status::Ok) { ++refused; continue; }
                    const double dRaw = r1.rawDb[(size_t) d.band] - r0.rawDb[(size_t) d.band];
                    const double share = -dRaw / d.db;
                    bool past = false;
                    for (int b = 1; b < 6; ++b)
                        past = past || std::abs(r0.rawDb[(size_t) b]) > 12.0f || std::abs(r1.rawDb[(size_t) b]) > 12.0f;
                    double se = 0.0;
                    int nk = 0;
                    for (int k = 0; k < ToneMatchResult::kThirds; ++k) {
                        if (!r0.used[(size_t) k] || !r1.used[(size_t) k]) continue;
                        const double hz = ToneMatcher::thirdOctaveHz(k);
                        const double e = fitCurveDb(r1, hz) - fitCurveDb(r0, hz) + VoiceTone::bandResponseDb(p, d.band, hz, kFs);
                        se += e * e;
                        ++nk;
                    }
                    const double curve = nk ? std::sqrt(se / nk) : 99.0;
                    const double dApp = r1.gainDb[(size_t) d.band] - r0.gainDb[(size_t) d.band];
                    // the applied value is the share rule on the fit: 65 % of it, 0.1 dB steps, +-6 dB (the fit
                    // itself is judged against the truth above); its direction must still follow -dev
                    auto rule = [](float raw) { return std::clamp((float) std::round(0.65f * raw * 10.0f) / 10.0f, -6.0f, 6.0f); };
                    const double want = rule(r1.rawDb[(size_t) d.band]) - rule(r0.rawDb[(size_t) d.band]);
                    const double ideal = std::clamp(0.65 * (r0.rawDb[(size_t) d.band] - d.db), -6.0, 6.0) - r0.gainDb[(size_t) d.band];
                    const bool signOk = share > 0.0 && (ideal == 0.0 || dApp * ideal > 0.0);
                    bool ok = signOk;
                    if (past) {
                        ++pastRange;
                    } else {
                        ++judged;
                        ok = ok && share >= 0.75 && share <= 1.1 && curve <= 1.0 && std::abs(dApp - want) <= 0.11;
                        worstIdeal = std::max(worstIdeal, std::abs(dApp - ideal));
                        worstCurve = std::max(worstCurve, curve);
                        worstApplied = std::max(worstApplied, std::abs(dApp - want));
                        minShare = std::min(minShare, share);
                        maxShare = std::max(maxShare, share);
                    }
                    if (!signOk) ++signWrong;
                    if (ok) ++okAll;
                    if (lv == -22.0 || !ok)
                        std::printf("        %-12s  %+6.2f       %4.0f%%  %5.2f      %+5.2f (%+5.2f)%s%s\n", d.name, dRaw, 100.0 * share, curve, dApp,
                                    ideal, past ? "  (fit past +-12 dB: sign only)" : "", ok ? "" : "  <-- off");
                }
            }
        }
    check(refused == 0, "every synthetic speech file (3 vowels x 3 F0 x 3 levels, 5 versions) is accepted", fmt("%d refused", refused));
    check(okAll == judged + pastRange && signWrong == 0,
          "known EQ comes back reversed: correction curve within 1 dB rms of -EQ, band 75-110 %, applied = 65 % of the fit, right way",
          fmt("%d/%d ok (%d judged in full, %d past +-12 dB: sign only); curve rms worst %.2f dB, band share %.0f ... %.0f %%, "
              "applied vs rule worst %.2f dB (vs 65 %% of the exact -EQ: %.2f dB), sign wrong %d",
              okAll, judged + pastRange, judged, pastRange, worstCurve, 100.0 * minShare, 100.0 * maxShare, worstApplied, worstIdeal, signWrong));
    check(worstLevel <= 0.3, "the fit does not depend on the input level (-42 / -22 / -13 dBFS), bands 1-4",
          fmt("worst %.2f dB (12 kHz shelf: %.2f dB, its top bands sink into the -80 dBFS noise at -42 dBFS)", worstLevel, worstTopLevel));
}

void testToneMatchRefuses() {
    std::printf("[tone match: refuses noise, silence, too quiet, too noisy]\n");
    const int n = (int) (10 * kFs);
    std::mt19937 rng(21);
    std::normal_distribution<double> g(0.0, 1.0);
    auto scaleTo = [](std::vector<float>& x, double db) {
        double s = 0.0;
        for (float v : x) s += (double) v * v;
        const double k = std::pow(10.0, db / 20.0) / std::sqrt(s / x.size());
        for (auto& v : x) v = (float) (v * k);
    };
    std::vector<float> white((size_t) n), pink((size_t) n), brown((size_t) n);
    double b0 = 0, b1 = 0, b2 = 0, br = 0;
    for (int i = 0; i < n; ++i) {
        const double w = g(rng);
        white[(size_t) i] = (float) w;
        b0 = 0.99765 * b0 + w * 0.0990460; b1 = 0.96300 * b1 + w * 0.2965164; b2 = 0.57000 * b2 + w * 1.0526913;
        pink[(size_t) i] = (float) (b0 + b1 + b2 + w * 0.1848);
        br = 0.999 * br + w * 0.05;
        brown[(size_t) i] = (float) br;
    }
    scaleTo(white, -30); scaleTo(pink, -30); scaleTo(brown, -30);
    const auto rw = matchOn(white), rp = matchOn(pink), rb = matchOn(brown);
    const auto rs = matchOn(std::vector<float>((size_t) n, 0.0f));
    auto quiet = speech(Vowel::A, 134.0, -60.0, 10.0);
    const auto rq = matchOn(quiet);
    auto noisy = speech(Vowel::I, 134.0, -30.0, 10.0);
    std::vector<float> nn = white;
    scaleTo(nn, -36);   // speech only 6 dB above the noise
    for (size_t i = 0; i < noisy.size(); ++i) noisy[i] += nn[i];
    const auto rn = matchOn(noisy);
    auto st = [](const ToneMatchResult& r) {
        return r.status == ToneMatchResult::Status::Ok ? "ok" : r.status == ToneMatchResult::Status::TooNoisy ? "noisy" : "little";
    };
    const bool ok = rw.status != ToneMatchResult::Status::Ok && rp.status != ToneMatchResult::Status::Ok &&
                    rb.status != ToneMatchResult::Status::Ok && rs.status != ToneMatchResult::Status::Ok &&
                    rq.status == ToneMatchResult::Status::TooLittleVoice && rn.status != ToneMatchResult::Status::Ok;
    check(ok, "white / pink / brown noise, silence, speech at -60 dBFS (gate -45), speech 6 dB over noise: no values",
          fmt("white %s (%.1f s voiced), pink %s (%.1f s), brown %s (%.1f s), silence %s, quiet %s, noisy %s (%.1f dB SNR)", st(rw),
              rw.voicedSeconds, st(rp), rp.voicedSeconds, st(rb), rb.voicedSeconds, st(rs), st(rq), st(rn), rn.speechDb - rn.noiseDb));
}

void testToneMatchNoPauses() {
    std::printf("[tone match: someone who talks without pauses]\n");
    // no pause, no gap: every frame is voiced speech, so there is no noise floor to measure
    int ok = 0;
    std::string why;
    for (double f0 : {110.0, 230.0}) {
        const auto x = speech(Vowel::A, f0, -22.0, 10.0, 7, false);
        const auto r = matchOn(x);
        ok += r.status == ToneMatchResult::Status::Ok ? 1 : 0;
        why += fmt(" F0 %.0f: %s (voiced %.1f s, noise %s)", f0, r.status == ToneMatchResult::Status::Ok ? "ok" : "refused",
                   r.voicedSeconds, r.noiseDb <= -119.0f ? "not measured" : fmt("%.0f dBFS", r.noiseDb).c_str());
    }
    // and the same without pauses in white noise 6 dB down is still refused (voicing check)
    auto noisy = speech(Vowel::A, 134.0, -30.0, 10.0, 8, false);
    std::mt19937 rng(5);
    std::normal_distribution<double> g(0.0, std::pow(10.0, -36.0 / 20.0));
    for (auto& v : noisy) v += (float) g(rng);
    const auto rn = matchOn(noisy);
    check(ok == 2 && rn.status == ToneMatchResult::Status::TooNoisy,
          "10 s of speech without a pause is accepted; the same 6 dB over white noise is refused",
          fmt("%s; noisy: %s", why.c_str(), rn.status == ToneMatchResult::Status::TooNoisy ? "refused (too noisy)" : "not refused"));
}

void testToneGlideBlockSize() {
    std::printf("[voice tone: glide time does not depend on the block size]\n");
    // DC through the 120 Hz low shelf: the output is the shelf's DC gain, so it shows the glide.
    // Gain 0 -> +12 dB at t = 0.1 s; time until the output passes +6 dB (half the step in dB).
    const int n = (int) (kFs * 0.3);
    auto crossing = [&](int block) {
        VoiceTone t;
        t.prepare(kFs, 512, 1);
        ToneParams p;
        p.autoLevel = false;
        p.bands[1].gainDb = 0.001f;   // live from the start (a band at rest jumps to new places)
        t.setParams(p);
        std::vector<float> y((size_t) n, 0.1f);
        const int at = (int) (0.1 * kFs);
        bool set = false;
        for (int i = 0; i < n; i += block) {
            if (!set && i >= at) { p.bands[1].gainDb = 12.0f; t.setParams(p); set = true; }
            float* ch[1] = {y.data() + i};
            t.process(ch, 1, std::min(block, n - i));
        }
        const double half = 0.1 * std::pow(10.0, 6.0 / 20.0);
        for (int i = at; i < n; ++i)
            if (y[(size_t) i] >= half) {   // linear interpolation between the two samples
                const double a = y[(size_t) i - 1], b = y[(size_t) i];
                return (i - 1 + (half - a) / (b - a) - at) / kFs * 1000.0;
            }
        return -1.0;
    };
    // the change lands on a block boundary at or after 0.1 s; measure from the block it lands in
    const int blocks[] = {32, 64, 480, 512};
    double t[4], lo = 1e9, hi = 0.0;
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const int b = blocks[i];
        const int land = ((int) (0.1 * kFs) + b - 1) / b * b;
        t[i] = crossing(b) - (land - (int) (0.1 * kFs)) / kFs * 1000.0;
        lo = std::min(lo, t[i]);
        hi = std::max(hi, t[i]);
        s += fmt(" %d: %.3f ms", b, t[i]);
    }
    const double mid = 0.5 * (lo + hi);
    check(lo > 0.0 && (hi - lo) / mid <= 0.04, "half-way time of a +12 dB step within +-2 % for blocks of 32 / 64 / 480 / 512",
          fmt("%s (spread %.2f %%)", s.c_str(), 100.0 * (hi - lo) / mid));
}

void testToneCurveApi() {
    std::printf("[voice tone: curve for drawing]\n");
    ToneParams p;
    p.bands[0].on = true;
    p.lowCutSlope = 24;
    p.bands[1].gainDb = 3.0f; p.bands[2].gainDb = -4.0f; p.bands[3].gainDb = 6.0f; p.bands[4].gainDb = -2.5f; p.bands[5].gainDb = 5.0f;
    std::vector<double> hz(200), out(200);
    for (int i = 0; i < 200; ++i) hz[(size_t) i] = 20.0 * std::pow(1000.0, i / 199.0);
    VoiceTone::responseCurveDb(p, hz.data(), out.data(), 200, kFs);
    double worst = 0.0;
    for (int i = 0; i < 200; ++i) worst = std::max(worst, std::abs(out[(size_t) i] - VoiceTone::responseDb(p, hz[(size_t) i], kFs)));
    check(worst < 1e-9, "responseCurveDb (each band designed once) = responseDb at 200 points", fmt("worst %.2e dB", worst));
}

void testToneCpu() {
    std::printf("[voice tone: CPU]\n");
    const int n = (int) (kFs * 10.0);
    std::vector<float> l((size_t) n), r((size_t) n);
    std::mt19937 rng(1);
    std::normal_distribution<float> gs(0.0f, 0.1f);
    for (int i = 0; i < n; ++i) { l[(size_t) i] = gs(rng); r[(size_t) i] = gs(rng); }
    auto run = [&](bool moving) {
        VoiceTone t;
        t.prepare(kFs, 480, 2);
        ToneParams p;
        p.bands[0].on = true;
        for (int b = 1; b < 6; ++b) p.bands[(size_t) b].gainDb = 4.0f;
        t.setParams(p);
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0, k = 0; i + 480 <= n; i += 480, ++k) {
            if (moving) {
                for (int b = 1; b < 6; ++b) p.bands[(size_t) b].gainDb = (float) (8.0 * std::sin(0.05 * k + b));
                p.bands[3].freqHz = (float) (1200.0 * std::pow(2.0, std::sin(0.03 * k)));
                t.setParams(p);
            }
            float* ch[2] = {l.data() + i, r.data() + i};
            t.process(ch, 2, 480);
        }
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return 100.0 * sec / 10.0;
    };
    const double still = run(false), moving = run(true);
    check(still < 3.0 && moving < 8.0, "stereo EQ, every band on, level match on: share of one core in real time",
          fmt("settled %.2f %%, every band moving all the time %.2f %%", still, moving));
}

void testVoiceTone() {
    testToneDesignTable();
    testToneProcessedMatchesDesign();
    testToneNeutral();
    testToneLatency();
    testToneNoClicks();
    testToneAutoLevel();
    testToneMatch();
    testToneMatchRefuses();
    testToneMatchNoPauses();
    testToneGlideBlockSize();
    testToneCurveApi();
    testToneCpu();
}

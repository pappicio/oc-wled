/* "WLED-style" effects for the custom effect engine (layer type "wled").
 * Written from scratch for OpenCreator WLED, inspired by the look of the classic WLED 1D effects.
 * Every effect works on a segment of any length (cnt LEDs): positions are fractions of the segment,
 * so 234 LEDs or 20+24+20 look the same, just with more or less resolution.
 * Inputs: sx = speed 0..255, ix = intensity 0..255, the layer colours = palette (1..6 stops).
 * Included by custom.inc. */

static double wf_frac(double v) { return v - floor(v); }

/* palette lookup that wraps around (last stop blends back into the first) */
static C3 wf_pal(const C3 *stops, int ns, double t)
{
    double pos;
    int a;
    t = wf_frac(t);
    if (ns <= 1) return stops[0];
    pos = t * ns;
    a = (int)pos % ns;
    return mixc(stops[a], stops[(a + 1) % ns], pos - floor(pos));
}

static C3 wf_hue(double h, double k)
{
    C3 c = hsv1(wf_frac(h));
    return (C3){c.r * 255.0 * k, c.g * 255.0 * k, c.b * 255.0 * k};
}

static void wf_put(int i, int cnt, C3 c, double a)
{
    if (i < 0 || i >= cnt) return;
    if (a > CE_PX[i].a) CE_PX[i] = (Px){c, a > 1.0 ? 1.0 : a};
}

/* soft dot of width w (LEDs) at fractional position p */
static void wf_dot(int cnt, double p, double w, C3 c, double a)
{
    int i, lo = (int)floor(p - w - 1), hi = (int)ceil(p + w + 1);
    for (i = lo; i <= hi; i++) {
        double d = fabs(i - p) / (w > 0.5 ? w : 0.5);
        if (d < 1.0) wf_put(i, cnt, c, a * (1.0 - d * d));
    }
}

static void wf_render(const Json *L, const CCtx *x, int cnt, double bri, const C3 *stops, int ns)
{
    int fx = ce_enum(CE_WFX, gs(L, "fx")), i;
    double sx = gn(L, "sx") / 255.0, ix = gn(L, "ix") / 255.0, now = x->now;
    double rate = 0.05 + sx * sx * 3.0;                 /* cycles per second, gentle at the low end */
    C3 c1 = scalec(stops[0], bri), c2 = scalec(stops[ns > 1 ? 1 : 0], bri), c3 = scalec(stops[ns > 2 ? 2 : 0], bri);
    int has2 = ns > 1;
    if (cnt <= 0) return;
    switch (fx) {
    case WF_WIPE: {   /* fill with colour 1, then wipe over with colour 2 */
        double ph = wf_frac(now * rate * 0.5), lit = (ph < 0.5 ? ph * 2.0 : (ph - 0.5) * 2.0) * cnt;
        for (i = 0; i < cnt; i++) {
            int in = i < lit, first = ph < 0.5;
            C3 c = in ? (first ? c1 : c2) : (first ? c2 : c1);
            double a = (in ? first : !first) || has2 ? 1.0 : 0.0;
            CE_PX[i] = (Px){c, a * clamp01(in ? lit - i + 0.999 : 1.0)};
        }
        break;
    }
    case WF_WIPE_RANDOM: {   /* every wipe brings a new random colour */
        double t = now * rate * 0.5, sl = floor(t), lit = (t - sl) * cnt;
        unsigned s = (unsigned)(long long)sl;
        C3 cn = wf_hue(ce_rnd(0, s, 0x51ed270bU), bri), cp = wf_hue(ce_rnd(0, s - 1, 0x51ed270bU), bri);
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){i < lit ? cn : cp, 1.0};
        break;
    }
    case WF_SWEEP: {   /* colour 1 sweeps forth and back over colour 2 */
        double lit = ce_tri(now * rate * 0.5) * cnt;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){i < lit ? c1 : c2, i < lit || has2 ? 1.0 : 0.0};
        break;
    }
    case WF_FADE: {   /* whole strip fades colour 1 <-> colour 2 */
        double k = 0.5 - 0.5 * cos(2.0 * M_PI * now * rate * 0.5);
        C3 c = has2 ? mixc(c1, c2, k) : scalec(c1, 1.0 - k);
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){c, 1.0};
        break;
    }
    case WF_SCAN:
    case WF_DUAL_SCAN: {   /* dot(s) bouncing end to end over colour 2 */
        double w = 1.0 + ix * cnt * 0.12, p = ce_tri(now * rate * 0.5) * (cnt - 1);
        wf_dot(cnt, p, w, c1, 1.0);
        if (fx == WF_DUAL_SCAN) wf_dot(cnt, (cnt - 1) - p, w, ns > 2 ? c3 : c1, 1.0);
        if (has2) for (i = 0; i < cnt; i++) CE_PX[i] = (Px){mixc(c2, CE_PX[i].c, CE_PX[i].a), 1.0};   /* dots over colour 2 */
        break;
    }
    case WF_BLINK: {   /* colour 1 / colour 2 alternating, intensity = time on */
        int on = wf_frac(now * rate * 2.0) < 0.1 + ix * 0.8;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){on ? c1 : c2, on || has2 ? 1.0 : 0.0};
        break;
    }
    case WF_RUNNING: {   /* sine-shaped bands running along, intensity = number of bands */
        double waves = 1.0 + ix * 8.0;
        for (i = 0; i < cnt; i++) {
            double w = 0.5 + 0.5 * sin(2.0 * M_PI * ((double)i / cnt * waves - now * rate));
            CE_PX[i] = (Px){has2 ? mixc(c2, c1, w) : scalec(c1, w), 1.0};
        }
        break;
    }
    case WF_COLORLOOP: {   /* whole strip cycles through the rainbow */
        C3 c = mixc((C3){255 * bri, 255 * bri, 255 * bri}, wf_hue(now * rate * 0.1, bri), 0.3 + 0.7 * ix);   /* intensity = saturation */
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){c, 1.0};
        break;
    }
    case WF_RAINBOW_CYCLE: {   /* moving rainbow, intensity = how many rainbows fit */
        double sc = 0.25 + ix * 4.0;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){wf_hue((double)i / cnt * sc + now * rate * 0.2, bri), 1.0};
        break;
    }
    case WF_COLORWAVES: {   /* palette waves with breathing brightness */
        for (i = 0; i < cnt; i++) {
            double u = (double)i / cnt, t = u * (0.5 + ix * 2.0) + 0.25 * sin(now * rate * 1.3) + now * rate * 0.1;
            double b = 0.35 + 0.65 * (0.5 + 0.5 * sin(2.0 * M_PI * (u * (1.0 + ix * 3.0) - now * rate * 0.7)));
            CE_PX[i] = (Px){scalec(wf_pal(stops, ns, t), bri * b), 1.0};
        }
        break;
    }
    case WF_PRIDE: {   /* drifting rainbow with brightness waves */
        for (i = 0; i < cnt; i++) {
            double u = (double)i / cnt;
            double h = now * rate * 0.05 + u * (0.3 + 0.5 * sin(now * 0.13));
            double b = 0.3 + 0.7 * (0.5 + 0.5 * sin(2.0 * M_PI * (u * (2.0 + ix * 4.0) + now * rate * 0.6)));
            CE_PX[i] = (Px){wf_hue(h, bri * b), 1.0};
        }
        break;
    }
    case WF_PALETTE_FLOW: {   /* layer colours scrolling, intensity = stretch */
        double sc = 0.25 + ix * 3.0;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){scalec(wf_pal(stops, ns, (double)i / cnt * sc + now * rate * 0.2), bri), 1.0};
        break;
    }
    case WF_SPARKLE: {   /* single sparkles of colour 1 over colour 2 */
        double r = 4.0 + sx * 40.0, sl = floor(now * r), fr = now * r - sl;
        int k, n = 1 + (int)(ix * cnt * 0.06);
        if (has2) for (i = 0; i < cnt; i++) CE_PX[i] = (Px){c2, 1.0};
        for (k = 0; k < n; k++) {
            int p = (int)(ce_rnd((unsigned)k, (unsigned)(long long)sl, 0x0badf00dU) * cnt);
            CE_PX[p] = (Px){c1, 1.0 - fr * 0.6};
        }
        break;
    }
    case WF_SPARKLE_DARK: {   /* colour 1 everywhere, random pixels blink dark */
        double r = 4.0 + sx * 40.0, sl = floor(now * r);
        for (i = 0; i < cnt; i++) {
            int off = ce_rnd((unsigned)i, (unsigned)(long long)sl, 0xdeadbeefU) < 0.02 + ix * 0.25;
            CE_PX[i] = (Px){off ? c2 : c1, off && !has2 ? 0.0 : 1.0};
        }
        break;
    }
    case WF_GLITTER: {   /* moving rainbow with white glitter */
        double r = 10.0 + sx * 30.0, sl = floor(now * r);
        for (i = 0; i < cnt; i++) {
            int g = ce_rnd((unsigned)i, (unsigned)(long long)sl, 0x1234567U) < 0.01 + ix * 0.12;
            CE_PX[i] = (Px){g ? (C3){255 * bri, 255 * bri, 255 * bri} : wf_hue((double)i / cnt + now * rate * 0.2, bri), 1.0};
        }
        break;
    }
    case WF_TWINKLEFOX: {   /* warm twinkles: quick rise, slow fade, palette colours */
        double sp = 0.15 + sx * 1.5;
        for (i = 0; i < cnt; i++) {
            double per = 0.7 + 1.3 * ce_rnd((unsigned)i, 11, 0x68e31da4U);
            double t = now * sp / per + ce_rnd((unsigned)i, 5, 0xb5297a4dU) * 9.0, cyc = floor(t), fr = t - cyc;
            unsigned c = (unsigned)(long long)cyc;
            if (ce_rnd((unsigned)i, c, 0x1b56c4e9U) < 0.2 + ix * 0.8) {
                double lv = fr < 0.2 ? fr / 0.2 : pow(1.0 - (fr - 0.2) / 0.8, 2.0);
                CE_PX[i] = (Px){scalec(wf_pal(stops, ns, ce_rnd((unsigned)i, c, 0x7fb5d329U)), bri), lv};
            }
        }
        break;
    }
    case WF_DISSOLVE: {   /* pixels light up one by one in random order, then go off the same way */
        double T = 1.0 + (1.0 - sx) * 8.0, t = now / T, cyc = floor(t), fr = t - cyc;
        unsigned c = (unsigned)(long long)cyc;
        for (i = 0; i < cnt; i++) {
            double on = 0.45 * ce_rnd((unsigned)i, c, 0x2f0f0f0fU), off = 0.5 + 0.45 * ce_rnd((unsigned)i, c, 0x0f2f0f0fU);
            if (fr >= on && fr < off) {
                C3 col = ix > 0.5 ? wf_hue(ce_rnd((unsigned)i, c, 0x33aa33aaU), bri) : wf_pal(stops, ns, ce_rnd((unsigned)i, c, 0x44bb44bbU));
                CE_PX[i] = (Px){ix > 0.5 ? col : scalec(col, bri), 1.0};
            }
        }
        break;
    }
    case WF_FIREWORKS: {   /* bursts that spread out and fade */
        double slot = 0.08 + (1.0 - sx) * 0.35;
        int k;
        long long s0 = (long long)floor(now / slot);
        for (k = 0; k < 22; k++) {
            long long s = s0 - k;
            double age = now - s * slot;
            if (ce_rnd(0, (unsigned)s, 0x77777777U) > 0.3 + ix * 0.6 || age > 1.6) continue;
            {
                double ctr = ce_rnd(1, (unsigned)s, 0x88888888U) * (cnt - 1), r = age * cnt * 0.18;
                double a = exp(-age * 1.8), w = 1.0 + cnt * 0.015;
                C3 col = scalec(wf_pal(stops, ns, ce_rnd(2, (unsigned)s, 0x99999999U)), bri);
                if (age < 0.1) wf_dot(cnt, ctr, w * 1.5, mixc(col, (C3){255 * bri, 255 * bri, 255 * bri}, 0.7), 1.0);   /* flash */
                wf_dot(cnt, ctr - r, w, col, a);   /* sparks flying apart */
                wf_dot(cnt, ctr + r, w, col, a);
                wf_dot(cnt, ctr, r * 0.6 + 0.5, col, a * 0.35);   /* glow */
            }
        }
        break;
    }
    case WF_POPCORN: {   /* kernels shot up that fall back down */
        double g = 2.2, slot = 0.15 + (1.0 - sx) * 0.4;
        int k;
        long long s0 = (long long)floor(now / slot);
        for (k = 0; k < 16; k++) {
            long long s = s0 - k;
            double age = now - s * slot, v, h;
            if (ce_rnd(3, (unsigned)s, 0x4242aaaaU) > 0.25 + ix * 0.6) continue;
            v = 1.2 + 0.9 * ce_rnd(4, (unsigned)s, 0x5353bbbbU);
            h = v * age - 0.5 * g * age * age;
            if (h < 0) continue;
            wf_dot(cnt, h / (v * v / (2 * g)) * (cnt - 1) * 0.95, 1.0 + cnt * 0.01,
                   scalec(wf_pal(stops, ns, ce_rnd(5, (unsigned)s, 0x6464ccccU)), bri), 1.0);
        }
        break;
    }
    case WF_RIPPLE: {   /* rings spreading from random points */
        double slot = 0.2 + (1.0 - sx) * 0.8;
        int k;
        long long s0 = (long long)floor(now / slot);
        for (k = 0; k < 10; k++) {
            long long s = s0 - k;
            double age = now - s * slot, ctr, r, a;
            C3 col;
            if (ce_rnd(6, (unsigned)s, 0x13579bdfU) > 0.3 + ix * 0.6 || age > 2.0) continue;
            ctr = ce_rnd(7, (unsigned)s, 0x2468ace0U) * (cnt - 1);
            r = age * cnt * 0.25;
            a = 1.0 - age / 2.0;
            col = scalec(wf_pal(stops, ns, ce_rnd(8, (unsigned)s, 0x369cf258U)), bri);
            wf_dot(cnt, ctr - r, 1.5 + cnt * 0.01, col, a);
            wf_dot(cnt, ctr + r, 1.5 + cnt * 0.01, col, a);
        }
        break;
    }
    case WF_COMET: {   /* head running around with a fading tail */
        double p = wf_frac(now * rate * 0.5) * cnt, len = 2.0 + ix * cnt * 0.5;
        for (i = 0; i < cnt; i++) {
            double d = p - i;
            if (d < 0) d += cnt;
            if (d <= len) CE_PX[i] = (Px){scalec(wf_pal(stops, ns, (double)i / cnt), bri), pow(1.0 - d / len, 2.0)};
        }
        break;
    }
    case WF_SINELON:
    case WF_JUGGLE: {   /* sine-moving dot(s) leaving a trail */
        int dots = fx == WF_JUGGLE ? 3 + (int)(ix * 5.0) : 1, d, k, steps = 14;
        double trail = 0.25 + (fx == WF_SINELON ? ix : 0.3) * 1.2;
        for (d = 0; d < dots; d++) {
            double f = rate * 0.4 * (1.0 + d * 0.37);
            C3 col = fx == WF_JUGGLE ? wf_hue((double)d / dots, bri) : scalec(wf_pal(stops, ns, now * 0.05), bri);
            for (k = steps; k >= 0; k--) {
                double tt = now - trail * k / steps;
                double p = (0.5 + 0.5 * sin(2.0 * M_PI * f * tt + d)) * (cnt - 1);
                wf_dot(cnt, p, 1.0 + cnt * 0.006, col, pow(1.0 - (double)k / (steps + 1), 2.0));
            }
        }
        break;
    }
    case WF_BPM: {   /* palette pulsing to a beat, beat = speed */
        double bpm = 40.0 + sx * 140.0, beat = 0.5 + 0.5 * sin(2.0 * M_PI * now * bpm / 60.0);
        for (i = 0; i < cnt; i++) {
            double u = (double)i / cnt;
            double b = clamp01(beat - u * (0.2 + ix) + (0.2 + ix) * 0.5 + 0.3);
            CE_PX[i] = (Px){scalec(wf_pal(stops, ns, u + now * 0.1), bri * b), 1.0};
        }
        break;
    }
    case WF_BOUNCING_BALLS: {   /* balls dropped from the top, bouncing lower each time */
        int balls = 1 + (int)(ix * 6.0), b;
        for (b = 0; b < balls; b++) {
            double cycle = 4.0 + b * 0.7, t = fmod(now * (0.2 + sx * 0.7) + b * 1.37, cycle), d0 = 0.9, acc = 0, h = 0;
            int k;
            for (k = 0; k < 12; k++) {
                double dur = d0 * pow(0.72, k);
                if (t < acc + dur) {
                    double tau = (t - acc) / dur;
                    h = pow(0.72, 2 * k) * 4.0 * tau * (1.0 - tau);
                    if (k == 0) h = 1.0 - pow(tau * 2.0 - 1.0, 2.0) * (tau < 0.5 ? 0.0 : 1.0);   /* first: falls from the top */
                    break;
                }
                acc += dur;
            }
            wf_dot(cnt, h * (cnt - 1), 1.0 + cnt * 0.008, scalec(wf_pal(stops, ns, (double)b / balls), bri), 1.0);
        }
        break;
    }
    case WF_FIRE_FLICKER: {   /* colour 1 flickering like a fire, intensity = how much */
        double sp = 2.0 + sx * 18.0;
        for (i = 0; i < cnt; i++) {
            double n = ce_noise((unsigned)i, now * sp, 0x1f2e3d4cU);
            CE_PX[i] = (Px){scalec(c1, 1.0 - ix * 0.85 * n), 1.0};
        }
        break;
    }
    case WF_LAKE: {   /* calm water: palette with slow ripples */
        for (i = 0; i < cnt; i++) {
            double u = (double)i / cnt;
            double w = 0.5 + 0.5 * sin(2.0 * M_PI * (u * 3.0 + now * rate * 0.3)) * sin(2.0 * M_PI * (u * 1.3 - now * rate * 0.17));
            double b = 0.4 + 0.6 * w * (0.4 + ix * 0.6);
            CE_PX[i] = (Px){scalec(wf_pal(stops, ns, u * 0.5 + w * 0.3 + now * 0.02), bri * b), 1.0};
        }
        break;
    }
    case WF_PACIFICA: {   /* layered ocean waves (uses the layer colours: deep blue to foam) */
        for (i = 0; i < cnt; i++) {
            double u = (double)i / cnt, v = 0;
            v += 0.5 + 0.5 * sin(2.0 * M_PI * (u * 1.7 + now * rate * 0.11));
            v += 0.5 + 0.5 * sin(2.0 * M_PI * (u * 3.1 - now * rate * 0.17 + 0.3));
            v += 0.5 + 0.5 * sin(2.0 * M_PI * (u * 5.3 + now * rate * 0.23 + 0.7));
            v /= 3.0;
            {
                double foam = clamp01((v - 0.75) * 4.0) * (0.3 + ix * 0.7);
                C3 c = gradient(stops, ns, v);
                CE_PX[i] = (Px){scalec(mixc(c, (C3){200, 255, 255}, foam), bri), 1.0};
            }
        }
        break;
    }
    case WF_STROBE:
    case WF_STROBE_RAINBOW: {   /* short flashes */
        double r = 1.0 + sx * 15.0, t = now * r, ph = wf_frac(t), duty = 0.08 + ix * 0.2;
        int on;
        if (duty < 0.045 * r) duty = 0.045 * r;   /* at least ~45 ms, or a frame could miss it */
        on = ph < (duty > 0.5 ? 0.5 : duty);
        C3 c = fx == WF_STROBE_RAINBOW ? wf_hue(floor(t) * 0.13, bri) : c1;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){on ? c : c2, on || has2 ? 1.0 : 0.0};
        break;
    }
    case WF_MULTI_STROBE: {   /* bursts of flashes, then a pause; intensity = flashes per burst */
        int n = 1 + (int)(ix * 7.0), on = 0;
        double cyc = 1.0 + (1.0 - sx) * 2.0, t = fmod(now, cyc), f = 0.08;
        if (t < n * f * 2.0) on = fmod(t, f * 2.0) < f * 0.6;
        for (i = 0; i < cnt; i++) CE_PX[i] = (Px){on ? c1 : c2, on || has2 ? 1.0 : 0.0};
        break;
    }
    }
}

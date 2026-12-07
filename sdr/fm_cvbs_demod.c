/*
 * fm_cvbs_demod.c — Real-time Analog FPV (NTSC / PAL) FM-CVBS demodulator (v2 draft)
 *
 * Clean-room MIT implementation (zero libm dependencies; compiles both on host
 * and into freestanding -nostdlib aarch64 E3T binaries like s2_sdr_daemon).
 */

#include "fm_cvbs_demod.h"

#define PI_F          3.14159265358979323846f
#define TWO_PI_F      6.28318530717958647692f
#define INV_TWO_PI_F  0.15915494309189533577f
#define HALF_PI_F     1.57079632679489661923f
#define INV_SQRT2_F   0.70710678118654752440f

/* Fast rational atan2 approximation: max error < 0.004 rad, zero libm calls */
static inline float fast_atan2f(float y, float x)
{
    float ax = x < 0.0f ? -x : x;
    float ay = y < 0.0f ? -y : y;
    float mn = ax < ay ? ax : ay;
    float mx = ax > ay ? ax : ay;
    if (mx < 1e-12f) return 0.0f;
    float a = mn / mx;
    float s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = HALF_PI_F - r;
    if (x < 0.0f) r = PI_F - r;
    if (y < 0.0f) r = -r;
    return r;
}

/* Accurate O(1) sin/cos via range reduction + minimax cubic/quintic (error < 2e-5)
 * Used only once per scanline for LO initialization (never per pixel). */
static inline float fast_sinf(float x)
{
    float k = (float)(int)(x * INV_TWO_PI_F + (x >= 0.0f ? 0.5f : -0.5f));
    x -= k * TWO_PI_F;
    if (x > HALF_PI_F)       x =  PI_F - x;
    else if (x < -HALF_PI_F) x = -PI_F - x;
    float x2 = x * x;
    return x * (1.0f + x2 * (-0.16666667f + x2 * (0.00833333f - 0.00019841f * x2)));
}

static inline float fast_cosf(float x)
{
    return fast_sinf(x + HALF_PI_F);
}

static inline int clamp_u8(float v)
{
    int iv = (int)(v + 0.5f);
    if (iv < 0) return 0;
    if (iv > 255) return 255;
    return iv;
}

void fm_cvbs_init(fm_cvbs_demod_t *d, uint32_t sample_rate_hz, int enable_color)
{
    uint8_t *p = (uint8_t *)d;
    for (uint32_t i = 0; i < sizeof(*d); i++) p[i] = 0;

    if (sample_rate_hz == 0) sample_rate_hz = 15360000u;
    d->sample_rate_hz = sample_rate_hz;
    d->enable_color   = enable_color;
    d->force_std      = CVBS_STD_AUTO;
    d->detected_std   = CVBS_STD_NTSC;
    d->out_h          = 240;

    float fs = (float)sample_rate_hz;
    d->nom_line_samples = fs / 15734.2657f;
    d->use_5tap_fir     = (sample_rate_hz >= 12000000u) ? 1 : 0;

    float dt = 1.0f / fs;
    float fc = fs * 0.36f;
    if (fc > 5600000.0f) fc = 5600000.0f;
    float rc = 1.0f / (TWO_PI_F * fc);
    d->lpf_alpha = dt / (rc + dt);

    /* Dedicated ~450 kHz LM1881-style sync-separator LPF (crushes FM noise clicks) */
    float rc_s = 1.0f / (TWO_PI_F * 450000.0f);
    d->sync_lpf_alpha = dt / (rc_s + dt);

    /* Precompute per-sample-rate sync timing constants.
     * 1-pole 450 kHz sync LPF crosses 50% at tau*ln(2) = 0.245 us;
     * subtracting 1-sample linear-phase 3-tap FIR delay aligns line_buf[0] to t=0. */
    d->min_hsync_s  = (int)(fs * 2.0e-6f);
    d->vsync_s      = (int)(fs * 13.5e-6f);
    d->hsync_lead_s = (int)(fs * 0.245e-6f + 0.5f) - 1;

    d->sync_level    = -1.0f;
    d->white_level   =  1.0f;
    d->level_init    =  0.0f;
    d->line_pos      =  0.0f;
    d->cur_line      =  0;
    d->pal_v_sign    =  1;
    d->pal_prev_line = -10;
}

/* Render one completed scanline from d->line_buf[0 .. d->line_len-1] into d->fb */
static void decode_scanline(fm_cvbs_demod_t *d)
{
    const int is_pal       = (d->detected_std == CVBS_STD_PAL);
    const int first_active = is_pal ? 23 : 20;
    const int active_h     = is_pal ? 288 : 240;
    d->out_h = active_h;

    int y = d->cur_line - first_active;
    if (y < 0 || y >= active_h || d->line_len < 64) return;

    const float fs      = (float)d->sample_rate_hz;
    const float us_to_s = fs * 1e-6f;

    /* Per-line DC clamping using this line's sync-tip and back-porch averages */
    int st_s0 = (int)(0.8f * us_to_s);
    int st_s1 = (int)(3.9f * us_to_s);
    int bp_s0 = (int)(5.0f * us_to_s);
    int bp_s1 = (int)(8.8f * us_to_s);
    if (st_s1 >= d->line_len) st_s1 = d->line_len - 1;
    if (bp_s1 >= d->line_len) bp_s1 = d->line_len - 1;

    float sync_avg = 0.0f;
    int sync_n = 0;
    for (int i = st_s0; i < st_s1; i++) { sync_avg += d->line_buf[i]; sync_n++; }
    if (sync_n > 0) sync_avg /= (float)sync_n;
    else sync_avg = d->sync_level;

    float blank_avg = 0.0f;
    int blank_n = 0;
    for (int i = bp_s0; i < bp_s1; i++) { blank_avg += d->line_buf[i]; blank_n++; }
    if (blank_n > 0) blank_avg /= (float)blank_n;
    else blank_avg = sync_avg + 0.286f * (d->white_level - d->sync_level);

    /* Scene-brightness-invariant 40 IRE sync pulse height tracking (RS-170A / BT.1700):
     * 100 IRE video_span = 2.5 * 40 IRE sync_h, independent of dark vs bright FPV scenes. */
    float line_sync_h = blank_avg - sync_avg;
    float glob_span   = d->white_level - d->sync_level;
    if (glob_span < 0.05f) glob_span = 0.05f;
    float video_span  = glob_span * 0.7143f;

    if (line_sync_h > glob_span * 0.14f && line_sync_h < glob_span * 0.48f) {
        if (d->sync_h_ema <= 0.0f) d->sync_h_ema = line_sync_h;
        else                       d->sync_h_ema = 0.85f * d->sync_h_ema + 0.15f * line_sync_h;
        /* Blend smoothed EMA sync height with per-line sync height for noise immunity */
        video_span = 2.5f * (0.55f * d->sync_h_ema + 0.45f * line_sync_h);
        if (d->hsync_locked) {
            float mid = 0.5f * (sync_avg + blank_avg);
            d->sync_thr_locked = (d->sync_thr_locked == 0.0f) ? mid
                                                              : (0.75f * d->sync_thr_locked + 0.25f * mid);
        }
    } else if (d->sync_h_ema > 0.01f) {
        video_span = 2.5f * d->sync_h_ema;
    }
    if (video_span < 0.04f) video_span = 0.04f;
    const float inv_video_span = 1.0f / video_span;

    /* Quadrature color burst phase lock + Automatic Color Control (ACC) */
    int use_chroma  = 0;
    float burst_cos = 1.0f, burst_sin = 0.0f;
    float chroma_gain = 2.5f;
    int pal_v_sign  = d->pal_v_sign;

    const float fsc  = is_pal ? 4433618.75f : 3579545.45f;
    const float w_sc = TWO_PI_F * fsc / fs;

    if (d->enable_color && fs >= 10000000.0f && bp_s1 > bp_s0 + 12) {
        int cb0 = (int)(5.3f * us_to_s);
        int cb1 = (int)(7.8f * us_to_s);
        if (cb1 > d->line_len - 1) cb1 = d->line_len - 1;
        int cn = cb1 - cb0;
        if (cn > 8) {
            /* Fast phasor recurrence for burst correlation (zero trig in loop) */
            float ph0 = w_sc * (float)cb0;
            float lc  = fast_cosf(ph0);
            float ls  = fast_sinf(ph0);
            float dc  = fast_cosf(w_sc);
            float ds  = fast_sinf(w_sc);
            float acc_c = 0.0f, acc_s = 0.0f;
            for (int i = cb0; i < cb1; i++) {
                float v = (d->line_buf[i] - blank_avg) * inv_video_span;
                acc_c += v * lc;
                acc_s += v * ls;
                float nlc = lc * dc - ls * ds;
                float nls = lc * ds + ls * dc;
                lc = nlc;
                ls = nls;
            }
            float inv_cn2 = 2.0f / (float)cn;
            acc_c *= inv_cn2;
            acc_s *= inv_cn2;
            float amp2 = acc_c * acc_c + acc_s * acc_s;
            d->last_burst_amp = amp2;

            /* Color killer window: PAL 4.43 MHz sits higher on LPF skirt than NTSC 3.58 MHz */
            const float min_amp2 = is_pal ? 0.0055f : 0.011f;
            if (amp2 > min_amp2 && amp2 < 0.16f) {
                float amp = amp2;
                for (int k = 0; k < 5; k++) amp = 0.5f * (amp + amp2 / (amp + 1e-9f));
                float inv_amp = 1.0f / (amp + 1e-6f);
                /* Unit vector opposite burst phase (-U for NTSC; -U +/- 45 deg for PAL) */
                float ux = -acc_c * inv_amp;
                float uy = -acc_s * inv_amp;

                if (is_pal) {
                    /* Detect PAL +/-45 deg burst swing with majority-voted line-parity lock
                     * so single-line +/-1 sample H-sync jitter cannot invert V polarity. */
                    if (d->pal_burst_valid) {
                        float cross = d->pal_prev_bx * uy - d->pal_prev_by * ux;
                        float dot   = d->pal_prev_bx * ux + d->pal_prev_by * uy;
                        /* Only vote when consecutive burst vectors are ~90 deg apart (small H jitter) */
                        if (dot > -0.45f && dot < 0.45f) {
                            int meas_sign = (cross >= 0.0f) ? 1 : -1;
                            /* Expected sign if parity>=0: even line -> +1, odd line -> -1 */
                            int vote = ((d->cur_line & 1) == 0) ? meas_sign : -meas_sign;
                            d->pal_parity_score += vote;
                            if (d->pal_parity_score > 16)  d->pal_parity_score = 16;
                            if (d->pal_parity_score < -16) d->pal_parity_score = -16;
                        }
                    }
                    d->pal_prev_bx     = ux;
                    d->pal_prev_by     = uy;
                    d->pal_burst_valid = 1;
                    int base_sign = (d->pal_parity_score >= 0) ? 1 : -1;
                    pal_v_sign    = ((d->cur_line & 1) == 0) ? base_sign : -base_sign;
                    d->pal_v_sign = pal_v_sign;

                    /* Rotate burst vector by -pal_v_sign * 45 deg to recover true -U reference */
                    float s_f = (float)pal_v_sign;
                    burst_cos = INV_SQRT2_F * (ux + s_f * uy);
                    burst_sin = INV_SQRT2_F * (uy - s_f * ux);
                } else {
                    burst_cos = ux;
                    burst_sin = uy;
                }

                /* Automatic Color Control (ACC): nominal burst amplitude = 20 IRE (0.20 * video_span).
                 * Demodulation multiplies by 2.0 (cosine avg) * (0.20 / measured_amp), automatically
                 * compensating FIR/RF subcarrier rolloff for both NTSC (3.58M) and PAL (4.43M). */
                chroma_gain = 0.40f * inv_amp;
                if (chroma_gain < 2.0f) chroma_gain = 2.0f;
                if (chroma_gain > 3.8f) chroma_gain = 3.8f;

                use_chroma = 1;
                d->color_locked = 1;
            } else {
                d->color_locked = 0;
                d->pal_burst_valid = 0;
            }
        }
    }

    const float act_start = (is_pal ? 10.50f : 9.60f) * us_to_s + d->cur_edge_frac;
    const float act_dur   = (is_pal ? 52.0f : 52.4f) * us_to_s;
    const float step      = act_dur / (float)CVBS_OUT_W;
    const float sc_half_f = 0.5f * fs / fsc;
    const float min_fpos  = sc_half_f + 2.0f;
    const float max_fpos  = (float)(d->line_len - (int)sc_half_f - 4);
    const float *lb       = d->line_buf;

    uint32_t *row = &d->fb[y * CVBS_OUT_W];

    if (!use_chroma) {
        /* Fast luma-only path (no chroma arrays, no LO) */
        const float scale_255 = 255.0f * inv_video_span;
        float fpos = act_start + 0.5f * step;
        for (int x = 0; x < CVBS_OUT_W; x++, fpos += step) {
            float fp0 = fpos;
            if (fp0 < min_fpos) fp0 = min_fpos;
            else if (fp0 > max_fpos) fp0 = max_fpos;

            int   idx = (int)fp0;
            float raw = lb[idx] + (fp0 - (float)idx) * (lb[idx + 1] - lb[idx]);

            float fp = fp0 - sc_half_f;
            int   ip = (int)fp;
            float rp = lb[ip] + (fp - (float)ip) * (lb[ip + 1] - lb[ip]);

            float fn = fp0 + sc_half_f;
            int   in_ = (int)fn;
            float rn = lb[in_] + (fn - (float)in_) * (lb[in_ + 1] - lb[in_]);

            float y_raw = 0.5f * raw + 0.25f * (rp + rn) - blank_avg;
            uint32_t g8 = (uint32_t)clamp_u8(y_raw * scale_255);
            row[x] = 0xff000000u | (g8 << 16) | (g8 << 8) | g8;
        }
        return;
    }

    /* Color path: 2-pass per scanline for zero-phase symmetric chroma LPF (zero color lag!) */
    float y_arr[CVBS_OUT_W];
    float u_arr[CVBS_OUT_W];
    float v_arr[CVBS_OUT_W];

    /* Initialize burst-rotated subcarrier phasor LO at x=0; advance by 2 muls/pixel */
    const float fpos0  = act_start + 0.5f * step;
    const float ph_init = w_sc * fpos0;
    const float c0     = fast_cosf(ph_init);
    const float s0     = fast_sinf(ph_init);
    float ref_u        = c0 * burst_cos + s0 * burst_sin;
    float ref_v        = s0 * burst_cos - c0 * burst_sin;
    const float dph    = w_sc * step;
    const float step_c = fast_cosf(dph);
    const float step_s = fast_sinf(dph);

    const float v_gain = is_pal ? ((float)pal_v_sign * chroma_gain) : (-chroma_gain);
    const float c_scale_u = chroma_gain * inv_video_span;
    const float c_scale_v = v_gain * inv_video_span;

    float fpos = fpos0;
    for (int x = 0; x < CVBS_OUT_W; x++, fpos += step) {
        float fp0 = fpos;
        if (fp0 < min_fpos) fp0 = min_fpos;
        else if (fp0 > max_fpos) fp0 = max_fpos;

        int   idx = (int)fp0;
        float raw = lb[idx] + (fp0 - (float)idx) * (lb[idx + 1] - lb[idx]);

        float fp = fp0 - sc_half_f;
        int   ip = (int)fp;
        float rp = lb[ip] + (fp - (float)ip) * (lb[ip + 1] - lb[ip]);

        float fn = fp0 + sc_half_f;
        int   in_ = (int)fn;
        float rn = lb[in_] + (fn - (float)in_) * (lb[in_ + 1] - lb[in_]);

        float avg_side = 0.5f * (rp + rn);
        y_arr[x] = (0.5f * (raw + avg_side) - blank_avg) * inv_video_span;
        float c_raw = 0.5f * (raw - avg_side);

        u_arr[x] = c_raw * c_scale_u * ref_u;
        v_arr[x] = c_raw * c_scale_v * ref_v;

        /* Advance LO phasor */
        float nu = ref_u * step_c - ref_v * step_s;
        float nv = ref_u * step_s + ref_v * step_c;
        ref_u = nu;
        ref_v = nv;
    }

    /* Zero-phase 5-pixel symmetric chroma LPF [1, 2, 2, 2, 1]/8 + optional PAL 1-line delay average */
    const int use_pal_delay = (is_pal && d->pal_prev_line == (y - 1));

    for (int x = 0; x < CVBS_OUT_W; x++) {
        int xm2 = (x >= 2) ? (x - 2) : 0;
        int xm1 = (x >= 1) ? (x - 1) : 0;
        int xp1 = (x < CVBS_OUT_W - 1) ? (x + 1) : (CVBS_OUT_W - 1);
        int xp2 = (x < CVBS_OUT_W - 2) ? (x + 2) : (CVBS_OUT_W - 1);

        float uf = 0.125f * (u_arr[xm2] + 2.0f * (u_arr[xm1] + u_arr[x] + u_arr[xp1]) + u_arr[xp2]);
        float vf = 0.125f * (v_arr[xm2] + 2.0f * (v_arr[xm1] + v_arr[x] + v_arr[xp1]) + v_arr[xp2]);

        float u_out = uf;
        float v_out = vf;
        if (is_pal) {
            if (use_pal_delay) {
                u_out = 0.5f * (uf + d->pal_u_prev[x]);
                v_out = 0.5f * (vf + d->pal_v_prev[x]);
            }
            d->pal_u_prev[x] = uf;
            d->pal_v_prev[x] = vf;
        }

        float yv = y_arr[x];
        float r  = (yv + 1.140f * v_out) * 255.0f;
        float g  = (yv - 0.395f * u_out - 0.581f * v_out) * 255.0f;
        float b  = (yv + 2.032f * u_out) * 255.0f;
        row[x] = 0xff000000u |
                 ((uint32_t)clamp_u8(r) << 16) |
                 ((uint32_t)clamp_u8(g) << 8)  |
                 (uint32_t)clamp_u8(b);
    }

    if (is_pal) {
        d->pal_prev_line = y;
    }
}

/* Core per-sample baseband processor shared by i16, strided i16, and i8 inputs */
static inline int process_baseband_sample(fm_cvbs_demod_t *d, float bb)
{
    int field_done = 0;

    /* Zero-overshoot linear-phase 3-tap symmetric FIR video LPF (1-sample constant group delay):
     *   15.36 MSPS: [0.16, 0.68, 0.16] -> crisp luma/OSD, passes 3.58/4.43M chroma, attenuates f^2 FM noise
     *    7.68 MSPS: [0.10, 0.80, 0.10] -> preserves full 7.68M horizontal detail */
    float d0 = d->fir_d[0], d1 = d->fir_d[1];
    float v = d->use_5tap_fir ? (0.16f * (bb + d1) + 0.68f * d0)
                              : (0.10f * (bb + d1) + 0.80f * d0);
    d->fir_d[1] = d0;
    d->fir_d[0] = bb;
    d->lpf_y = v;

    /* Dedicated ~450 kHz LM1881-style sync-separator LPF */
    float prev_vs = d->sync_lpf;
    d->sync_lpf += d->sync_lpf_alpha * (bb - d->sync_lpf);
    float vs = d->sync_lpf;
    d->prev_sync_lpf = prev_vs;

    /* Adaptive envelope tracking on clean 450 kHz sync_lpf */
    if (d->level_init < 128.0f) {
        if (d->level_init == 0.0f) {
            d->sync_level  = vs;
            d->white_level = vs + 0.2f;
        } else {
            if (vs < d->sync_level)  d->sync_level  = vs;
            if (vs > d->white_level) d->white_level = vs;
        }
        d->level_init += 1.0f;
    } else {
        float ds = vs - d->sync_level;
        if (ds < -0.35f) ds = -0.35f;
        if (vs < d->sync_level)  d->sync_level  += 0.03f * ds;
        else                     d->sync_level  += 0.00003f * ds;

        float dw = vs - d->white_level;
        if (dw > 0.35f) dw = 0.35f;
        if (vs > d->white_level) d->white_level += 0.015f * dw;
        else                     d->white_level += 0.00002f * dw;
    }

    float span = d->white_level - d->sync_level;
    if (span < 0.08f) span = 0.08f;

    float sync_thr = (d->hsync_locked && d->sync_thr_locked != 0.0f)
                         ? d->sync_thr_locked
                         : (d->sync_level + 0.145f * span);

    if (d->line_len < 2048) {
        d->line_buf[d->line_len++] = v;
    }

    /* Leaky sync integrator tolerates single-sample FM clicks even at 8-10 dB SNR */
    if (vs < sync_thr) {
        if (d->sync_int == 0.0f) {
            /* Sub-sample linear interpolation of H-sync falling edge crossing sync_thr */
            float denom = prev_vs - vs;
            float frac = (denom > 1e-5f) ? ((prev_vs - sync_thr) / denom) : 0.5f;
            if (frac < 0.0f) frac = 0.0f;
            else if (frac > 1.0f) frac = 1.0f;
            d->sync_edge_frac = frac;
        }
        d->sync_int += 1.0f;
        d->sync_run = (int)d->sync_int;
        if (!d->in_sync && d->sync_run >= d->min_hsync_s) {
            d->in_sync = 1;
            int min_phase_ok = d->hsync_locked ? (d->line_pos > d->nom_line_samples * 0.78f)
                                               : (d->line_pos > d->nom_line_samples * 0.55f);
            if (min_phase_ok) {
                int lead = d->sync_run + d->hsync_lead_s;
                int trim = d->line_len - lead;
                if (trim > 0) d->line_len = trim;
                if (d->hsync_locked) {
                    decode_scanline(d);
                }

                int keep = lead;
                if (keep > 2048) keep = 2048;
                if (trim > 0 && trim + keep <= 2048) {
                    for (int k = 0; k < keep; k++) d->line_buf[k] = d->line_buf[trim + k];
                } else {
                    for (int k = 0; k < keep; k++) d->line_buf[k] = d->sync_level;
                }
                d->line_len = keep;
                d->line_pos = (float)keep;
                d->cur_edge_frac = d->sync_edge_frac;
                d->cur_line++;
                d->hsync_count++;
                d->hsync_locked = 1;
                d->missed_hsync = 0;
                if (d->vsync_cooldown > 0) d->vsync_cooldown--;
            }
        }
        /* Broad V-sync pulse detection (>= 13.5 us continuous sync) */
        if (d->sync_run >= d->vsync_s && d->vsync_cooldown == 0) {
            d->vsync_count++;
            d->lines_last_field = d->cur_line;
            if (d->force_std == CVBS_STD_AUTO && d->cur_line > 200 && d->cur_line < 350) {
                const float fs = (float)d->sample_rate_hz;
                if (d->cur_line > 285) {
                    d->detected_std = CVBS_STD_PAL;
                    d->nom_line_samples = fs / 15625.0f;
                    d->out_h = 288;
                } else {
                    d->detected_std = CVBS_STD_NTSC;
                    d->nom_line_samples = fs / 15734.2657f;
                    d->out_h = 240;
                }
            }
            if (d->cur_line > 100) {
                d->frames_completed++;
                field_done = 1;
            }
            d->cur_line = 0;
            d->vsync_cooldown = 180;
            d->pal_prev_line = -10;
        }
    } else {
        d->sync_int -= 2.0f;
        if (d->sync_int <= 0.0f) {
            d->sync_int = 0.0f;
            d->in_sync = 0;
            d->sync_run = 0;
        }
    }

    /* Flywheel free-run if an H-sync pulse was lost in heavy FPV noise */
    d->line_pos += 1.0f;
    if (d->line_pos >= d->nom_line_samples * 1.06f) {
        decode_scanline(d);
        d->line_len = 0;
        d->line_pos -= d->nom_line_samples;
        d->cur_line++;
        d->missed_hsync++;
        if (d->missed_hsync >= 10) {
            d->hsync_locked = 0;
            d->sync_thr_locked = 0.0f;
        }
        if (d->vsync_cooldown > 0) d->vsync_cooldown--;
        /* Allow PAL auto-detect (up to 325 lines) before first V-sync confirms standard */
        int max_lines = (d->force_std == CVBS_STD_AUTO && d->vsync_count == 0)
                            ? 325
                            : (d->detected_std == CVBS_STD_PAL ? 313 : 263);
        if (d->cur_line >= max_lines) {
            d->cur_line = 0;
            d->frames_completed++;
            field_done = 1;
        }
    }

    return field_done;
}

int fm_cvbs_process_i16(fm_cvbs_demod_t *d, const int16_t *iq, uint32_t count)
{
    int fields = 0;
    int32_t pi = d->prev_i;
    int32_t pq = d->prev_q;
    const float sign = d->invert_fm ? -1.0f : 1.0f;

    for (uint32_t n = 0; n < count; n++) {
        int32_t ci = iq[2u * n];
        int32_t cq = iq[2u * n + 1u];
        float cross = (float)(pi * cq - pq * ci);
        float dot   = (float)(pi * ci + pq * cq);
        pi = ci;
        pq = cq;
        float df = sign * fast_atan2f(cross, dot);
        fields += process_baseband_sample(d, df);
    }
    d->prev_i = pi;
    d->prev_q = pq;
    return fields;
}

int fm_cvbs_process_i16_strided(fm_cvbs_demod_t *d, const int16_t *iq, uint32_t count,
                                uint32_t stride_i16, int32_t dc_i, int32_t dc_q)
{
    int fields = 0;
    int32_t pi = d->prev_i;
    int32_t pq = d->prev_q;
    const float sign = d->invert_fm ? -1.0f : 1.0f;
    if (stride_i16 < 2u) stride_i16 = 2u;

    const int16_t *p = iq;
    for (uint32_t n = 0; n < count; n++, p += stride_i16) {
        int32_t ci = (int32_t)p[0] - dc_i;
        int32_t cq = (int32_t)p[1] - dc_q;
        float cross = (float)(pi * cq - pq * ci);
        float dot   = (float)(pi * ci + pq * cq);
        pi = ci;
        pq = cq;
        float df = sign * fast_atan2f(cross, dot);
        fields += process_baseband_sample(d, df);
    }
    d->prev_i = pi;
    d->prev_q = pq;
    return fields;
}

int fm_cvbs_process_i8(fm_cvbs_demod_t *d, const int8_t *iq, uint32_t count)
{
    int fields = 0;
    int32_t pi = d->prev_i;
    int32_t pq = d->prev_q;
    const float sign = d->invert_fm ? -1.0f : 1.0f;

    for (uint32_t n = 0; n < count; n++) {
        int32_t ci = iq[2u * n];
        int32_t cq = iq[2u * n + 1u];
        float cross = (float)(pi * cq - pq * ci);
        float dot   = (float)(pi * ci + pq * cq);
        pi = ci;
        pq = cq;
        float df = sign * fast_atan2f(cross, dot);
        fields += process_baseband_sample(d, df);
    }
    d->prev_i = pi;
    d->prev_q = pq;
    return fields;
}

/* Fast SWAR 50/50 RGB pixel average (preserves 0xff alpha) */
static inline uint32_t avg_argb_50_50(uint32_t a, uint32_t b)
{
    return 0xff000000u | ((((a & 0x00fefefeu) + (b & 0x00fefefeu)) >> 1) & 0x00ffffffu);
}

void fm_cvbs_blit_640x360(const fm_cvbs_demod_t *d, uint32_t *dst_argb, int dst_stride_px)
{
    int src_h = d->out_h > 0 ? d->out_h : 240;

    if (src_h == 240) {
        /* Exact 2:3 vertical ratio: every 2 source lines -> 3 output lines with 50/50 center blend */
        for (int k = 0; k < 120; k++) {
            const uint32_t *s0 = &d->fb[(2 * k) * CVBS_OUT_W];
            const uint32_t *s1 = &d->fb[(2 * k + 1) * CVBS_OUT_W];
            uint32_t *d0 = &dst_argb[(3 * k + 0) * dst_stride_px];
            uint32_t *d1 = &dst_argb[(3 * k + 1) * dst_stride_px];
            uint32_t *d2 = &dst_argb[(3 * k + 2) * dst_stride_px];
            for (int x = 0; x < CVBS_OUT_W; x++) {
                uint32_t p0 = s0[x];
                uint32_t p1 = s1[x];
                d0[x] = p0;
                d1[x] = avg_argb_50_50(p0, p1);
                d2[x] = p1;
            }
        }
        return;
    }

    /* General path (e.g. PAL 288 -> 360, exact 4:5 ratio) */
    for (int y = 0; y < 360; y++) {
        int num = y * src_h;
        int sy  = num / 360;
        int rem = num % 360;
        if (sy >= src_h) sy = src_h - 1;
        const uint32_t *s0 = &d->fb[sy * CVBS_OUT_W];
        uint32_t *dst = &dst_argb[y * dst_stride_px];
        if (rem >= 120 && rem <= 240 && sy + 1 < src_h) {
            const uint32_t *s1 = &d->fb[(sy + 1) * CVBS_OUT_W];
            for (int x = 0; x < CVBS_OUT_W; x++) {
                dst[x] = avg_argb_50_50(s0[x], s1[x]);
            }
        } else {
            for (int x = 0; x < CVBS_OUT_W; x++) {
                dst[x] = s0[x];
            }
        }
    }
}

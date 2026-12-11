#include "ref_float.h"

#include <math.h>

#define DIM MEM_DIM
#define HID MEM_HID
#define EPS (1.0 / 65536.0)

static const struct mem_weights *w;

static double memq[MEM_DEPTHS][MEM_SLOTS][DIM];
static double memk[MEM_DEPTHS][MEM_SLOTS][DIM];
static double memv[MEM_DEPTHS][MEM_SLOTS][3][DIM];
static double energy[MEM_DEPTHS][MEM_SLOTS];
static double osc_x;
static double osc_y;
static double prev[MEM_DRIVES];

static double f(mem_fx x)
{
    return (double)x / 65536.0;
}

static double sigmoid(double x)
{
    return 1.0 / (1.0 + exp(-x));
}

static double gelu(double x)
{
    return 0.5 * x * (1.0 + tanh(0.7978845608028654 *
                                 (x + 0.044715 * x * x * x)));
}

static void mat_vec(double *out, const mem_fx *mw, const mem_fx *mb,
                    const double *x, int n_out, int n_in)
{
    int o;
    int i;

    for (o = 0; o < n_out; o++) {
        double acc = mb != 0 ? f(mb[o]) : 0.0;

        for (i = 0; i < n_in; i++)
            acc += f(mw[o * n_in + i]) * x[i];
        out[o] = acc;
    }
}

static double norm2(const double *v, int n)
{
    double sum = 0.0;
    int i;

    for (i = 0; i < n; i++)
        sum += v[i] * v[i];
    return sqrt(sum);
}

static void rms_norm(double *v, int n)
{
    double sum = 0.0;
    double rms;
    int i;

    for (i = 0; i < n; i++)
        sum += v[i] * v[i];
    rms = sqrt(sum / (double)n) + EPS;
    for (i = 0; i < n; i++)
        v[i] /= rms;
}

static void valve(const double *q, const double *k, const double *v,
                  double *qo, double *ko, double *vo)
{
    double t[DIM];
    double u[DIM];
    int i;

    mat_vec(t, &w->q1_w[0][0], w->q1_b, q, DIM, DIM);
    for (i = 0; i < DIM; i++)
        t[i] = t[i] > 0 ? t[i] : 0.0;
    mat_vec(u, &w->q2_w[0][0], w->q2_b, t, DIM, DIM);
    for (i = 0; i < DIM; i++) {
        double g = sigmoid(f(w->gate[0][i]));

        qo[i] = q[i] * g + u[i] * (1.0 - g);
    }

    mat_vec(t, &w->k_w[0][0], w->k_b, k, DIM, DIM);
    for (i = 0; i < DIM; i++)
        t[i] = tanh(t[i]);
    for (i = 0; i < DIM; i++) {
        double g = sigmoid(f(w->gate[1][i]));

        ko[i] = k[i] * g + t[i] * (1.0 - g);
    }

    mat_vec(t, &w->v1_w[0][0], w->v1_b, v, DIM, DIM);
    for (i = 0; i < DIM; i++)
        t[i] = t[i] > 0 ? t[i] : 0.0;
    mat_vec(u, &w->v2_w[0][0], w->v2_b, t, DIM, DIM);
    for (i = 0; i < DIM; i++)
        u[i] = tanh(u[i]);
    for (i = 0; i < DIM; i++) {
        double g = sigmoid(f(w->gate[2][i]));

        vo[i] = v[i] * g + u[i] * (1.0 - g);
    }
}

static void processor(const struct mem_processor_w *p, const double *q,
                      const double *k, const double *v, double *out)
{
    double cat[DIM * 3];
    double hid[MEM_HID_MAX];
    unsigned int width = w->hid;
    int i;
    unsigned int j;

    for (i = 0; i < DIM; i++) {
        cat[i] = q[i];
        cat[DIM + i] = k[i];
        cat[DIM * 2 + i] = v[i];
    }
    for (j = 0; j < width; j++) {
        double acc = f(p->b1[j]);

        for (i = 0; i < DIM * 3; i++)
            acc += f(p->w1[j][i]) * cat[i];
        hid[j] = acc;
    }
    rms_norm(hid, width);
    for (j = 0; j < width; j++)
        hid[j] = gelu(hid[j]);
    for (i = 0; i < DIM; i++) {
        double acc = f(p->b2[i]);

        for (j = 0; j < width; j++)
            acc += f(p->w2[i][j]) * hid[j];
        out[i] = acc;
    }
    rms_norm(out, DIM);
}

static void subnet(int order, const struct mem_processor_w *p, const double *q,
                   const double *k, const double *v, double *qo, double *ko,
                   double *vo)
{
    double a[DIM];
    double b[DIM];
    double c[DIM];
    double t[DIM];
    double res = f(w->subnet_res);
    int i;

    for (i = 0; i < DIM; i++) {
        a[i] = q[i];
        b[i] = k[i];
        c[i] = v[i];
    }

    if (order == 0) {
        processor(&p[0], a, b, c, t);
        for (i = 0; i < DIM; i++)
            c[i] += res * t[i];
        processor(&p[1], a, b, c, t);
        for (i = 0; i < DIM; i++)
            b[i] += res * t[i];
        processor(&p[2], a, b, c, t);
        for (i = 0; i < DIM; i++)
            a[i] += res * t[i];
    } else if (order == 1) {
        processor(&p[0], a, b, c, t);
        for (i = 0; i < DIM; i++)
            a[i] += res * t[i];
        processor(&p[1], a, b, c, t);
        for (i = 0; i < DIM; i++)
            c[i] += res * t[i];
        processor(&p[2], a, b, c, t);
        for (i = 0; i < DIM; i++)
            b[i] += res * t[i];
    } else {
        processor(&p[0], a, b, c, t);
        for (i = 0; i < DIM; i++)
            b[i] += res * t[i];
        processor(&p[1], a, b, c, t);
        for (i = 0; i < DIM; i++)
            a[i] += res * t[i];
        processor(&p[2], a, b, c, t);
        for (i = 0; i < DIM; i++)
            c[i] += res * t[i];
    }

    for (i = 0; i < DIM; i++) {
        qo[i] = a[i];
        ko[i] = b[i];
        vo[i] = c[i];
    }
}

static void chain_one(int u, const double *q, const double *k, const double *v,
                      double *qo, double *ko, double *vo)
{
    const struct mem_unit_w *uw = &w->unit[u];
    double q1[DIM], k1[DIM], v1[DIM];
    double q2[DIM], k2[DIM], v2[DIM];
    double q3[DIM], k3[DIM], v3[DIM];
    int i;

    subnet(uw->order[0], uw->proc[0], q, k, v, q1, k1, v1);
    subnet(uw->order[1], uw->proc[1], q1, k1, v1, q2, k2, v2);
    subnet(uw->order[2], uw->proc[2], q2, k2, v2, q3, k3, v3);

    for (i = 0; i < DIM; i++) {
        qo[i] = q3[i] * f(uw->unit_w[0]) + q[i] * f(w->unit_res);
        ko[i] = k3[i] * f(uw->unit_w[1]) + k[i] * f(w->unit_res);
        vo[i] = v3[i] * f(uw->unit_w[2]) + v[i] * f(w->unit_res);
    }
}

/* Fused branch: a share weighted mean over the active units. */
static void chain(const double *q, const double *k, const double *v, double *qo,
                  double *ko, double *vo)
{
    double uq[DIM], uk[DIM], uv[DIM];
    double sumq = 0.0, sumk = 0.0, sumv = 0.0;
    unsigned int u;
    int i;

    for (i = 0; i < DIM; i++) {
        qo[i] = 0.0;
        ko[i] = 0.0;
        vo[i] = 0.0;
    }
    for (u = 0; u < w->units && u < MEM_UNITS_MAX; u++) {
        const struct mem_unit_w *uw = &w->unit[u];

        sumq += f(uw->fuse[0]);
        sumk += f(uw->fuse[1]);
        sumv += f(uw->fuse[2]);
        chain_one((int)u, q, k, v, uq, uk, uv);
        for (i = 0; i < DIM; i++) {
            qo[i] += uq[i] * f(uw->fuse[0]);
            ko[i] += uk[i] * f(uw->fuse[1]);
            vo[i] += uv[i] * f(uw->fuse[2]);
        }
    }
    if (sumq > 0.0)
        for (i = 0; i < DIM; i++)
            qo[i] /= sumq;
    if (sumk > 0.0)
        for (i = 0; i < DIM; i++)
            ko[i] /= sumk;
    if (sumv > 0.0)
        for (i = 0; i < DIM; i++)
            vo[i] /= sumv;
}

static double tri(double *q, double *k, double *v)
{
    double qin[DIM], kin[DIM], vin[DIM];
    double qn[DIM], kn[DIM];
    double vbal[DIM], vgen[DIM], t[DIM], tmp[DIM];
    double density = 1.0;
    double vq, vk, vv, total, dot = 0.0, mean = 0.0;
    int i;

    for (i = 0; i < DIM; i++) {
        qin[i] = q[i];
        kin[i] = k[i];
        vin[i] = v[i];
    }

    vq = norm2(q, DIM);
    vk = norm2(k, DIM);
    vv = norm2(v, DIM);
    total = vq + vk + vv;
    if (total <= 0.0)
        total = 1.0;
    density = 1.0 - (fabs(vq / total - 1.0 / 3.0) +
                     fabs(vk / total - 1.0 / 3.0) +
                     fabs(vv / total - 1.0 / 3.0)) / 3.0;

    for (i = 0; i < DIM; i++) {
        qn[i] = vq > 0 ? q[i] / vq : 0.0;
        kn[i] = vk > 0 ? k[i] / vk : 0.0;
        dot += qn[i] * kn[i];
    }
    dot = tanh(dot);

    for (i = 0; i < DIM; i++)
        vgen[i] = v[i] * (1.0 + dot * sigmoid(f(w->tri_gate[1])));
    mat_vec(t, &w->tri_w[2][0][0], w->tri_b[2], vgen, DIM, DIM);
    for (i = 0; i < DIM; i++)
        vbal[i] = v[i] * 0.7 + t[i] * 0.3;

    for (i = 0; i < DIM; i++)
        t[i] = (vbal[i] + k[i]) / 2.0;
    mat_vec(tmp, &w->tri_w[0][0][0], w->tri_b[0], t, DIM, DIM);
    for (i = 0; i < DIM; i++)
        q[i] = sigmoid(f(w->tri_gate[0])) * q[i] +
               (1.0 - sigmoid(f(w->tri_gate[0]))) * tmp[i];

    for (i = 0; i < DIM; i++)
        t[i] = (vbal[i] + q[i]) / 2.0;
    mat_vec(tmp, &w->tri_w[1][0][0], w->tri_b[1], t, DIM, DIM);
    for (i = 0; i < DIM; i++)
        k[i] = sigmoid(f(w->tri_gate[0])) * k[i] +
               (1.0 - sigmoid(f(w->tri_gate[0]))) * tmp[i];

    {
        double sf = sigmoid(f(w->tri_gate[2]));

        for (i = 0; i < DIM; i++) {
            q[i] = sf * q[i] + (1.0 - sf) * qin[i];
            k[i] = sf * k[i] + (1.0 - sf) * kin[i];
            v[i] = sf * vbal[i] + (1.0 - sf) * vin[i];
            mean += v[i];
        }
    }
    mean /= DIM;
    if (mean > 2.0 || mean < 0.3) {
        double target = mean > 2.0 ? 1.5 : 0.7;

        if (mean != 0.0) {
            double s = target / mean;

            for (i = 0; i < DIM; i++) {
                q[i] *= s;
                k[i] *= s;
                v[i] *= s;
            }
        }
    }
    return density;
}

static double density_of(const double *const *vecs, int n)
{
    double norms[5];
    int pairs = 0;
    int i;
    int j;
    int d;

    for (i = 0; i < n; i++)
        norms[i] = norm2(vecs[i], DIM);
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            double dot = 0.0;
            double den = norms[i] * norms[j];

            for (d = 0; d < DIM; d++)
                dot += vecs[i][d] * vecs[j][d];
            if (den > 0.0 && dot / den > 0.3)
                pairs++;
        }
    }
    if (n == 0)
        return 1.0;
    return (double)(2 * pairs) / (double)((n + 1) * n);
}

static void strata_store(const double *q, const double *k, const double *vm,
                         const double *v)
{
    int s;
    int d;
    int i;

    for (d = 0; d < MEM_DEPTHS; d++) {
        for (s = 0; s < MEM_SLOTS; s++)
            energy[d][s] *= 0.7;
    }

    {
        int min_s = 0;

        for (s = 1; s < MEM_SLOTS; s++) {
            if (energy[2][s] < energy[2][min_s])
                min_s = s;
        }
        if (energy[2][min_s] < 0.1 && energy[1][min_s] > 0.1) {
            for (i = 0; i < DIM; i++) {
                memq[2][min_s][i] = memq[1][min_s][i];
                memk[2][min_s][i] = memk[1][min_s][i];
                memv[2][min_s][0][i] = memv[1][min_s][0][i];
                memv[2][min_s][1][i] = memv[1][min_s][1][i];
                memv[2][min_s][2][i] = memv[1][min_s][2][i];
            }
            energy[2][min_s] = energy[1][min_s] * 0.9;
        }
    }

    for (s = 0; s < MEM_SLOTS; s++) {
        if (energy[0][s] > 0.1) {
            for (i = 0; i < DIM; i++) {
                memq[1][s][i] = memq[0][s][i];
                memk[1][s][i] = memk[0][s][i];
                memv[1][s][0][i] = memv[0][s][0][i];
                memv[1][s][1][i] = memv[0][s][1][i];
                memv[1][s][2][i] = memv[0][s][2][i];
            }
            energy[1][s] = energy[0][s] * 0.9;
        }
    }

    for (s = MEM_SLOTS - 1; s > 0; s--) {
        for (i = 0; i < DIM; i++) {
            memq[0][s][i] = memq[0][s - 1][i];
            memk[0][s][i] = memk[0][s - 1][i];
            memv[0][s][0][i] = memv[0][s - 1][0][i];
            memv[0][s][1][i] = memv[0][s - 1][1][i];
            memv[0][s][2][i] = memv[0][s - 1][2][i];
        }
        energy[0][s] = energy[0][s - 1];
    }

    {
        const double *vecs[5];
        double mid[DIM];

        for (i = 0; i < DIM; i++) {
            memq[0][0][i] = q[i];
            memk[0][0][i] = k[i];
            memv[0][0][0][i] = vm[i];
            memv[0][0][1][i] = (vm[i] + 0.7 * v[i]) / 1.7;
            memv[0][0][2][i] = v[i];
            mid[i] = memv[0][0][1][i];
        }
        vecs[0] = q;
        vecs[1] = k;
        vecs[2] = vm;
        vecs[3] = mid;
        vecs[4] = v;
        energy[0][0] = density_of(vecs, 5);
    }
}

void ref_float_reset(void)
{
    int d;
    int s;
    int i;

    mem_init();
    w = mem_weights_get();
    for (d = 0; d < MEM_DEPTHS; d++) {
        for (s = 0; s < MEM_SLOTS; s++) {
            for (i = 0; i < DIM; i++) {
                memq[d][s][i] = 0.0;
                memk[d][s][i] = 0.0;
                memv[d][s][0][i] = 0.0;
                memv[d][s][1][i] = 0.0;
                memv[d][s][2][i] = 0.0;
            }
            energy[d][s] = 1.0;
        }
    }
    osc_x = 1.0;
    osc_y = 0.0;
    for (i = 0; i < MEM_DRIVES; i++)
        prev[i] = 0.5;
}

void ref_float_step(const struct mem_input *in, double drives[MEM_DRIVES],
                    double *density)
{
    double x[MEM_IN_EXT];
    double cat[MEM_IN_WIDTH];
    double h[DIM];
    double q0[DIM], k0[DIM], v0[DIM];
    double q1[DIM], k1[DIM], v1[DIM];
    double qm[DIM], km[DIM], vm[DIM];
    double qf[DIM], vf[DIM];
    double raw[MEM_DRIVES];
    double nx;
    double ny;
    int i;

    for (i = 0; i < MEM_IN_EXT; i++)
        x[i] = f(in->ch[i]);
    x[12] = prev[MEM_DRIVE_AROUSAL];
    x[13] = prev[MEM_DRIVE_FATIGUE];
    x[14] = prev[MEM_DRIVE_FOCUS];
    x[15] = prev[MEM_DRIVE_CURIOSITY];

    nx = osc_x * 0.90483 - osc_y * 0.42578;
    ny = osc_x * 0.42578 + osc_y * 0.90483;
    osc_x = nx < -1.0 ? -1.0 : (nx > 1.0 ? 1.0 : nx);
    osc_y = ny < -1.0 ? -1.0 : (ny > 1.0 ? 1.0 : ny);

    for (i = 0; i < MEM_IN_EXT; i++)
        cat[i] = x[i];
    cat[MEM_IN_EXT] = osc_x;
    cat[MEM_IN_EXT + 1] = osc_y;
    mat_vec(h, &w->in_w[0][0], w->in_b, cat, DIM, MEM_IN_WIDTH);
    for (i = 0; i < DIM; i++)
        h[i] = tanh(h[i]);

    valve(h, h, h, q0, k0, v0);
    chain(q0, k0, v0, q1, k1, v1);
    *density = tri(q1, k1, v1);

    strata_store(q1, k1, v0, v1);
    for (i = 0; i < DIM; i++) {
        qm[i] = memq[0][0][i];
        km[i] = memk[0][0][i];
        vm[i] = memv[0][0][2][i];
    }

    for (i = 0; i < DIM; i++) {
        qf[i] = qm[i] * 0.5 + q1[i] * 0.3 + h[i] * 0.2;
        vf[i] = vm[i] * 0.6 + v1[i] * 0.3 + h[i] * 0.1;
    }
    (void)km;

    mat_vec(raw, &w->out_w[0][0], w->out_b, qf, MEM_DRIVES, DIM);
    /*
     * 负荷直连疲劳：定点侧在投影之后把原始负荷直接压进疲劳那一路，
     * 不经过融合层（见 ring.c 第 8 步）。参考实现必须走同一条路，
     * 否则疲劳差的就是这条残差，不是精度。
     */
    raw[MEM_DRIVE_FATIGUE] += (f(in->ch[6]) - 0.5) * (100271.0 / 65536.0);
    for (i = 0; i < MEM_DRIVES; i++) {
        drives[i] = sigmoid(raw[i]);
        prev[i] = drives[i];
    }
    (void)vf;
}

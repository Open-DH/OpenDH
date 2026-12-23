/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * make_terrain - the landscape under ss_topo, generated offline (host tool).
 *
 *   cc -O2 -o build/make_terrain tools/make_terrain.c -lm
 *   build/make_terrain build/terrain.h build/terrain.ppm
 *
 * One 512x512 tile that wraps seamlessly (8 km on the map). It is built the way
 * real land looks on a topo sheet rather than as plain noise blobs:
 *   1. continents: low-frequency noise sets where the high ground is;
 *   2. mountains: ridged noise, domain-warped so ridgelines bend and branch,
 *      only where step 1 is high; rolling hills elsewhere;
 *   3. hydraulic erosion: water droplets carve dendritic valleys and drainages
 *      and deposit sediment into flat valley floors and basins;
 *   4. a gentle curve flattens the lowlands, so contours bunch on the slopes and
 *      open out across plains, as they do on a real map.
 * The output holds height in r and its slope (x, y) in g and b, scaled by GK so
 * the shader can keep contour lines a constant width in pixels. It is
 * deterministic, so every build shows the same land.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N 512

static float H[N * N];

static int wrap(int a) { return ((a % N) + N) % N; }

static unsigned g_rng = 0x70b0f00du;
static double rnd(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (double)((g_rng >> 8) & 0xFFFFFF) / 16777216.0;
}

static double lattice(int x, int y, int p, unsigned salt)
{
    unsigned h;
    x = ((x % p) + p) % p;
    y = ((y % p) + p) % p;
    h = (unsigned)x * 374761393u + (unsigned)y * 668265263u + salt * 2246822507u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (double)((h ^ (h >> 16)) & 0xFFFF) / 65535.0;
}

/* periodic gradient noise (Perlin style), quintic fade, about -0.7..0.7 */
static double grad(int x, int y, int p, unsigned salt, double dx, double dy)
{
    double a = lattice(x, y, p, salt) * 6.283185307;
    return cos(a) * dx + sin(a) * dy;
}

static double vnoise(double x, double y, int p, unsigned salt)
{
    int xi = (int)floor(x), yi = (int)floor(y);
    double fx = x - xi, fy = y - yi;
    double ux = fx * fx * fx * (fx * (fx * 6 - 15) + 10), uy = fy * fy * fy * (fy * (fy * 6 - 15) + 10);
    double a = grad(xi, yi, p, salt, fx, fy), b = grad(xi + 1, yi, p, salt, fx - 1, fy);
    double c = grad(xi, yi + 1, p, salt, fx, fy - 1), d = grad(xi + 1, yi + 1, p, salt, fx - 1, fy - 1);
    double top = a + (b - a) * ux;
    return 0.5 + 0.7 * (top + ((c + (d - c) * ux) - top) * uy);   /* to about 0..1 */
}

/* u, v in tile units (0..1 wraps); base period p0 */
static double fbm(double u, double v, int p0, int oct, double gain, unsigned salt)
{
    double s = 0, amp = 1, norm = 0;
    int p = p0, o;
    for (o = 0; o < oct; o++) {
        s += amp * vnoise(u * p, v * p, p, salt + (unsigned)o * 101u);
        norm += amp;
        amp *= gain;
        p *= 2;
    }
    return s / norm;
}

static double ridged(double u, double v, int p0, int oct, unsigned salt)
{
    double s = 0, amp = 1, norm = 0;
    int p = p0, o;
    for (o = 0; o < oct; o++) {
        double r = 1.0 - fabs(2.0 * vnoise(u * p, v * p, p, salt + (unsigned)o * 131u) - 1.0);
        r = r * r;
        s += amp * r;
        norm += amp;
        amp *= 0.5;
        p *= 2;
    }
    return s / norm;
}

static double smooth01(double a, double b, double x)
{
    double t = (x - a) / (b - a);
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    return t * t * (3 - 2 * t);
}

static void base_land(void)
{
    int x, y;
    for (y = 0; y < N; y++)
        for (x = 0; x < N; x++) {
            double u = (double)x / N, v = (double)y / N;
            double wu = fbm(u, v, 2, 3, 0.5, 900u) - 0.5, wv = fbm(u, v, 2, 3, 0.5, 950u) - 0.5;
            double cont = fbm(u + 0.25 * wu, v + 0.25 * wv, 2, 4, 0.45, 11u);   /* where the high ground is */
            double mtn = smooth01(0.45, 0.70, cont);
            double qu = u + 0.12 * wu, qv = v + 0.12 * wv;
            double rid = ridged(qu, qv, 3, 4, 300u);
            double hills = fbm(qu, qv, 4, 3, 0.45, 500u);
            H[y * N + x] = (float)(0.70 * cont + mtn * 0.45 * rid + 0.08 * hills);
        }
}

/* Droplet erosion (the well-known particle method), on the wrapping tile. */
static void gradient_at(double px, double py, double *h, double *gx, double *gy)
{
    int x = (int)floor(px), y = (int)floor(py);
    double fx = px - x, fy = py - y;
    double a = H[wrap(y) * N + wrap(x)], b = H[wrap(y) * N + wrap(x + 1)];
    double c = H[wrap(y + 1) * N + wrap(x)], d = H[wrap(y + 1) * N + wrap(x + 1)];
    *gx = (b - a) * (1 - fy) + (d - c) * fy;
    *gy = (c - a) * (1 - fx) + (d - b) * fx;
    *h = a * (1 - fx) * (1 - fy) + b * fx * (1 - fy) + c * (1 - fx) * fy + d * fx * fy;
}

static void deposit(double px, double py, double amt)
{
    int x = (int)floor(px), y = (int)floor(py);
    double fx = px - x, fy = py - y;
    H[wrap(y) * N + wrap(x)] += (float)(amt * (1 - fx) * (1 - fy));
    H[wrap(y) * N + wrap(x + 1)] += (float)(amt * fx * (1 - fy));
    H[wrap(y + 1) * N + wrap(x)] += (float)(amt * (1 - fx) * fy);
    H[wrap(y + 1) * N + wrap(x + 1)] += (float)(amt * fx * fy);
}

static void erode_at(double px, double py, double amt, int R)
{
    int cx = (int)floor(px), cy = (int)floor(py), dx, dy;
    double wsum = 0, w;
    for (dy = -R; dy <= R; dy++)
        for (dx = -R; dx <= R; dx++) {
            double d = sqrt((double)(dx * dx + dy * dy));
            if (d <= R) wsum += 1.0 - d / (R + 1);
        }
    for (dy = -R; dy <= R; dy++)
        for (dx = -R; dx <= R; dx++) {
            double d = sqrt((double)(dx * dx + dy * dy));
            if (d > R) continue;
            w = (1.0 - d / (R + 1)) / wsum;
            H[wrap(cy + dy) * N + wrap(cx + dx)] -= (float)(amt * w);
        }
}

static void erode(int drops)
{
    const double inertia = 0.05, cap_k = 4.0, min_cap = 0.01, dep = 0.3, ero = 0.3, evap = 0.01, grav = 4.0;
    const int R = 3, life = 30;
    int i, k;
    for (i = 0; i < drops; i++) {
        double px = rnd() * N, py = rnd() * N, dx = 0, dy = 0, sp = 1, water = 1, sed = 0;
        for (k = 0; k < life; k++) {
            double h0, gx, gy, h1, gx1, gy1, len, dh, cap;
            gradient_at(px, py, &h0, &gx, &gy);
            dx = dx * inertia - gx * (1 - inertia);
            dy = dy * inertia - gy * (1 - inertia);
            len = sqrt(dx * dx + dy * dy);
            if (len < 1e-9) { double a = rnd() * 6.2831853; dx = cos(a); dy = sin(a); len = 1; }
            dx /= len; dy /= len;
            {
                double ox = px, oy = py;
                px += dx; py += dy;
                gradient_at(px, py, &h1, &gx1, &gy1);
                dh = h1 - h0;
                cap = fmax(-dh * sp * water * cap_k, min_cap);
                if (sed > cap || dh > 0) {
                    double a = dh > 0 ? fmin(dh, sed) : (sed - cap) * dep;
                    sed -= a;
                    deposit(ox, oy, a);
                } else {
                    double a = fmin((cap - sed) * ero, -dh);
                    erode_at(ox, oy, a, R);
                    sed += a;
                }
                sp = sqrt(fmax(sp * sp - dh * grav, 0.0));
                water *= 1 - evap;
            }
        }
    }
}

static void blur(int passes)
{
    static float T[N * N];
    int p, x, y;
    for (p = 0; p < passes; p++) {
        for (y = 0; y < N; y++)
            for (x = 0; x < N; x++)
                T[y * N + x] = (4 * H[y * N + x] + H[y * N + wrap(x - 1)] + H[y * N + wrap(x + 1)] +
                                H[wrap(y - 1) * N + x] + H[wrap(y + 1) * N + x]) / 8.0f;
        memcpy(H, T, sizeof(H));
    }
}

static int cmpf(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    static float S[N * N];
    static unsigned char px[N * N * 3];
    double lo, hi, gk, smax;
    int i, x, y;
    FILE *f;
    if (argc < 3) { fprintf(stderr, "usage: make_terrain OUT.h OUT.ppm [DROPS]\n"); return 2; }
    base_land();
    erode(argc > 3 ? atoi(argv[3]) : 900000);
    blur(4);
    memcpy(S, H, sizeof(S));
    qsort(S, N * N, sizeof(float), cmpf);
    lo = S[(int)(N * N * 0.005)];
    hi = S[N * N - 1];
    for (i = 0; i < N * N; i++) {
        double h = (H[i] - lo) / (hi - lo);
        h = h < 0 ? 0 : (h > 1 ? 1 : h);
        H[i] = (float)pow(h, 1.25);              /* open the lowlands */
    }
    /* slope per texture unit; GK chosen so 99.5 % of slopes fit the byte */
    for (y = 0; y < N; y++)
        for (x = 0; x < N; x++)
            S[y * N + x] = (float)fmax(fabs((H[y * N + wrap(x + 1)] - H[y * N + wrap(x - 1)]) * N / 2.0),
                                       fabs((H[wrap(y + 1) * N + x] - H[wrap(y - 1) * N + x]) * N / 2.0));
    qsort(S, N * N, sizeof(float), cmpf);
    smax = S[(int)(N * N * 0.995)];
    gk = ceil(smax * 2.0);
    for (y = 0; y < N; y++)
        for (x = 0; x < N; x++) {
            int k = (y * N + x) * 3;
            double gx = (H[y * N + wrap(x + 1)] - H[y * N + wrap(x - 1)]) * N / 2.0;
            double gy = (H[wrap(y + 1) * N + x] - H[wrap(y - 1) * N + x]) * N / 2.0;
            double r = H[y * N + x] * 255.0 + 0.5, g = (0.5 + gx / gk) * 255.0 + 0.5, b = (0.5 + gy / gk) * 255.0 + 0.5;
            px[k] = (unsigned char)(r > 255 ? 255 : r);
            px[k + 1] = (unsigned char)(g < 0 ? 0 : (g > 255 ? 255 : g));
            px[k + 2] = (unsigned char)(b < 0 ? 0 : (b > 255 ? 255 : b));
        }
    f = fopen(argv[1], "w");
    if (!f) return 1;
    fprintf(f, "/* generated by tools/make_terrain.c; do not edit */\n#define TERRAIN_N %d\n#define TERRAIN_GK %.1f\n"
               "static const unsigned char TERRAIN[%d] = {\n", N, gk, N * N * 3);
    for (i = 0; i < N * N * 3; i++) fprintf(f, "%d,%s", px[i], i % 32 == 31 ? "\n" : "");
    fprintf(f, "};\n");
    fclose(f);
    f = fopen(argv[2], "wb");
    if (!f) return 1;
    fprintf(f, "P6\n%d %d\n255\n", N, N);
    fwrite(px, 1, sizeof(px), f);
    fclose(f);
    printf("terrain %dx%d GK=%.1f slope p99.5=%.2f\n", N, N, gk, smax);
    return 0;
}

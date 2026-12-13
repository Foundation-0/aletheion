#include "math_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <numeric>
#include <sstream>

namespace cockpit {

static constexpr double kPi = 3.14159265358979323846;

static int64_t gcd64(int64_t a, int64_t b) {
    a = a < 0 ? -a : a;
    b = b < 0 ? -b : b;
    while (b != 0) {
        int64_t t = a % b;
        a = b;
        b = t;
    }
    return a == 0 ? 1 : a;
}

RatQ RatQ::make(int64_t n, int64_t d) {
    if (d == 0) return RatQ{0, 1};
    if (d < 0) {
        n = -n;
        d = -d;
    }
    int64_t g = gcd64(n, d);
    return RatQ{n / g, d / g};
}

RatQ RatQ::operator+(const RatQ &o) const {
    return make(num * o.den + o.num * den, den * o.den);
}

RatQ RatQ::operator-(const RatQ &o) const {
    return make(num * o.den - o.num * den, den * o.den);
}

RatQ RatQ::operator*(const RatQ &o) const {
    int64_t g1 = gcd64(num, o.den);
    int64_t g2 = gcd64(o.num, den);
    return make((num / g1) * (o.num / g2), (den / g2) * (o.den / g1));
}

RatQ RatQ::operator/(const RatQ &o) const {
    return (*this) * RatQ::make(o.den, o.num);
}

bool RatQ::operator<(const RatQ &o) const {
    return static_cast<__int128>(num) * o.den < static_cast<__int128>(o.num) * den;
}

std::string RatQ::toString() const {
    if (den == 1) return std::to_string(num);
    return std::to_string(num) + "/" + std::to_string(den);
}

const std::vector<PolytopeSpec> &polytopeAtlas() {
    static const std::vector<PolytopeSpec> kAtlas = {
        {
            "V120", "600-Cell V_120 (H_4)", "S^3 (4D)", 120, "Class II",
            "pi/10 = 18 deg (alpha_nn = pi/5 = 36 deg)",
            "22.238756 deg (irrational/pi)",
            "4y^2 + 2y - 11 = 0 [y = (3*phi - 2)/2]",
            "A = 1 (exact 4-design: alpha=240, beta=80)",
            "Mod-2 unit in Z[phi] (Z[phi]/(2) = F_4) + Gauss content -> no monic root",
            "PiDefect.V120Geometry.v120_rational_packing_vs_irrational_covering_pi_defect"
        },
        {
            "V720", "Two-Orbit V_720 = V_120 U V_600", "S^3 (4D)", 720, "Class III",
            "V_600 nn-half: 4y^2 - 2y - 11 = 0 (pi-defect)",
            "13.89227844 deg (global exact at W_1 = Q_01)",
            "151t^4 + 582t^3 + 89t^2 - 1822t - 1759 = 0",
            "A = 1 (H_4 invariant 2-orbit union)",
            "psi_151: Z[phi,sqrt(2)] -> Z/151Z (phi->28, sqrt(2)->105) -> 22 unit; N(w)=151 prime",
            "PiDefect.V720Covering.partC_v720_global_covering_tight_and_pi_defect"
        },
        {
            "A2", "A_2 Hexagonal Root Shell", "S^1 (2D)", 6, "Class I",
            "pi/3 (60 deg, t=1)", "pi/6 (30 deg, t^2=3)",
            "t^2 - 3 = 0 (monic)", "A = 1 (2D isotropic)",
            "None — Dual pi-Rational Class I ADE (#1 of 6)",
            "PiDichotomy.RootSystems.ade_class_i_exact_six"
        },
        {
            "A3", "A_3 = D_3 Cuboctahedron", "S^2 (3D)", 12, "Class I",
            "pi/3 (60 deg, t=1)", "pi/4 (45 deg, sq. face t^2=2)",
            "t^2 - 2 = 0 (monic)", "A = 2 (D_3 FCC anisotropic!)",
            "None — Unique Class I shell on S^2 (0/5 Platonic solids are Class I)",
            "PiDichotomy.Polytopes.cuboctahedron_class_i"
        },
        {
            "D4", "D_4 24-Cell (Triality Shell)", "S^3 (4D)", 24, "Class I",
            "pi/3 (60 deg, t=1)", "pi/4 (45 deg, triality t^2=2)",
            "t^2 - 2 = 0 (monic)", "A = 1 (UNIQUE D_n with A=1: A=2/(n-2) => n=4)",
            "None — Dual pi-Rational AND Elastic 4-Design (regular 4-polytope)",
            "PiDefect.FourDesignIsotropy.dn_all_n_zener_and_uniqueness_d4"
        },
        {
            "A7", "A_7 Root Shell (Rank-7 Discovery)", "S^6 (7D->3D Coxeter)", 56, "Class I",
            "pi/3 (60 deg, t=1)", "pi/3 (t^2 = 2*8/(4*4) = 1)",
            "t - 1 = 0 (monic)", "non-4-design",
            "None — h=4 hits exact integer 2(n+1)/(h(n+1-h)) = 16/16 = 1!",
            "PiDichotomy.RootSystems.an_class_i_iff_2_3_7"
        },
        {
            "D8", "D_8 Root Shell (Rank-8 Base)", "S^7 (8D->3D Coxeter)", 112, "Class I",
            "pi/3 (60 deg, t=1)", "pi/3 (t^2 = 8/8 = 1)",
            "t - 1 = 0 (monic)", "A = 1/3 (anisotropic R5 control)",
            "None — 8/n integer in {1,2,3} for n>=5 iff n=8!",
            "PiDichotomy.RootSystems.dn_class_i_iff_3_4_8"
        },
        {
            "E8", "E_8 Root Shell (Deep vs Shallow Split)", "S^7 (8D->3D Coxeter)", 240, "Class I",
            "pi/3 (60 deg, t=1)", "D_8 deep: pi/4 (t^2=2) | A_8 shallow: t=3/2 pi-defect!",
            "Deep t^2=2 (monic) | Shallow 2t-3=0 (non-monic)",
            "A = 1 (exact 4-design: 112+128 roots, alpha=576, beta=192)",
            "D_8 deep hole (omega_1/2, 14-vert beta_7) Class I; A_8 shallow hole (omega_2/3) pi-defect!",
            "PiDichotomy.RootSystems.e8_deep_rational_shallow_defect"
        },
        {
            "E6", "E_6 Root Shell (Class II Contrast)", "S^5 (6D->3D Coxeter)", 72, "Class II",
            "pi/3 (60 deg, t=1)", "52.2388 deg (t^2 = 3/2)",
            "2t^2 - 3 = 0 (non-monic)", "non-4-design",
            "Deg-2 non-monic (2 does not divide 3) at 16-vertex omega_1/omega_6 facet",
            "PiDichotomy.RootSystems.e6_class_ii_obstruction"
        },
        {
            "E7", "E_7 Root Shell (Class II Contrast)", "S^6 (7D->3D Coxeter)", 126, "Class II",
            "pi/3 (60 deg, t=1)", "54.7356 deg (t^2 = 4/3)",
            "3t^2 - 4 = 0 (non-monic)", "non-4-design",
            "Deg-2 non-monic (3 does not divide 4) at 27-vertex omega_7 facet",
            "PiDichotomy.RootSystems.e7_class_ii_obstruction"
        },
        {
            "LEECH24", "Leech Lambda_24(4) Decoupling", "S^23 (24D->3D Golay)", 196560, "Class II",
            "pi/3 (60 deg, t=1)", "Euclidean deep=pi/4 | Spherical 1 < t^2 <= 3/2 < 2!",
            "Deg-9 cert f=(2t-1)(20t^4+12t^3-t^2-t)^2 (E=5/4368>0)",
            "A = 1 (exact 11-design from G_24: alpha=967680, beta=322560)",
            "Type-3 552-facet (t^2<=3/2) + deg-9 cert traps t^2 in Q\\Z without enumerating 1.2e21 facets!",
            "PiDichotomy.LeechDecoupling.leech_spherical_class_ii_decoupling"
        },
    };
    return kAtlas;
}

SteklovSummary computeSteklovExact(int N) {
    if (N < 2) N = 2;
    if (N > 64) N = 64;
    if (N % 2 != 0) N += 1;

    SteklovSummary out;
    out.N = N;
    out.M = N / 2;
    const int64_t M = out.M;
    out.s0 = RatQ::make(2 * M * M + 6 * M + 1, 3 * (M + 1));

    // Exact Archimedes Riesz bounds for d=1: 49/242 <= 2/pi^2 <= 10082/49729
    out.archLoD1 = RatQ::make(49, 242);
    out.archHiD1 = RatQ::make(10082, 49729);

    const double theta1 = kPi / static_cast<double>(N);
    const double s1 = std::sin(theta1);
    out.g1Value = 2.0 / (static_cast<double>(N * N) * s1 * s1);
    out.rieszLimitD1 = 2.0 / (kPi * kPi);

    // Exact Schur symbol defect across m = 0..M: guaranteed in [1/(2M), 1/M)
    double maxDef = 0.0;
    for (int m = 0; m <= out.M; ++m) {
        RatQ mu = RatQ::make((2 * m + 1) * (2 * M + 1 - 2 * m), M + 1);
        RatQ normMu = mu / RatQ::make(2 * M, 1);
        RatQ xi = RatQ::make(m, 2 * M);
        RatQ lim = RatQ::make(4, 1) * xi * (RatQ::make(1, 1) - RatQ::make(2, 1) * xi);
        RatQ def = normMu - lim;
        double dVal = def.toDouble();
        if (dVal > maxDef) maxDef = dVal;
    }
    out.maxSymbolDefect = maxDef;

    if (N == 2) {
        out.galoisClass = "PURE_Q";
        out.galoisLabel = "Pure-Q A_2 and S_2";
        out.fieldName = "Q";
        out.isRationalSn = true;
        out.exactRowText = "S_2 = [3/2]";
        out.obstructionNote = "Trivial rational ring (M=1).";
    } else if (N == 4) {
        out.galoisClass = "PURE_Q";
        out.galoisLabel = "Pure-Q A_4 and S_4";
        out.fieldName = "Q";
        out.isRationalSn = true;
        out.exactRowText = "S_4 = [7/3, -2/3]";
        out.obstructionNote = "Eigenvalues 5/3, 3 (exact Q).";
    } else if (N == 6) {
        out.galoisClass = "PURE_Q";
        out.galoisLabel = "Pure-Q A_6 and S_6";
        out.fieldName = "Q";
        out.isRationalSn = true;
        out.exactRowText = "S_6 = [37/12, -2/3, -2/3]";
        out.obstructionNote = "Largest pure-Q A_N ring (eigenvalues 7/4, 15/4).";
    } else if (N == 8) {
        out.galoisClass = "STRICT_DESCENT";
        out.galoisLabel = "Strict Galois Descent Q(sqrt(2)) -> Q";
        out.fieldName = "Q(sqrt(2))";
        out.isRationalSn = true;
        out.isStrictDescent = true;
        out.exactRowText = "S_8 = [19/5, -4/5, -2/5, -4/5]";
        out.obstructionNote = "B_8 B_8^T cancels sqrt(2) identically -> rational Schur complement!";
    } else if (N == 12) {
        out.galoisClass = "STRICT_DESCENT_MAX";
        out.galoisLabel = "Strict Galois Descent Q(sqrt(3)) -> Q (UNIQUE MAX!)";
        out.fieldName = "Q(sqrt(3))";
        out.isRationalSn = true;
        out.isStrictDescent = true;
        out.exactRowText = "S_12 = [109/21, -8/7, -8/21, -2/7, -8/21, -8/7]";
        out.obstructionNote = "B_12 B_12^T cancels sqrt(3) identically; row sum 13/7, M-matrix 109 > 70!";
    } else if (N == 10) {
        out.galoisClass = "OBSTRUCTION";
        out.galoisLabel = "Galois Obstruction in Q(sqrt(5))!";
        out.fieldName = "Q(sqrt(5))";
        out.isRationalSn = false;
        out.exactRowText = "s_0 = 9/2 in Q, but 150*s_1 = -100 - 20*sqrt(5) NOT in Q";
        out.obstructionNote = "Explicit Lean theorem ring_n10_galois_obstruction: sqrt(5) fails to cancel (-20 != 0)!";
    } else {
        out.galoisClass = "IRRATIONAL";
        out.galoisLabel = "Non-Niven Ring (M=" + std::to_string(out.M) + " not in {1,2,3,4,6})";
        out.fieldName = "Q(cos(2*pi/" + std::to_string(out.M) + "))";
        out.isRationalSn = false;
        out.exactRowText = "s_0 = " + out.s0.toString() + " (diagonal rational; off-diagonal irrational)";
        out.obstructionNote = "Monic Chebyshev rational-root theorem forbids rational S_N; g_d(N) -> 2/(pi^2 d^2).";
    }
    return out;
}

// Exact 120 vertices of the 600-cell V_120 on unit S^3.
static std::vector<std::array<float, 4>> generateV120Vertices() {
    std::vector<std::array<float, 4>> pts;
    pts.reserve(120);
    // 8 axis vertices: permutations of (+/-1, 0, 0, 0)
    for (int i = 0; i < 4; ++i) {
        for (float s : {-1.0f, 1.0f}) {
            std::array<float, 4> p = {0.0f, 0.0f, 0.0f, 0.0f};
            p[i] = s;
            pts.push_back(p);
        }
    }
    // 16 half-integer vertices: (+/-1/2, +/-1/2, +/-1/2, +/-1/2)
    for (int mask = 0; mask < 16; ++mask) {
        pts.push_back({
            (mask & 1) ? 0.5f : -0.5f,
            (mask & 2) ? 0.5f : -0.5f,
            (mask & 4) ? 0.5f : -0.5f,
            (mask & 8) ? 0.5f : -0.5f,
        });
    }
    // 96 even permutations of (+/-phi/2, +/-1/2, +/-1/(2*phi), 0)
    const float phi = 0.5f * (1.0f + std::sqrt(5.0f));
    const float a = 0.5f * phi;
    const float b = 0.5f;
    const float c = 0.5f / phi;
    static constexpr int kEvenPerms[12][4] = {
        {0, 1, 2, 3}, {0, 2, 3, 1}, {0, 3, 1, 2},
        {1, 0, 3, 2}, {1, 2, 0, 3}, {1, 3, 2, 0},
        {2, 0, 1, 3}, {2, 1, 3, 0}, {2, 3, 0, 1},
        {3, 0, 2, 1}, {3, 1, 0, 2}, {3, 2, 1, 0},
    };
    for (const auto &perm : kEvenPerms) {
        for (int sm = 0; sm < 8; ++sm) {
            float vals[4] = {
                (sm & 1) ? a : -a,
                (sm & 2) ? b : -b,
                (sm & 4) ? c : -c,
                0.0f,
            };
            std::array<float, 4> p {};
            for (int k = 0; k < 4; ++k) p[k] = vals[perm[k]];
            pts.push_back(p);
        }
    }
    return pts;
}

// ---------------------------------------------------------------------------------------------
// Stage v2.0 geometry. Coordinates are Y-up (camera orbits about +Y); 4D meshes live on / near S^3
// and are stereographically projected by the GPU, planar scenes keep w ~ 0.
// ---------------------------------------------------------------------------------------------

namespace {

using VecD = std::vector<double>;

double dotD(const VecD &a, const VecD &b) {
    double s = 0.0;
    for (size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
    return s;
}

double norm4(const Vertex4D &v) {
    return std::sqrt(static_cast<double>(v.x) * v.x + static_cast<double>(v.y) * v.y +
                     static_cast<double>(v.z) * v.z + static_cast<double>(v.w) * v.w);
}

double dot4(const Vertex4D &a, const Vertex4D &b) {
    return static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y +
           static_cast<double>(a.z) * b.z + static_cast<double>(a.w) * b.w;
}

Vertex4D vtx(float x, float y, float z, float w, float r, float g, float b, float base,
             VertexClass c = VC_NORMAL) {
    return Vertex4D{x, y, z, w, r, g, b, classedSize(base, c)};
}

struct Rgb { float r, g, b; };

Rgb mixRgb(const Rgb &a, const Rgb &b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

// Curated luminous palette (display-referred, tuned for additive HDR glow).
constexpr Rgb kCyan{0.30f, 0.86f, 1.00f};
constexpr Rgb kGold{1.00f, 0.80f, 0.30f};
constexpr Rgb kEmerald{0.28f, 1.00f, 0.64f};
constexpr Rgb kCoral{1.00f, 0.44f, 0.36f};
constexpr Rgb kCrimson{1.00f, 0.26f, 0.22f};
constexpr Rgb kAmber{1.00f, 0.66f, 0.18f};
constexpr Rgb kRose{1.00f, 0.42f, 0.74f};
constexpr Rgb kViolet{0.70f, 0.52f, 1.00f};
constexpr Rgb kPeriwinkle{0.52f, 0.62f, 1.00f};
constexpr Rgb kTeal{0.26f, 0.96f, 0.88f};

std::string fmtDeg(double radians) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f°", radians * 180.0 / kPi);
    return buf;
}

std::string fmtFixed(double v, int prec) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    return buf;
}

void addEdge(MeshBundle &m, uint32_t a, uint32_t b) {
    m.edges.push_back(a);
    m.edges.push_back(b);
}

void addLabel(MeshBundle &m, uint32_t v, std::string text, const Rgb &c) {
    m.labels.push_back(MeshLabel{v, std::move(text), c.r, c.g, c.b});
}

// Gauss-Jordan inverse of a small SPD Gram matrix (simple-root Gram matrices are positive definite).
std::vector<VecD> invertMatrix(std::vector<VecD> a) {
    const size_t n = a.size();
    std::vector<VecD> inv(n, VecD(n, 0.0));
    for (size_t i = 0; i < n; ++i) inv[i][i] = 1.0;
    for (size_t col = 0; col < n; ++col) {
        size_t piv = col;
        for (size_t r = col + 1; r < n; ++r)
            if (std::fabs(a[r][col]) > std::fabs(a[piv][col])) piv = r;
        std::swap(a[col], a[piv]);
        std::swap(inv[col], inv[piv]);
        const double d = a[col][col];
        if (std::fabs(d) < 1e-12) continue;
        for (size_t k = 0; k < n; ++k) { a[col][k] /= d; inv[col][k] /= d; }
        for (size_t r = 0; r < n; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (size_t k = 0; k < n; ++k) { a[r][k] -= f * a[col][k]; inv[r][k] -= f * inv[col][k]; }
        }
    }
    return inv;
}

// Fundamental weight omega_j: the vector in span(simple) with <omega_j, alpha_i> = delta_ij (simply laced).
VecD fundamentalWeight(const std::vector<VecD> &simple, size_t j) {
    const size_t r = simple.size();
    std::vector<VecD> gram(r, VecD(r, 0.0));
    for (size_t a = 0; a < r; ++a)
        for (size_t b = 0; b < r; ++b) gram[a][b] = dotD(simple[a], simple[b]);
    const auto ginv = invertMatrix(gram);
    VecD w(simple[0].size(), 0.0);
    for (size_t k = 0; k < r; ++k)
        for (size_t i = 0; i < w.size(); ++i) w[i] += 2.0 * ginv[j][k] * simple[k][i];
    return w;
}

// Real 2-plane of the Coxeter element c = s_1 ... s_r for eigenvalue exp(2 pi i m / h):
// spectral projector sum_k e^{-i k theta} c^k v0, split into real / imaginary parts.
bool coxeterPlane(const std::vector<VecD> &simple, int h, int m, VecD *aOut, VecD *bOut) {
    const size_t n = simple[0].size();
    for (int attempt = 0; attempt < 4; ++attempt) {
        VecD v(n);
        for (size_t i = 0; i < n; ++i)
            v[i] = std::sin(1.7 * static_cast<double>(i) + 0.31 + attempt) +
                   0.5 * std::cos(0.93 * static_cast<double>(i * i) + 1.1 * attempt);
        VecD a(n, 0.0), b(n, 0.0);
        for (int k = 0; k < h; ++k) {
            const double th = 2.0 * kPi * m * k / h;
            for (size_t i = 0; i < n; ++i) { a[i] += std::cos(th) * v[i]; b[i] += std::sin(th) * v[i]; }
            for (auto it = simple.rbegin(); it != simple.rend(); ++it) {  // v <- c v
                const double f = 2.0 * dotD(v, *it) / dotD(*it, *it);
                for (size_t i = 0; i < n; ++i) v[i] -= f * (*it)[i];
            }
        }
        const double na = std::sqrt(dotD(a, a));
        if (na < 1e-6) continue;
        for (auto &x : a) x /= na;
        const double ab = dotD(a, b);
        for (size_t i = 0; i < n; ++i) b[i] -= ab * a[i];
        const double nb = std::sqrt(dotD(b, b));
        if (nb < 1e-6) continue;
        for (auto &x : b) x /= nb;
        *aOut = a;
        *bOut = b;
        return true;
    }
    return false;
}

}  // namespace

bool buildRootSystem(const std::string &id, std::vector<std::vector<double>> *roots,
                     std::vector<std::vector<double>> *simple, int *coxeterH) {
    if (!roots || !simple || !coxeterH || id.size() < 2) return false;
    roots->clear();
    simple->clear();
    const char fam = id[0];
    if (fam == 'A' || fam == 'D') {
        const int n = std::atoi(id.c_str() + 1);
        if (n < 1 || n > 32) return false;
        if (fam == 'A') {
            const int dim = n + 1;
            for (int i = 0; i < dim; ++i)
                for (int j = 0; j < dim; ++j) {
                    if (i == j) continue;
                    VecD r(dim, 0.0);
                    r[i] = 1.0; r[j] = -1.0;
                    roots->push_back(r);
                }
            for (int i = 0; i < n; ++i) {
                VecD s(dim, 0.0);
                s[i] = 1.0; s[i + 1] = -1.0;
                simple->push_back(s);
            }
            *coxeterH = n + 1;
            return true;
        }
        if (n < 3) return false;
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j)
                for (double si : {-1.0, 1.0})
                    for (double sj : {-1.0, 1.0}) {
                        VecD r(n, 0.0);
                        r[i] = si; r[j] = sj;
                        roots->push_back(r);
                    }
        for (int i = 0; i + 1 < n; ++i) {
            VecD s(n, 0.0);
            s[i] = 1.0; s[i + 1] = -1.0;
            simple->push_back(s);
        }
        VecD last(n, 0.0);
        last[n - 2] = 1.0; last[n - 1] = 1.0;
        simple->push_back(last);
        *coxeterH = 2 * n - 2;
        return true;
    }
    if (id != "E6" && id != "E7" && id != "E8") return false;

    // E_8 (Bourbaki): +-e_i +- e_j and 1/2(+-1,...,+-1) with an even number of minus signs.
    std::vector<VecD> e8;
    for (int i = 0; i < 8; ++i)
        for (int j = i + 1; j < 8; ++j)
            for (double si : {-1.0, 1.0})
                for (double sj : {-1.0, 1.0}) {
                    VecD r(8, 0.0);
                    r[i] = si; r[j] = sj;
                    e8.push_back(r);
                }
    for (int mask = 0; mask < 256; ++mask) {
        if (__builtin_popcount(static_cast<unsigned>(mask)) % 2 != 0) continue;
        VecD r(8);
        for (int i = 0; i < 8; ++i) r[i] = (mask >> i & 1) ? -0.5 : 0.5;
        e8.push_back(r);
    }
    std::vector<VecD> s8(8, VecD(8, 0.0));
    s8[0] = {0.5, -0.5, -0.5, -0.5, -0.5, -0.5, -0.5, 0.5};
    s8[1][0] = 1.0; s8[1][1] = 1.0;
    for (int k = 2; k < 8; ++k) { s8[k][k - 1] = 1.0; s8[k][k - 2] = -1.0; }

    const size_t rank = (id == "E8") ? 8 : (id == "E7" ? 7 : 6);
    std::vector<VecD> complement;  // fundamental weights dual to the dropped simple roots
    for (size_t j = rank; j < 8; ++j) complement.push_back(fundamentalWeight(s8, j));
    for (const auto &r : e8) {
        bool keep = true;
        for (const auto &w : complement)
            if (std::fabs(dotD(r, w)) > 1e-9) { keep = false; break; }
        if (keep) roots->push_back(r);
    }
    simple->assign(s8.begin(), s8.begin() + static_cast<long>(rank));
    *coxeterH = (id == "E8") ? 30 : (id == "E7" ? 18 : 12);
    return true;
}

namespace {

// Null vector of three vectors in R^4 (generalised cross product via 3x3 minors).
void cross4(const double a[4], const double b[4], const double c[4], double out[4]) {
    auto det3 = [](double m00, double m01, double m02, double m10, double m11, double m12,
                   double m20, double m21, double m22) {
        return m00 * (m11 * m22 - m12 * m21) - m01 * (m10 * m22 - m12 * m20) + m02 * (m10 * m21 - m11 * m20);
    };
    out[0] = det3(a[1], a[2], a[3], b[1], b[2], b[3], c[1], c[2], c[3]);
    out[1] = -det3(a[0], a[2], a[3], b[0], b[2], b[3], c[0], c[2], c[3]);
    out[2] = det3(a[0], a[1], a[3], b[0], b[1], b[3], c[0], c[1], c[3]);
    out[3] = -det3(a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2]);
}

// Locates the deepest covering hole of a unit point set near `seedDir`: deterministic hill-climb on the
// min-angle, then snaps to the exact circumcentre of the 4 nearest points (equal-dot linear system).
bool findDeepHole(const std::vector<Vertex4D> &pts, uint32_t count, const double seedDir[4], double out[4],
                  std::vector<uint32_t> *nearest) {
    auto minAngle = [&](const double *x) {
        double best = -2.0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto &v = pts[i];
            best = std::max(best, v.x * x[0] + v.y * x[1] + v.z * x[2] + v.w * x[3]);
        }
        return std::acos(std::min(1.0, best));
    };
    uint64_t lcg = 0x9E3779B97F4A7C15ULL;
    auto rnd = [&lcg]() {  // portable deterministic uniform in [-1, 1]
        lcg = lcg * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(lcg >> 11) / static_cast<double>(1ULL << 52) - 1.0;
    };
    double best[4] = {seedDir[0], seedDir[1], seedDir[2], seedDir[3]};
    double bestA = -1.0;
    for (int start = 0; start < 40; ++start) {
        double x[4];
        double n = 0.0;
        for (int k = 0; k < 4; ++k) { x[k] = seedDir[k] + 0.30 * rnd(); n += x[k] * x[k]; }
        n = std::sqrt(n);
        for (double &v : x) v /= n;
        double cur = minAngle(x), step = 0.05;
        for (int it = 0; it < 500 && step > 1e-7; ++it) {
            double y[4], m = 0.0;
            for (int k = 0; k < 4; ++k) { y[k] = x[k] + step * rnd(); m += y[k] * y[k]; }
            m = std::sqrt(m);
            for (double &v : y) v /= m;
            const double a = minAngle(y);
            if (a > cur) { std::copy(y, y + 4, x); cur = a; } else step *= 0.97;
        }
        if (cur > bestA) { bestA = cur; std::copy(x, x + 4, best); }
    }
    if (bestA <= 0.0) return false;
    std::vector<std::pair<double, uint32_t>> d;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &v = pts[i];
        d.emplace_back(-(v.x * best[0] + v.y * best[1] + v.z * best[2] + v.w * best[3]), i);
    }
    std::sort(d.begin(), d.end());
    auto P = [&pts](uint32_t i) { return std::array<double, 4>{pts[i].x, pts[i].y, pts[i].z, pts[i].w}; };
    const auto p0 = P(d[0].second), p1 = P(d[1].second), p2 = P(d[2].second), p3 = P(d[3].second);
    double a[4], b[4], c[4], nvec[4];
    for (int k = 0; k < 4; ++k) { a[k] = p1[k] - p0[k]; b[k] = p2[k] - p0[k]; c[k] = p3[k] - p0[k]; }
    cross4(a, b, c, nvec);
    const double nn = std::sqrt(nvec[0] * nvec[0] + nvec[1] * nvec[1] + nvec[2] * nvec[2] + nvec[3] * nvec[3]);
    if (nn < 1e-12) {
        std::copy(best, best + 4, out);
    } else {
        const double sgn = (nvec[0] * best[0] + nvec[1] * best[1] + nvec[2] * best[2] + nvec[3] * best[3]) < 0 ? -1.0 : 1.0;
        for (int k = 0; k < 4; ++k) out[k] = sgn * nvec[k] / nn;
    }
    if (nearest) {
        nearest->clear();
        double top = -2.0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto &v = pts[i];
            top = std::max(top, v.x * out[0] + v.y * out[1] + v.z * out[2] + v.w * out[3]);
        }
        for (uint32_t i = 0; i < count; ++i) {
            const auto &v = pts[i];
            if (top - (v.x * out[0] + v.y * out[1] + v.z * out[2] + v.w * out[3]) < 1e-5) nearest->push_back(i);
        }
    }
    return true;
}

}  // namespace

static MeshBundle buildV120OrV720Mesh(bool includeV600, bool showCoveringWitness) {
    MeshBundle mesh;
    const auto v120 = generateV120Vertices();
    const float phi = 0.5f * (1.0f + std::sqrt(5.0f));
    const float nnDot = 0.5f * phi;  // cos(pi/5) = phi/2

    mesh.vertices.reserve(includeV600 ? 740 : 140);
    for (const auto &p : v120) {
        // 4D depth palette: cyan (w < 0) -> ice white -> gold (w > 0); size breathes with w on the GPU.
        const float t = 0.5f * (p[3] + 1.0f);
        const Rgb c = t < 0.5f ? mixRgb(kCyan, Rgb{0.80f, 0.92f, 1.0f}, t * 2.0f)
                               : mixRgb(Rgb{0.80f, 0.92f, 1.0f}, kGold, (t - 0.5f) * 2.0f);
        mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], c.r, c.g, c.b, includeV600 ? 7.0f : 9.0f));
    }

    // Exact 720 nearest-neighbour edges of V_120 (degree 12 at every vertex).
    for (uint32_t i = 0; i < v120.size(); ++i) {
        for (uint32_t j = i + 1; j < v120.size(); ++j) {
            float d = v120[i][0] * v120[j][0] + v120[i][1] * v120[j][1] +
                      v120[i][2] * v120[j][2] + v120[i][3] * v120[j][3];
            if (std::fabs(d - nnDot) < 1e-3f) addEdge(mesh, i, j);
        }
    }

    std::vector<std::array<float, 4>> duals;
    if (includeV600) {
        // Dual 120-cell V_600: normalized centroids of the 600 regular tetrahedral cells of V_120.
        std::vector<std::vector<uint32_t>> adj(120);
        for (size_t e = 0; e + 1 < mesh.edges.size(); e += 2) {
            adj[mesh.edges[e]].push_back(mesh.edges[e + 1]);
            adj[mesh.edges[e + 1]].push_back(mesh.edges[e]);
        }
        auto linked = [&adj](uint32_t x, uint32_t y) {
            return std::find(adj[x].begin(), adj[x].end(), y) != adj[x].end();
        };
        duals.reserve(600);
        for (uint32_t a = 0; a < 120; ++a)
            for (uint32_t b : adj[a]) {
                if (b <= a) continue;
                for (uint32_t c : adj[a]) {
                    if (c <= b || !linked(b, c)) continue;
                    for (uint32_t d : adj[a]) {
                        if (d <= c || !linked(b, d) || !linked(c, d)) continue;
                        float s[4];
                        for (int k = 0; k < 4; ++k) s[k] = v120[a][k] + v120[b][k] + v120[c][k] + v120[d][k];
                        const float inv = 1.0f / std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2] + s[3] * s[3]);
                        duals.push_back({s[0] * inv, s[1] * inv, s[2] * inv, s[3] * inv});
                    }
                }
            }
        for (const auto &p : duals) {
            const float t = 0.5f * (p[3] + 1.0f);
            const Rgb c = mixRgb(kRose, kViolet, t);
            mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], c.r, c.g, c.b, 4.2f));
        }
        // 1200 edges of the dual 120-cell: nearest-neighbour pairs among the 600 cell centroids.
        float best = -2.0f;
        for (size_t i = 1; i < duals.size(); ++i) {
            const float d = duals[0][0] * duals[i][0] + duals[0][1] * duals[i][1] +
                            duals[0][2] * duals[i][2] + duals[0][3] * duals[i][3];
            best = std::max(best, d);
        }
        for (uint32_t i = 0; i < duals.size(); ++i)
            for (uint32_t j = i + 1; j < duals.size(); ++j) {
                const float d = duals[i][0] * duals[j][0] + duals[i][1] * duals[j][1] +
                                duals[i][2] * duals[j][2] + duals[i][3] * duals[j][3];
                if (std::fabs(d - best) < 1e-4f) addEdge(mesh, 120 + i, 120 + j);
            }
    }

    mesh.highlightOffset = static_cast<uint32_t>(mesh.vertices.size());
    if (showCoveringWitness) {
        // Canonical regular tetrahedral cell around P_0 = (+1,0,0,0): its circumcenter is the V_120 deep hole.
        // (v1 seeded the cell with index 0 = (-1,0,0,0) but neighbours of (+1,0,0,0) -> not a cell.)
        uint32_t p0 = 0;
        for (uint32_t j = 0; j < 120; ++j)
            if (v120[j][0] > 0.999f) p0 = j;
        std::vector<uint32_t> n0;
        for (uint32_t j = 0; j < 120; ++j)
            if (j != p0 && std::fabs(v120[j][0] - nnDot) < 1e-3f) n0.push_back(j);
        auto d4 = [&v120](uint32_t a, uint32_t b) {
            return v120[a][0] * v120[b][0] + v120[a][1] * v120[b][1] + v120[a][2] * v120[b][2] + v120[a][3] * v120[b][3];
        };
        uint32_t tet[4] = {0, 0, 0, 0};
        bool found = false;
        for (size_t i = 0; i < n0.size() && !found; ++i)
            for (size_t j = i + 1; j < n0.size() && !found; ++j) {
                if (std::fabs(d4(n0[i], n0[j]) - nnDot) > 1e-3f) continue;
                for (size_t k = j + 1; k < n0.size() && !found; ++k) {
                    if (std::fabs(d4(n0[i], n0[k]) - nnDot) < 1e-3f && std::fabs(d4(n0[j], n0[k]) - nnDot) < 1e-3f) {
                        tet[0] = p0; tet[1] = n0[i]; tet[2] = n0[j]; tet[3] = n0[k];
                        found = true;
                    }
                }
            }
        if (found) {
            float c[4] = {0, 0, 0, 0};
            for (uint32_t t : tet)
                for (int k = 0; k < 4; ++k) c[k] += v120[t][k];
            const float inv = 1.0f / std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2] + c[3] * c[3]);
            for (float &x : c) x *= inv;

            const uint32_t witnessIdx = static_cast<uint32_t>(mesh.vertices.size());
            if (includeV600) {
                // W_1 = Q_01: global deep hole of the two-orbit union, equidistant from 1 V_120 vertex and
                // 5 V_600 cell centres (covering radius 13.8923 deg); located then snapped exactly.
                double hole[4];
                std::vector<uint32_t> near;
                const double seed[4] = {c[0], c[1], c[2], c[3]};
                const uint32_t total = static_cast<uint32_t>(mesh.vertices.size());
                if (findDeepHole(mesh.vertices, total, seed, hole, &near)) {
                    mesh.vertices.push_back(vtx(static_cast<float>(hole[0]), static_cast<float>(hole[1]),
                                                static_cast<float>(hole[2]), static_cast<float>(hole[3]),
                                                kCrimson.r, kCrimson.g, kCrimson.b, 15.0f, VC_WITNESS));
                    double top = -2.0;
                    for (uint32_t i : near) {
                        addEdge(mesh, witnessIdx, i);
                        top = std::max(top, dot4(mesh.vertices[witnessIdx], mesh.vertices[i]));
                    }
                    int n120 = 0;
                    for (uint32_t i : near) n120 += (i < 120) ? 1 : 0;
                    char cap[128];
                    std::snprintf(cap, sizeof cap, "W₁ = Q₀₁ deep hole · θ_cov = %.4f° (%d+%d)",
                                  std::acos(std::clamp(top, -1.0, 1.0)) * 180.0 / kPi, n120,
                                  static_cast<int>(near.size()) - n120);
                    addLabel(mesh, witnessIdx, cap, kCrimson);
                    for (uint32_t i : near)
                        if (i >= 120) { addLabel(mesh, i, "V₆₀₀ cell centre", kRose); break; }
                }
            } else {
                mesh.vertices.push_back(vtx(c[0], c[1], c[2], c[3], kCrimson.r, kCrimson.g, kCrimson.b, 15.0f, VC_WITNESS));
                const double th = std::acos(std::clamp(dot4(mesh.vertices[witnessIdx], mesh.vertices[p0]), -1.0, 1.0));
                addLabel(mesh, witnessIdx, "deep hole · θ_cov = " + fmtDeg(th), kCrimson);
                addLabel(mesh, tet[1], "packing θ_pack = " + fmtDeg(0.5 * std::acos(static_cast<double>(nnDot))), kEmerald);
                for (uint32_t t : tet) addEdge(mesh, witnessIdx, t);
            }
        }
    }
    mesh.highlightCount = static_cast<uint32_t>(mesh.vertices.size()) - mesh.highlightOffset;
    return mesh;
}

namespace {

struct CoxeterShell {
    std::vector<VecD> roots;
    std::vector<std::array<float, 4>> proj;  // 4D Coxeter-plane coordinates (scaled into the unit ball)
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    VecD planeA1, planeB1, planeA2, planeB2;
    float scale = 1.0f;
    int h = 0;
};

std::array<float, 4> projectCoxeter(const CoxeterShell &s, const VecD &v) {
    return {static_cast<float>(dotD(v, s.planeA1)) * s.scale, static_cast<float>(dotD(v, s.planeB1)) * s.scale,
            static_cast<float>(dotD(v, s.planeA2)) * s.scale, static_cast<float>(dotD(v, s.planeB2)) * s.scale};
}

// Cached (per root-system id) exact Coxeter-plane projection to R^4 with nearest-neighbour edges.
const CoxeterShell *coxeterShell(const std::string &systemId, int m2) {
    static std::mutex mu;
    static std::map<std::string, CoxeterShell> cache;
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(systemId);
    if (it != cache.end()) return &it->second;

    CoxeterShell s;
    std::vector<VecD> simple;
    if (!buildRootSystem(systemId, &s.roots, &simple, &s.h)) return nullptr;
    if (!coxeterPlane(simple, s.h, 1, &s.planeA1, &s.planeB1)) return nullptr;
    if (!coxeterPlane(simple, s.h, m2, &s.planeA2, &s.planeB2)) {
        s.planeA2 = VecD(s.planeA1.size(), 0.0);
        s.planeB2 = VecD(s.planeA1.size(), 0.0);
    }
    float maxN = 1e-6f;
    std::vector<std::array<float, 4>> raw;
    raw.reserve(s.roots.size());
    for (const auto &r : s.roots) {
        s.scale = 1.0f;
        const auto p = projectCoxeter(s, r);
        raw.push_back(p);
        maxN = std::max(maxN, std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2] + p[3] * p[3]));
    }
    s.scale = 0.96f / maxN;
    for (auto &p : raw)
        for (float &x : p) x *= s.scale;
    s.proj = std::move(raw);

    // Nearest neighbours on the root shell: <r, r'> = 1 (60 degrees). Keep the shortest projected chords
    // up to a GPU-friendly budget (E_8: all 6720; D_24 proxy: the 8000 most local of 48576).
    struct Cand { float d; uint32_t a, b; };
    std::vector<Cand> cands;
    const size_t n = s.roots.size();
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = i + 1; j < n; ++j) {
            if (std::fabs(dotD(s.roots[i], s.roots[j]) - 1.0) > 1e-9) continue;
            float d2 = 0.0f;
            for (int k = 0; k < 4; ++k) d2 += (s.proj[i][k] - s.proj[j][k]) * (s.proj[i][k] - s.proj[j][k]);
            cands.push_back({d2, i, j});
        }
    constexpr size_t kEdgeBudget = 8000;
    if (cands.size() > kEdgeBudget) {
        std::nth_element(cands.begin(), cands.begin() + kEdgeBudget, cands.end(),
                         [](const Cand &x, const Cand &y) { return x.d < y.d; });
        cands.resize(kEdgeBudget);
    }
    for (const auto &c : cands) s.edges.emplace_back(c.a, c.b);
    return &cache.emplace(systemId, std::move(s)).first->second;
}

// Greedy-with-backtracking clique of mutually-adjacent roots (<r_i, r_j> = 1) of the requested size.
bool findRootClique(const std::vector<VecD> &roots, size_t want, std::vector<uint32_t> *out) {
    std::vector<uint32_t> cur;
    std::function<bool(uint32_t)> rec = [&](uint32_t start) -> bool {
        if (cur.size() == want) return true;
        for (uint32_t i = start; i < roots.size(); ++i) {
            bool ok = true;
            for (uint32_t c : cur)
                if (std::fabs(dotD(roots[c], roots[i]) - 1.0) > 1e-9) { ok = false; break; }
            if (!ok) continue;
            cur.push_back(i);
            if (rec(i + 1)) return true;
            cur.pop_back();
        }
        return false;
    };
    if (!rec(0)) return false;
    *out = cur;
    return true;
}

// Adds a witness at direction `dir` (rescaled onto the root shell) with rays to its nearest roots.
uint32_t addCoxeterWitness(MeshBundle &mesh, const CoxeterShell &s, VecD dir, const Rgb &col,
                           const std::string &caption, size_t maxRays = 64) {
    const double nd = std::sqrt(dotD(dir, dir));
    if (nd < 1e-9) return UINT32_MAX;
    const double rootLen = std::sqrt(dotD(s.roots[0], s.roots[0]));
    for (auto &x : dir) x *= rootLen / nd;
    double best = -1e9;
    for (const auto &r : s.roots) best = std::max(best, dotD(r, dir));
    const auto p = projectCoxeter(s, dir);
    const uint32_t wi = static_cast<uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], col.r, col.g, col.b, 15.0f, VC_WITNESS));
    size_t rays = 0;
    for (uint32_t i = 0; i < s.roots.size() && rays < maxRays; ++i)
        if (std::fabs(dotD(s.roots[i], dir) - best) < 1e-6) { addEdge(mesh, wi, i); ++rays; }
    const double th = std::acos(std::clamp(best / (rootLen * rootLen), -1.0, 1.0));
    addLabel(mesh, wi, caption + " · " + std::to_string(rays) + " roots @ " + fmtDeg(th), col);
    return wi;
}

MeshBundle buildCoxeterMesh(const std::string &id, bool showCoveringWitness, bool showShallowSplit) {
    MeshBundle mesh;
    std::string sys = id;
    int m2 = 3;
    Rgb c0 = kEmerald, c1 = kCyan;
    size_t weightIdx = 0;
    if (id == "A7") { m2 = 3; c0 = kCyan; c1 = kViolet; weightIdx = 3; }
    else if (id == "D8") { m2 = 3; c0 = kEmerald; c1 = kCyan; weightIdx = 7; }
    else if (id == "E8") { m2 = 7; c0 = kGold; c1 = kCyan; }
    else if (id == "E6") { m2 = 5; c0 = kAmber; c1 = kCoral; weightIdx = 0; }
    else if (id == "E7") { m2 = 5; c0 = kGold; c1 = kCoral; weightIdx = 6; }
    else if (id == "LEECH24") { sys = "D24"; m2 = 5; c0 = kViolet; c1 = kRose; }

    const CoxeterShell *s = coxeterShell(sys, m2);
    if (!s) return mesh;

    const float n = static_cast<float>(s->roots.size());
    const float base = std::clamp(12.5f - 1.7f * std::log2(n / 12.0f), 3.2f, 11.0f);
    float maxR = 1e-6f;
    for (const auto &p : s->proj) maxR = std::max(maxR, std::sqrt(p[0] * p[0] + p[1] * p[1]));
    for (const auto &p : s->proj) {
        const float t = std::sqrt(p[0] * p[0] + p[1] * p[1]) / maxR;  // Petrie ring index -> palette
        const Rgb c = mixRgb(c0, c1, t);
        mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], c.r, c.g, c.b, base));
    }
    for (const auto &e : s->edges) addEdge(mesh, e.first, e.second);

    mesh.highlightOffset = static_cast<uint32_t>(mesh.vertices.size());
    std::vector<VecD> simple;
    std::vector<VecD> scratchRoots;
    int h = 0;
    buildRootSystem(sys, &scratchRoots, &simple, &h);
    const size_t dim = s->roots[0].size();
    if (id == "E8" && showShallowSplit) {
        // D_8 deep hole omega_1/2 = e_8: 14-root cross-polytope beta_7 at exactly pi/4 (emerald) vs
        // A_8 shallow hole: circumcentre of the simplex {0, r_1..r_8} of an 8-clique of roots (amber).
        VecD deep(dim, 0.0);
        deep[dim - 1] = 1.0;
        addCoxeterWitness(mesh, *s, deep, kEmerald, "D₈ deep hole ω₁/2");
        std::vector<uint32_t> clique;
        if (findRootClique(s->roots, 8, &clique)) {
            VecD c(dim, 0.0);
            for (uint32_t i : clique)
                for (size_t k = 0; k < dim; ++k) c[k] += s->roots[i][k];
            addCoxeterWitness(mesh, *s, c, kAmber, "A₈ shallow hole");
        }
    } else if (showCoveringWitness) {
        VecD dir;
        std::string caption = "covering witness";
        if (id == "E8" || id == "LEECH24") {
            dir.assign(dim, 0.0);
            dir[id == "E8" ? dim - 1 : 0] = 1.0;
            caption = id == "E8" ? "deep hole ω₁/2" : "Euclidean deep hole (D₂₄ shell)";
        } else {
            dir = fundamentalWeight(simple, weightIdx);
            caption = "minuscule ω" + std::to_string(weightIdx + 1) + " facet";
        }
        addCoxeterWitness(mesh, *s, dir, id == "E6" || id == "E7" ? kCrimson : kAmber, caption);
    }
    mesh.highlightCount = static_cast<uint32_t>(mesh.vertices.size()) - mesh.highlightOffset;
    return mesh;
}

// Exact low-rank shells (A_2 hexagon, A_3 cuboctahedron, D_4 24-cell) on the unit S^3 with covering holes.
MeshBundle buildLowRankMesh(const std::string &id, bool showCoveringWitness) {
    MeshBundle mesh;
    std::vector<std::array<float, 4>> holes;
    float nnDot = 0.5f;
    if (id == "A2") {
        nnDot = 0.5f;
        for (int k = 0; k < 6; ++k) {
            const float a = static_cast<float>(2.0 * kPi * k / 6.0);
            mesh.vertices.push_back(vtx(std::cos(a), 0.0f, std::sin(a), 0.0f, kEmerald.r, kEmerald.g, kEmerald.b, 13.0f));
        }
        for (int k = 0; k < 6; ++k) {
            const float a = static_cast<float>(2.0 * kPi * (k + 0.5) / 6.0);
            holes.push_back({std::cos(a), 0.0f, std::sin(a), 0.0f});
        }
    } else if (id == "A3") {
        const float inv = 1.0f / std::sqrt(2.0f);
        for (int a = 0; a < 3; ++a)
            for (int b = a + 1; b < 3; ++b)
                for (float sa : {-inv, inv})
                    for (float sb : {-inv, inv}) {
                        float v[3] = {0, 0, 0};
                        v[a] = sa; v[b] = sb;
                        const Rgb c = mixRgb(kTeal, kCyan, 0.5f + 0.5f * v[1] / inv);
                        mesh.vertices.push_back(vtx(v[0], v[1], v[2], 0.0f, c.r, c.g, c.b, 12.0f));
                    }
        for (int a = 0; a < 3; ++a)
            for (float sgn : {-1.0f, 1.0f}) {
                std::array<float, 4> v{0, 0, 0, 0};
                v[static_cast<size_t>(a)] = sgn;
                holes.push_back(v);
            }
    } else {  // D4: 24-cell, coloured by triality class of the coordinate pairing {ab|cd}
        const float inv = 1.0f / std::sqrt(2.0f);
        const Rgb tri[3] = {kCyan, kEmerald, kGold};
        for (int a = 0; a < 4; ++a)
            for (int b = a + 1; b < 4; ++b)
                for (float sa : {-inv, inv})
                    for (float sb : {-inv, inv}) {
                        float v[4] = {0, 0, 0, 0};
                        v[a] = sa; v[b] = sb;
                        // {01|23} -> 0, {02|13} -> 1, {03|12} -> 2
                        const int triality = (a == 0) ? (b - 1) : (a == 1 ? (b == 2 ? 2 : 1) : 0);
                        const Rgb c = tri[triality];
                        mesh.vertices.push_back(vtx(v[0], v[1], v[2], v[3], c.r, c.g, c.b, 11.5f));
                    }
        for (int i = 0; i < 4; ++i)
            for (float sgn : {-1.0f, 1.0f}) {
                std::array<float, 4> v{0, 0, 0, 0};
                v[static_cast<size_t>(i)] = sgn;
                holes.push_back(v);
            }
    }
    const uint32_t nv = static_cast<uint32_t>(mesh.vertices.size());
    for (uint32_t i = 0; i < nv; ++i)
        for (uint32_t j = i + 1; j < nv; ++j)
            if (std::fabs(static_cast<float>(dot4(mesh.vertices[i], mesh.vertices[j])) - nnDot) < 1e-3f) addEdge(mesh, i, j);

    mesh.highlightOffset = nv;
    if (showCoveringWitness && !holes.empty()) {
        // Hole orbit as small amber beads; the canonical hole is the bold witness with geodesic rays.
        const uint32_t wi = static_cast<uint32_t>(mesh.vertices.size());
        const auto &h0 = holes[0];
        mesh.vertices.push_back(vtx(h0[0], h0[1], h0[2], h0[3], kCrimson.r, kCrimson.g, kCrimson.b, 15.0f, VC_WITNESS));
        double best = -2.0;
        for (uint32_t i = 0; i < nv; ++i) best = std::max(best, dot4(mesh.vertices[i], mesh.vertices[wi]));
        for (uint32_t i = 0; i < nv; ++i)
            if (std::fabs(dot4(mesh.vertices[i], mesh.vertices[wi]) - best) < 1e-4) addEdge(mesh, wi, i);
        for (size_t k = 1; k < holes.size(); ++k) {
            const auto &h = holes[k];
            mesh.vertices.push_back(vtx(h[0], h[1], h[2], h[3], kAmber.r, kAmber.g, kAmber.b, 6.5f));
        }
        addLabel(mesh, wi, "covering hole · θ_cov = " + fmtDeg(std::acos(std::clamp(best, -1.0, 1.0))), kCrimson);
        addLabel(mesh, 0, "packing θ_pack = " + fmtDeg(0.5 * std::acos(static_cast<double>(nnDot))), kEmerald);
    }
    mesh.highlightCount = static_cast<uint32_t>(mesh.vertices.size()) - mesh.highlightOffset;
    return mesh;
}

}  // namespace

MeshBundle buildPolytopeMesh(int atlasIndex, bool showCoveringWitness, bool showShallowSplit) {
    const auto &atlas = polytopeAtlas();
    const int idx = std::clamp(atlasIndex, 0, static_cast<int>(atlas.size()) - 1);
    const std::string &id = atlas[static_cast<size_t>(idx)].id;
    if (id == "V120") return buildV120OrV720Mesh(false, showCoveringWitness);
    if (id == "V720") return buildV120OrV720Mesh(true, showCoveringWitness);
    if (id == "A2" || id == "A3" || id == "D4") return buildLowRankMesh(id, showCoveringWitness);
    return buildCoxeterMesh(id, showCoveringWitness, showShallowSplit);
}

uint32_t appendWitnessOverlay(std::vector<Vertex4D> *vertices, std::vector<uint32_t> *edges) {
    if (!vertices || !edges) return 0;
    const uint32_t start = static_cast<uint32_t>(vertices->size());
    auto isUnit = [](const Vertex4D &v) { return std::fabs(norm4(v) - 1.0) < 0.03; };

    // Packing radius per vertex: half of its shortest incident plain (non-witness) unit edge, so compound
    // shells (V_120 u V_600) get the correct cap for each orbit.
    std::vector<double> nnAngle(vertices->size(), -1.0);
    for (size_t e = 0; e + 1 < edges->size(); e += 2) {
        const uint32_t ia = (*edges)[e], ib = (*edges)[e + 1];
        const auto &a = (*vertices)[ia];
        const auto &b = (*vertices)[ib];
        if (vertexClassOf(a.size) == VC_WITNESS || vertexClassOf(b.size) == VC_WITNESS) continue;
        if (!isUnit(a) || !isUnit(b)) continue;
        const double ang = std::acos(std::clamp(dot4(a, b) / (norm4(a) * norm4(b)), -1.0, 1.0));
        if (ang <= 1e-4) continue;
        if (nnAngle[ia] < 0.0 || ang < nnAngle[ia]) nnAngle[ia] = ang;
        if (nnAngle[ib] < 0.0 || ang < nnAngle[ib]) nnAngle[ib] = ang;
    }

    auto orthoFrame = [](const double c[4], const double seed[4], double out[3][4]) {
        // Gram-Schmidt (seed, e0..e3) against c -> three orthonormal tangent directions.
        std::vector<std::array<double, 4>> basis = {{c[0], c[1], c[2], c[3]}};
        std::vector<std::array<double, 4>> cands = {{seed[0], seed[1], seed[2], seed[3]},
                                                    {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        for (auto v : cands) {
            for (const auto &b : basis) {
                const double d = v[0] * b[0] + v[1] * b[1] + v[2] * b[2] + v[3] * b[3];
                for (int k = 0; k < 4; ++k) v[k] -= d * b[k];
            }
            const double nn = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
            if (nn < 1e-6) continue;
            for (int k = 0; k < 4; ++k) v[k] /= nn;
            basis.push_back(v);
            if (basis.size() == 4) break;
        }
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 4; ++k) out[i][k] = (i + 1 < static_cast<int>(basis.size())) ? basis[static_cast<size_t>(i + 1)][static_cast<size_t>(k)] : 0.0;
    };

    auto addRing = [&](const double c[4], double theta, const double u[4], const double v[4], const Rgb &col) {
        constexpr int segs = 72;
        const uint32_t base = static_cast<uint32_t>(vertices->size());
        for (int k = 0; k < segs; ++k) {
            const double phi = 2.0 * kPi * k / segs;
            double p[4];
            for (int i = 0; i < 4; ++i)
                p[i] = std::cos(theta) * c[i] + std::sin(theta) * (std::cos(phi) * u[i] + std::sin(phi) * v[i]);
            vertices->push_back(vtx(static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]),
                                    static_cast<float>(p[3]), col.r, col.g, col.b, 0.0f, VC_HALO));
            edges->push_back(base + static_cast<uint32_t>(k));
            edges->push_back(base + static_cast<uint32_t>((k + 1) % segs));
        }
    };

    const uint32_t original = start;
    for (uint32_t wi = 0; wi < original; ++wi) {
        const Vertex4D w = (*vertices)[wi];
        if (vertexClassOf(w.size) != VC_WITNESS || !isUnit(w)) continue;
        std::vector<uint32_t> nbrs;
        for (size_t e = 0; e + 1 < edges->size() && (*edges)[e] < original && (*edges)[e + 1] < original; e += 2) {
            const uint32_t a = (*edges)[e], b = (*edges)[e + 1];
            if (a == wi && isUnit((*vertices)[b])) nbrs.push_back(b);
            else if (b == wi && isUnit((*vertices)[a])) nbrs.push_back(a);
        }
        if (nbrs.empty()) continue;
        const double c[4] = {w.x / norm4(w), w.y / norm4(w), w.z / norm4(w), w.w / norm4(w)};
        double cover = kPi;
        for (uint32_t nb : nbrs)
            cover = std::min(cover, std::acos(std::clamp(dot4(w, (*vertices)[nb]) / norm4(w), -1.0, 1.0)));

        const auto &n0 = (*vertices)[nbrs[0]];
        const double seed[4] = {n0.x - c[0], n0.y - c[1], n0.z - c[2], n0.w - c[3]};
        double frame[3][4];
        orthoFrame(c, seed, frame);
        const Rgb wc{w.r, w.g, w.b};
        const Rgb ringCol = mixRgb(wc, kAmber, 0.55f);
        addRing(c, cover, frame[0], frame[1], ringCol);
        addRing(c, cover, frame[0], frame[2], ringCol);
        addRing(c, cover, frame[1], frame[2], mixRgb(ringCol, Rgb{1, 1, 1}, 0.15f));

        for (size_t k = 0; k < nbrs.size() && k < 16; ++k) {
            if (nnAngle[nbrs[k]] <= 0.0) continue;
            {
                const auto &nv = (*vertices)[nbrs[k]];
                const double nn = norm4(nv);
                const double p[4] = {nv.x / nn, nv.y / nn, nv.z / nn, nv.w / nn};
                const double toHole[4] = {c[0] - p[0], c[1] - p[1], c[2] - p[2], c[3] - p[3]};
                double f[3][4];
                orthoFrame(p, toHole, f);
                addRing(p, 0.5 * nnAngle[nbrs[k]], f[0], f[1], kEmerald);
            }
        }
    }
    return static_cast<uint32_t>(vertices->size()) - start;
}

// Scene 1: Steklov-Schur Galois descent. A horizontal discrete N-gon boundary (the GPU animates the
// Steklov eigenmode sin(k theta - omega t) on every VC_WAVE vertex), Schur-folded even couplings, the
// Riesz defect bars g_d(N) vs 2/(pi^2 d^2), and a 3D spectral staircase g_1(N') descending onto the
// golden asymptote plane 2/pi^2.
MeshBundle buildSteklovMorphMesh(int N) {
    const SteklovSummary s = computeSteklovExact(N);
    MeshBundle mesh;
    const float cx = kSteklovRingCenter[0], cy = kSteklovRingCenter[1], cz = kSteklovRingCenter[2];
    const float R = kSteklovRingRadius;

    const bool rationalRing = (s.N == 2 || s.N == 4 || s.N == 6 || s.N == 8 || s.N == 12);
    const bool obstruction = (s.N == 10 || s.galoisClass == "OBSTRUCTION");
    const Rgb ringCol = rationalRing ? kGold : (obstruction ? kCoral : kCyan);
    const float sizeScale = std::clamp(std::sqrt(24.0f / static_cast<float>(s.N)), 0.55f, 1.15f);

    // 1) Discrete N-gon boundary (wave-animated), bipartite even/odd tint.
    for (int k = 0; k < s.N; ++k) {
        const float a = static_cast<float>(2.0 * kPi * k / s.N);
        const bool even = (k % 2 == 0);
        const Rgb c = even ? ringCol : mixRgb(ringCol, Rgb{0.75f, 0.85f, 1.0f}, 0.45f);
        mesh.vertices.push_back(vtx(cx + R * std::cos(a), cy, cz + R * std::sin(a), 0.0f, c.r, c.g, c.b,
                                    (even ? 11.0f : 8.0f) * sizeScale, VC_WAVE));
    }
    for (int k = 0; k < s.N; ++k) addEdge(mesh, static_cast<uint32_t>(k), static_cast<uint32_t>((k + 1) % s.N));

    // 2) Continuous eigencurve through the same boundary (thin luminous ribbon, no orbs).
    const uint32_t curve0 = static_cast<uint32_t>(mesh.vertices.size());
    constexpr int kCurve = 160;
    const Rgb soft = mixRgb(ringCol, Rgb{1, 1, 1}, 0.35f);
    for (int k = 0; k < kCurve; ++k) {
        const float a = static_cast<float>(2.0 * kPi * k / kCurve);
        mesh.vertices.push_back(vtx(cx + 1.0f * R * std::cos(a), cy, cz + R * std::sin(a), 0.0f,
                                    soft.r * 0.55f, soft.g * 0.55f, soft.b * 0.55f, 0.0f, VC_WAVE));
        addEdge(mesh, curve0 + static_cast<uint32_t>(k), curve0 + static_cast<uint32_t>((k + 1) % kCurve));
    }

    // 3) Displacement stems (floor anchor -> animated boundary vertex) + floor guide rings.
    for (int k = 0; k < s.N; ++k) {
        const float a = static_cast<float>(2.0 * kPi * k / s.N);
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(cx + R * std::cos(a), cy, cz + R * std::sin(a), 0.0f,
                                    ringCol.r * 0.6f, ringCol.g * 0.6f, ringCol.b * 0.6f, 0.0f, VC_HALO));
        addEdge(mesh, base, static_cast<uint32_t>(k));
    }
    for (float rr : {0.45f, 1.16f}) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        constexpr int segs = 96;
        for (int k = 0; k < segs; ++k) {
            const float a = static_cast<float>(2.0 * kPi * k / segs);
            mesh.vertices.push_back(vtx(cx + rr * R * std::cos(a), cy, cz + rr * R * std::sin(a), 0.0f,
                                        0.35f, 0.55f, 0.85f, 0.0f, VC_HALO));
            addEdge(mesh, base + static_cast<uint32_t>(k), base + static_cast<uint32_t>((k + 1) % segs));
        }
    }

    // 4) Schur-folded even-to-even couplings (S_N on the M-sublattice): translucent chords.
    for (int i = 0; i < s.M; ++i)
        for (int j = i + 1; j < s.M; ++j) {
            const int dist = std::min(j - i, s.M - (j - i));
            if (s.M <= 6 || dist <= 2) {
                const uint32_t a = static_cast<uint32_t>(mesh.vertices.size());
                const Rgb ch = s.isStrictDescent ? kGold : mixRgb(ringCol, kPeriwinkle, 0.5f);
                const float ai = static_cast<float>(2.0 * kPi * (2 * i) / s.N);
                const float aj = static_cast<float>(2.0 * kPi * (2 * j) / s.N);
                mesh.vertices.push_back(vtx(cx + R * std::cos(ai), cy, cz + R * std::sin(ai), 0.0f, ch.r, ch.g, ch.b, 0.0f, VC_HALO));
                mesh.vertices.push_back(vtx(cx + R * std::cos(aj), cy, cz + R * std::sin(aj), 0.0f, ch.r, ch.g, ch.b, 0.0f, VC_HALO));
                addEdge(mesh, a, a + 1);
            }
        }

    // 5) Riesz defect bars inside the ring: g_d(N) (ring colour) above the continuum 2/(pi^2 d^2) (emerald).
    const uint32_t ribbonStart = static_cast<uint32_t>(mesh.vertices.size());
    auto hBar = [](double x) { return static_cast<float>(std::min(0.95, 1.6 * x)); };
    int odd = 0;
    for (int d = 1; d < s.N; d += 2) {
        const int dEff = std::min(d, s.N - d);
        const double sv = std::sin(kPi * d / static_cast<double>(s.N));
        const double gd = 2.0 / (static_cast<double>(s.N) * s.N * sv * sv);
        const double riesz = 2.0 / (kPi * kPi * static_cast<double>(dEff) * dEff);
        const float a = static_cast<float>(2.0 * kPi * d / s.N);
        const float px = cx + 0.52f * R * std::cos(a), pz = cz + 0.52f * R * std::sin(a);
        const uint32_t g = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(px, cy + hBar(gd), pz, 0.0f, ringCol.r, ringCol.g, ringCol.b, 7.5f * sizeScale));
        mesh.vertices.push_back(vtx(px, cy + hBar(riesz), pz, 0.0f, kEmerald.r, kEmerald.g, kEmerald.b, 5.0f * sizeScale));
        addEdge(mesh, g, g + 1);
        if (odd > 0) { addEdge(mesh, g - 2, g); addEdge(mesh, g - 1, g + 1); }
        ++odd;
    }
    if (odd > 2) {
        addEdge(mesh, ribbonStart, static_cast<uint32_t>(mesh.vertices.size() - 2));
        addEdge(mesh, ribbonStart + 1, static_cast<uint32_t>(mesh.vertices.size() - 1));
    }
    mesh.highlightOffset = ribbonStart;
    mesh.highlightCount = static_cast<uint32_t>(mesh.vertices.size()) - ribbonStart;

    // 6) Spectral staircase g_1(N') = 2 / (N'^2 sin^2(pi/N')), N' = 2..64, descending (sqrt-compressed)
    //    onto the asymptote plane y = yL; an energy pulse flows down the treads (VC_FLOW).
    const double L = 2.0 / (kPi * kPi);
    const double g2 = 0.5;
    const float yL = -0.48f, H = 1.30f;
    const float x0 = 0.38f, x1 = 1.58f, zs = -0.05f;
    auto stairX = [&](int n) { return x0 + (x1 - x0) * static_cast<float>(n - 2) / 62.0f; };
    auto stairY = [&](double g) { return yL + H * static_cast<float>(std::sqrt(std::max(0.0, (g - L) / (g2 - L)))); };
    uint32_t prevTop = UINT32_MAX;
    uint32_t curTop = UINT32_MAX;
    double curG = 0.0;
    for (int n = 2; n <= 64; n += 2) {
        const double sv = std::sin(kPi / n);
        const double g1 = 2.0 / (static_cast<double>(n) * n * sv * sv);
        const bool cur = (n == s.N);
        const bool rat = (n == 2 || n == 4 || n == 6 || n == 8 || n == 12);
        const Rgb c = rat ? kGold : (n == 10 ? kCoral : mixRgb(kCyan, kPeriwinkle, static_cast<float>(n) / 64.0f));
        const float x = stairX(n), y = stairY(g1);
        const uint32_t top = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(x, y, zs, 0.0f, c.r, c.g, c.b, cur ? 17.0f : (rat || n == 10 ? 8.5f : 4.5f), VC_FLOW));
        if (prevTop != UINT32_MAX) {
            const uint32_t corner = static_cast<uint32_t>(mesh.vertices.size());
            const auto &pv = mesh.vertices[prevTop];
            mesh.vertices.push_back(vtx(x, pv.y, zs, 0.0f, c.r * 0.8f, c.g * 0.8f, c.b * 0.8f, 0.0f, VC_FLOW));
            addEdge(mesh, prevTop, corner);
            addEdge(mesh, corner, top);
        }
        // drop line onto the asymptote plane
        const uint32_t foot = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(x, yL, zs, 0.0f, c.r * 0.5f, c.g * 0.5f, c.b * 0.5f, 0.0f, VC_HALO));
        addEdge(mesh, top, foot);
        if (cur) { curTop = top; curG = g1; }
        prevTop = top;
    }

    // 7) Golden asymptote plane at y = yL (2 / pi^2): glowing lattice of lines.
    const float px0 = x0 - 0.12f, px1 = x1 + 0.14f, pz0 = zs - 0.55f, pz1 = zs + 0.45f;
    uint32_t planeLabel = UINT32_MAX;
    for (int i = 0; i <= 6; ++i) {
        const float z = pz0 + (pz1 - pz0) * static_cast<float>(i) / 6.0f;
        const uint32_t a = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(px0, yL, z, 0.0f, kGold.r, kGold.g, kGold.b, 0.0f, VC_ASYMPTOTE));
        mesh.vertices.push_back(vtx(px1, yL, z, 0.0f, kGold.r, kGold.g, kGold.b, i == 6 ? 6.0f : 0.0f, VC_ASYMPTOTE));
        addEdge(mesh, a, a + 1);
        if (i == 6) planeLabel = a + 1;
    }
    for (int i = 0; i <= 10; ++i) {
        const float x = px0 + (px1 - px0) * static_cast<float>(i) / 10.0f;
        const uint32_t a = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(x, yL, pz0, 0.0f, kGold.r, kGold.g, kGold.b, 0.0f, VC_ASYMPTOTE));
        mesh.vertices.push_back(vtx(x, yL, pz1, 0.0f, kGold.r, kGold.g, kGold.b, 0.0f, VC_ASYMPTOTE));
        addEdge(mesh, a, a + 1);
    }

    if (curTop != UINT32_MAX)
        addLabel(mesh, curTop, "N = " + std::to_string(s.N) + " · g₁ = " + fmtFixed(curG, 6), ringCol);
    if (planeLabel != UINT32_MAX)
        addLabel(mesh, planeLabel, "2/π² = " + fmtFixed(L, 6) + "  asymptote", kGold);
    addLabel(mesh, static_cast<uint32_t>(s.N / 4), s.fieldName + " · " +
             (obstruction ? std::string("Galois obstruction") : (s.isStrictDescent ? std::string("strict descent") :
             (rationalRing ? std::string("pure ℚ ring") : std::string("non-Niven ring")))), ringCol);
    return mesh;
}

// Scene 2: Kahler-Schur PT-Krein dome over the curved F_4 Bregman / Dikin barrier cone, with the
// rotating Krein exceptional-point ring r = 1/gamma and a Plucker quadric saddle (Gr(2,4) chart).
MeshBundle buildKahlerBregmanMesh(float gamma) {
    MeshBundle mesh;
    const int nu = 28, nv = 28;
    const float g = std::clamp(gamma, 0.05f, 1.45f);
    const float lift = 0.05f;

    for (int iu = 0; iu < nu; ++iu) {
        const float u = -1.0f + 2.0f * static_cast<float>(iu) / static_cast<float>(nu - 1);
        for (int iv = 0; iv < nv; ++iv) {
            const float v = -1.0f + 2.0f * static_cast<float>(iv) / static_cast<float>(nv - 1);
            const float disc = 1.0f - g * g * (u * u + v * v);  // PT-Krein discriminant
            float y;
            Rgb c;
            if (disc >= 0.0f) {
                y = 0.62f * std::sqrt(disc) - 0.10f * (u * u - v * v) + lift;
                c = mixRgb(kCyan, kGold, std::clamp(1.0f - disc, 0.0f, 1.0f) * 0.85f);
            } else {
                y = -0.40f * std::sqrt(-disc) - 0.10f * (u * u - v * v) + lift;
                c = mixRgb(kCrimson, kRose, std::clamp(-disc, 0.0f, 1.0f));
            }
            const float w = 0.25f * std::sin(static_cast<float>(kPi) * u * v);
            const bool node = (iu % 3 == 0 && iv % 3 == 0);
            mesh.vertices.push_back(vtx(u * 0.95f, y, v * 0.95f, w, c.r, c.g, c.b, node ? 2.6f : 0.0f, VC_CONTOUR));
        }
    }
    for (int iu = 0; iu < nu; ++iu)
        for (int iv = 0; iv < nv; ++iv) {
            const uint32_t idx = static_cast<uint32_t>(iu * nv + iv);
            if (iu + 1 < nu) addEdge(mesh, idx, static_cast<uint32_t>((iu + 1) * nv + iv));
            if (iv + 1 < nv) addEdge(mesh, idx, static_cast<uint32_t>(iu * nv + iv + 1));
        }
    const uint32_t domeApex = static_cast<uint32_t>((nu / 2) * nv + nv / 2);

    // Krein exceptional-point ring r = 1/gamma (rotating PT-Krein stability ring with beads + ticks).
    mesh.highlightOffset = static_cast<uint32_t>(mesh.vertices.size());
    const float epRad = std::min(0.95f, 0.95f / g);
    const uint32_t ringBase = mesh.highlightOffset;
    constexpr int segs = 64;
    for (int k = 0; k < segs; ++k) {
        const float a = static_cast<float>(2.0 * kPi * k / segs);
        const float ux = epRad * std::cos(a), vz = epRad * std::sin(a);
        const float y = -0.10f * (ux * ux - vz * vz) + lift;
        mesh.vertices.push_back(vtx(ux, y, vz, 0.0f, kGold.r, kGold.g, kGold.b, (k % 8 == 0) ? 9.0f : 3.0f, VC_ROTOR));
        addEdge(mesh, ringBase + static_cast<uint32_t>(k), ringBase + static_cast<uint32_t>((k + 1) % segs));
    }
    for (int k = 0; k < segs; k += 4) {
        const float a = static_cast<float>(2.0 * kPi * k / segs);
        const float ux = 1.09f * epRad * std::cos(a), vz = 1.09f * epRad * std::sin(a);
        const uint32_t t = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(ux, -0.10f * (ux * ux - vz * vz) / 1.19f + lift, vz, 0.0f,
                                    kAmber.r, kAmber.g, kAmber.b, 0.0f, VC_ROTOR));
        addEdge(mesh, ringBase + static_cast<uint32_t>(k), t);
    }
    mesh.highlightCount = static_cast<uint32_t>(mesh.vertices.size()) - mesh.highlightOffset;

    // Curved F_4 Bregman / Dikin barrier cone beneath the dome (translucent, animated contour bands).
    uint32_t coneRim = 0;
    {
        constexpr int rings = 8, spokes = 32;
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(0.0f, -1.30f, 0.0f, 0.0f, kPeriwinkle.r, kPeriwinkle.g, kPeriwinkle.b, 8.0f, VC_CONTOUR));
        for (int r = 1; r <= rings; ++r) {
            const float t = static_cast<float>(r) / rings;
            const float rad = std::min(1.2f, 0.95f * t * std::sqrt(g));  // Dikin scale ~ sqrt(gamma)
            const float y = -1.30f + 0.85f * t * t;                       // log-barrier generator
            const Rgb c = mixRgb(kPeriwinkle, kViolet, t);
            for (int k = 0; k < spokes; ++k) {
                const float a = static_cast<float>(2.0 * kPi * k / spokes);
                mesh.vertices.push_back(vtx(rad * std::cos(a), y, rad * std::sin(a), 0.0f, c.r * 0.8f, c.g * 0.8f, c.b * 0.8f,
                                            0.0f, VC_CONTOUR));
                const uint32_t idx = base + 1 + static_cast<uint32_t>((r - 1) * spokes + k);
                addEdge(mesh, idx, base + 1 + static_cast<uint32_t>((r - 1) * spokes + (k + 1) % spokes));
                if (k % 2 == 0) addEdge(mesh, idx, r == 1 ? base : idx - static_cast<uint32_t>(spokes));
            }
        }
        coneRim = base + 1 + static_cast<uint32_t>((rings - 1) * spokes + spokes / 4);
    }

    // Plucker quadric saddle y = x z (Gr(2,4) affine chart) lifted into w for a 4D twist.
    uint32_t saddleCenter = 0;
    {
        constexpr int n = 13;
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const float x = -0.55f + 1.10f * static_cast<float>(i) / (n - 1);
                const float z = -0.55f + 1.10f * static_cast<float>(j) / (n - 1);
                const bool corner = (i == 0 || i == n - 1) && (j == 0 || j == n - 1);
                mesh.vertices.push_back(vtx(x + 1.72f, 1.25f * x * z - 0.05f, z, 0.35f * x * z,
                                            kEmerald.r, kEmerald.g, kEmerald.b, corner ? 4.0f : 0.0f));
                const uint32_t idx = base + static_cast<uint32_t>(i * n + j);
                if (i + 1 < n) addEdge(mesh, idx, idx + n);
                if (j + 1 < n) addEdge(mesh, idx, idx + 1);
            }
        saddleCenter = base + static_cast<uint32_t>((n / 2) * n + n / 2);
    }

    addLabel(mesh, domeApex, "PT-unbroken Kähler dome", kCyan);
    addLabel(mesh, ringBase, "Krein EP ring r = 1/γ = " + fmtFixed(1.0 / g, 3), kGold);
    addLabel(mesh, coneRim, "F₄ Bregman / Dikin cone", kPeriwinkle);
    addLabel(mesh, saddleCenter, "Plücker quadric Gr(2,4)", kEmerald);
    return mesh;
}

// Scene 3: Discovery live swarm constellation (Y-up orbital ring on a Clifford-torus wobble).
MeshBundle buildDiscoveryGraphMesh(const std::vector<DiscoveryNode> &nodes,
                                const std::vector<std::pair<int, int>> &bridges,
                                const std::vector<std::string> &bridgeNames,
                                const std::string &hubLabel) {
    MeshBundle mesh;
    const int n = static_cast<int>(nodes.size());
    if (n == 0) return mesh;

    int maxThm = 1;
    for (const auto &nd : nodes) maxThm = std::max(maxThm, nd.theorems);
    auto orbitPos = [](float a) -> std::array<float, 4> {
        return {1.08f * std::cos(a), 0.20f * std::sin(2.0f * a), 1.08f * std::sin(a), 0.28f * std::cos(2.0f * a)};
    };

    std::vector<std::array<float, 4>> pos(static_cast<size_t>(n));
    std::vector<Rgb> cols(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float a = static_cast<float>(2.0 * kPi * i / n - kPi / 2.0);
        pos[static_cast<size_t>(i)] = orbitPos(a);
        const auto &nd = nodes[static_cast<size_t>(i)];
        Rgb c = kViolet;                       // exploring / R1
        VertexClass vc = VC_NORMAL;
        if (nd.status == 0) c = kEmerald;      // unanimous PASS / certified
        else if (nd.status == 1) { c = kCyan; vc = VC_PULSE; }  // active audit round
        cols[static_cast<size_t>(i)] = c;
        const float frac = std::sqrt(static_cast<float>(std::max(0, nd.theorems)) / static_cast<float>(maxThm));
        const auto &p = pos[static_cast<size_t>(i)];
        mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], c.r, c.g, c.b, 11.0f + 17.0f * frac, vc));
        if (!nd.label.empty()) addLabel(mesh, static_cast<uint32_t>(i), nd.label, c);
    }
    const uint32_t hub = static_cast<uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back(vtx(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.92f, 0.70f, 17.0f, VC_HUB));
    if (!hubLabel.empty()) addLabel(mesh, hub, hubLabel, kGold);

    // Constellation orbit path through every node.
    {
        constexpr int segs = 160;
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int k = 0; k < segs; ++k) {
            const auto p = orbitPos(static_cast<float>(2.0 * kPi * k / segs));
            mesh.vertices.push_back(vtx(p[0], p[1], p[2], p[3], 0.30f, 0.50f, 0.85f, 0.0f, VC_HALO));
            addEdge(mesh, base + static_cast<uint32_t>(k), base + static_cast<uint32_t>((k + 1) % segs));
        }
    }

    for (int i = 0; i < n; ++i) {
        const auto &p = pos[static_cast<size_t>(i)];
        const auto &nd = nodes[static_cast<size_t>(i)];
        const Rgb &c = cols[static_cast<size_t>(i)];
        // Spoke to the hub.
        const uint32_t sp = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(vtx(0.0f, 0.0f, 0.0f, 0.0f, c.r * 0.5f, c.g * 0.5f, c.b * 0.5f, 0.0f, VC_HALO));
        addEdge(mesh, sp, static_cast<uint32_t>(i));
        // Theorem halo: tilted orbit ring (radius ~ sqrt(theorems)) + twinkling theorem dust.
        const float frac = std::sqrt(static_cast<float>(std::max(0, nd.theorems)) / static_cast<float>(maxThm));
        const float rad = 0.08f + 0.12f * frac;
        const float tilt = 0.6f + 0.35f * static_cast<float>(i % 3);
        constexpr int segs = 40;
        const uint32_t r0 = static_cast<uint32_t>(mesh.vertices.size());
        for (int k = 0; k < segs; ++k) {
            const float a = static_cast<float>(2.0 * kPi * k / segs);
            mesh.vertices.push_back(vtx(p[0] + rad * std::cos(a), p[1] + rad * std::sin(a) * std::sin(tilt),
                                        p[2] + rad * std::sin(a) * std::cos(tilt), p[3], c.r * 0.8f, c.g * 0.8f, c.b * 0.8f,
                                        0.0f, VC_HALO));
            addEdge(mesh, r0 + static_cast<uint32_t>(k), r0 + static_cast<uint32_t>((k + 1) % segs));
        }
        const int dust = std::clamp(nd.theorems / 9, 6, 42);
        for (int k = 0; k < dust; ++k) {
            const float ga = static_cast<float>(k) * 2.39996323f;  // golden angle
            const float yy = 1.0f - 2.0f * (static_cast<float>(k) + 0.5f) / static_cast<float>(dust);
            const float rr = std::sqrt(std::max(0.0f, 1.0f - yy * yy));
            const float sh = rad * (1.25f + 0.35f * std::sin(static_cast<float>(k) * 1.7f));
            mesh.vertices.push_back(vtx(p[0] + sh * rr * std::cos(ga), p[1] + sh * yy, p[2] + sh * rr * std::sin(ga), p[3],
                                        c.r, c.g, c.b, 2.4f, VC_DUST));
        }
    }

    // Golden exact-operator bridge arcs (quadratic Bezier lifted above the ring), flowing energy.
    for (size_t bi = 0; bi < bridges.size(); ++bi) {
        const auto &br = bridges[bi];
        if (br.first < 0 || br.second < 0 || br.first >= n || br.second >= n) continue;
        const auto &p0 = pos[static_cast<size_t>(br.first)];
        const auto &p1 = pos[static_cast<size_t>(br.second)];
        const std::array<float, 4> mid = {0.5f * (p0[0] + p1[0]) * 0.30f, 0.5f * (p0[1] + p1[1]) + 0.85f,
                                          0.5f * (p0[2] + p1[2]) * 0.30f, 0.5f * (p0[3] + p1[3])};
        constexpr int segs = 28;
        uint32_t prev = static_cast<uint32_t>(br.first);
        uint32_t midIdx = UINT32_MAX;
        for (int k = 1; k < segs; ++k) {
            const float t = static_cast<float>(k) / segs;
            const float u = 1.0f - t;
            float q[4];
            for (int c = 0; c < 4; ++c) q[c] = u * u * p0[static_cast<size_t>(c)] + 2 * u * t * mid[static_cast<size_t>(c)] + t * t * p1[static_cast<size_t>(c)];
            const uint32_t cur = static_cast<uint32_t>(mesh.vertices.size());
            mesh.vertices.push_back(vtx(q[0], q[1], q[2], q[3], kGold.r, kGold.g, kGold.b, (k % 7 == 0) ? 4.5f : 0.0f, VC_FLOW));
            addEdge(mesh, prev, cur);
            prev = cur;
            if (k == segs / 2) midIdx = cur;
        }
        addEdge(mesh, prev, static_cast<uint32_t>(br.second));
        if (bi < bridgeNames.size() && !bridgeNames[bi].empty() && midIdx != UINT32_MAX)
            addLabel(mesh, midIdx, bridgeNames[bi], kGold);
    }
    mesh.highlightOffset = 0;
    mesh.highlightCount = static_cast<uint32_t>(n);
    return mesh;
}

}  // namespace cockpit

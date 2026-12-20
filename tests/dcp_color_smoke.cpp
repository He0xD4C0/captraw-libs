// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Self-contained smoke test for the pure C++17 DCP colour-matrix slice
// (captraw/dcp_color.hpp). CaptRAW-written test code; no ART test sources were
// copied. Expected values are hand-computed, locked from an independent Python
// calculation of the formulas in ART's dcp.cc/iccmatrices.h, or come from the
// separately written reference implementation in namespace ref below. These
// checks prove the slice matches its documented formulas; they are NOT an ART
// rendering/pixel oracle (no ICCStore, working-space ICC or Imagefloat is
// involved).
#include "captraw/dcp_color.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>

namespace {

using namespace captraw::dcp;

using Matrix = ColorMatrix3;
using Triple = ColorTriple;
using XY = std::array<double, 2>;

int g_checks = 0;
int g_failures = 0;

const double kNaN = std::numeric_limits<double>::quiet_NaN();
const double kInf = std::numeric_limits<double>::infinity();

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
        }                                                                       \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                 \
    do {                                                                        \
        ++g_checks;                                                             \
        const double a_ = static_cast<double>(actual);                          \
        const double e_ = static_cast<double>(expected);                        \
        const double t_ = static_cast<double>(tolerance);                       \
        if (!(std::fabs(a_ - e_) <= t_)) {                                      \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: %s = %.17g, expected %.17g (tol %.3g)\n", \
                         __FILE__, __LINE__, #actual, a_, e_, t_);              \
        }                                                                       \
    } while (false)

// Relative comparison: |a - e| <= rel * max(1, |e|).
#define CHECK_REL(actual, expected, relative)                                   \
    do {                                                                        \
        ++g_checks;                                                             \
        const double a_ = static_cast<double>(actual);                          \
        const double e_ = static_cast<double>(expected);                        \
        const double r_ = static_cast<double>(relative);                        \
        if (!(std::fabs(a_ - e_) <= r_ * std::max(1.0, std::fabs(e_)))) {       \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: %s = %.17g, expected %.17g (rel %.3g)\n", \
                         __FILE__, __LINE__, #actual, a_, e_, r_);              \
        }                                                                       \
    } while (false)

DcpMatrix3 asDcpMatrix(const Matrix& m)
{
    DcpMatrix3 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out(static_cast<std::size_t>(r), static_cast<std::size_t>(c)) =
                m[r][c];
        }
    }
    return out;
}

Matrix asMatrix(const float m[3][3])
{
    Matrix out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r][c] = static_cast<double>(m[r][c]);
        }
    }
    return out;
}

Matrix asMatrix(const double m[3][3])
{
    Matrix out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r][c] = m[r][c];
        }
    }
    return out;
}

const Matrix kIdentity = {{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};

// Realistic synthetic camera matrices (XYZ D50 -> camera RGB, DCP convention).
const Matrix kC1 = {{{0.6722, -0.0635, -0.0963},
                     {-0.4287, 1.2465, 0.2028},
                     {-0.0908, 0.2162, 0.5668}}};
const Matrix kC2 = {{{0.7290, -0.0990, -0.1170},
                     {-0.4260, 1.2050, 0.1700},
                     {-0.0770, 0.1900, 0.5400}}};
// Synthetic forward matrices (camera RGB -> XYZ D50, DCP convention).
const Matrix kF1 = {{{0.70, 0.20, 0.10}, {0.10, 0.80, 0.10}, {0.02, 0.10, 0.88}}};
const Matrix kF2 = {{{0.66, 0.22, 0.12}, {0.12, 0.78, 0.10}, {0.03, 0.12, 0.85}}};

// Realistic camera-WB matrix used as the makeXyzCam cam_wb_matrix argument:
// xyz_sRGB * rgb_cam for a synthetic dcraw-style camera matrix.
const Matrix kCamWb = {{{0.40472223386168482, 0.48932427093386655,
                         0.16217786818742755},
                        {0.15384748224169015, 0.82397481668740513,
                         0.17568047828972339},
                        {0.039930416271090508, 0.0024753894656896732,
                         0.66078366469591854}}};

const Triple kWbMultipliers = {1.2, 1.0, 0.8};
const Triple kPreMul = {0.5, 1.0, 2.0};

// Hand/locked values ---------------------------------------------------------

// Locked from an independent Python evaluation of ART's formulas (float
// xyz_sRGB promoted to double).
const Triple kNeutralLocked = {1.0, 0.37022900763358801, 0.21374045801526728};
const Triple kNeutralOnesLocked = {0.81048387096774144, 0.65725806451612911,
                                   1.0};
const XY kSingleWhiteXyLocked = {0.58806188270743176, 0.29103978237539535};
const XY kDual4000WhiteXyLocked = {0.5813390639087832, 0.29605477704002264};
const XY kDual6500WhiteXyLocked = {0.57479026945049028, 0.30076789464516568};
const XY kRev4000WhiteXyLocked = {0.58165717657630644, 0.29582154010176503};

const Matrix kSingleResultLocked = {
    {{1.1874318078215154, -0.45678001701392656, 0.23356821148599791},
     {-0.3943105076791526, 1.6850977784151027, -0.29078728191182113},
     {0.096098176244911113, -0.20199869800606987, 0.93111053611932182}}};
const Matrix kDual4000ResultLocked = {
    {{1.1178727210261337, -0.37268749596985196, 0.21903477723730486},
     {-0.19998336399362254, 1.4177430910549562, -0.21775973823720432},
     {0.084229742473883193, -0.21654998269517606, 0.95753025457945595}}};
const Matrix kDual6500ResultLocked = {
    {{1.0679119770526371, -0.31400470536313285, 0.21031273060408257},
     {-0.073005436120922293, 1.2398012760656263, -0.16679585112057468},
     {0.069419045686967953, -0.22290517756862707, 0.97869614623982182}}};
const Matrix kRev4000ResultLocked = {
    {{1.1206658138122561, -0.37601473849744826, 0.21956892697877883},
     {-0.20743178093801209, 1.4280816271620789, -0.22064985739993742},
     {0.084889980785594052, -0.21607484874196381, 0.95639488231453273}}};
const Matrix kFwd4000ResultLocked = {
    {{0.66005366839271451, 0.21654148650918073, 0.087624847391691407},
     {0.10708158242899646, 0.81343267965274724, 0.079485726742385493},
     {0.024400230106141313, 0.11354406989298786, 0.68726571435903361}}};
const Matrix kFwd2850ResultLocked = {
    {{0.67854542267055085, 0.20579678293986187, 0.079877796683173907},
     {0.096935060381507274, 0.8231871317594478, 0.079877796683173907},
     {0.01938701207630145, 0.10289839146993099, 0.70292461081193036}}};
const Matrix kFwd6500ResultLocked = {
    {{0.64251387173073649, 0.22679327162383764, 0.094912858939012593},
     {0.11682070395104302, 0.80408523575724244, 0.079094049115843862},
     {0.029205175987760752, 0.12370542088572958, 0.6722994174846727}}};

// ---------------------------------------------------------------------------
// Independent reference implementation used only by this test. It follows
// ART's dcp.cc/iccmatrices.h formulas with its own arithmetic order and its
// own float copy of xyz_sRGB so that header-constant or operation-order
// mistakes in the module are not silently shared.
// ---------------------------------------------------------------------------
namespace ref {

constexpr float kXyzSrgb[3][3] = {
    {0.4360747f, 0.3850649f, 0.1430804f},
    {0.2225045f, 0.7168786f, 0.0606169f},
    {0.0139322f, 0.0971045f, 0.7141733f}};

Matrix multiply(const Matrix& a, const Matrix& b)
{
    Matrix r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                r[i][j] += a[i][k] * b[k][j];
            }
        }
    }
    return r;
}

Triple multiply(const Matrix& a, const Triple& v)
{
    Triple r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i] += a[i][j] * v[j];
        }
    }
    return r;
}

Matrix mix(const Matrix& a, double wa, const Matrix& b, double wb)
{
    Matrix r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i][j] = a[i][j] * wa + b[i][j] * wb;
        }
    }
    return r;
}

double determinant(const Matrix& a)
{
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
           a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}

// Adjugate/cofactor inverse (different arithmetic order from ART).
Matrix inverse(const Matrix& a)
{
    const double d = determinant(a);
    Matrix r{};
    r[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / d;
    r[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / d;
    r[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / d;
    r[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / d;
    r[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / d;
    r[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / d;
    r[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / d;
    r[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / d;
    r[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / d;
    return r;
}

Matrix xyzSrgbMatrix()
{
    Matrix m{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m[i][j] = static_cast<double>(kXyzSrgb[i][j]);
        }
    }
    return m;
}

XY xyzToXy(const Triple& xyz)
{
    const double total = xyz[0] + xyz[1] + xyz[2];
    if (total > 0.0) {
        return {xyz[0] / total, xyz[1] / total};
    }
    return {0.3457, 0.3585};
}

Triple xyToXyz(XY xy)
{
    xy[0] = std::max(0.000001, std::min(xy[0], 0.999999));
    xy[1] = std::max(0.000001, std::min(xy[1], 0.999999));
    const double sum = xy[0] + xy[1];
    if (sum > 0.999999) {
        const double scale = 0.999999 / sum;
        xy[0] *= scale;
        xy[1] *= scale;
    }
    return {xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]};
}

double xyToTemperature(const XY& xy)
{
    // r, u, v, t table from ART dcp.cc xyCoordToTemperature.
    static const double table[31][4] = {
        {0, 0.18006, 0.26352, -0.24341},   {10, 0.18066, 0.26589, -0.25479},
        {20, 0.18133, 0.26846, -0.26876},  {30, 0.18208, 0.27119, -0.28539},
        {40, 0.18293, 0.27407, -0.30470},  {50, 0.18388, 0.27709, -0.32675},
        {60, 0.18494, 0.28021, -0.35156},  {70, 0.18611, 0.28342, -0.37915},
        {80, 0.18740, 0.28668, -0.40955},  {90, 0.18880, 0.28997, -0.44278},
        {100, 0.19032, 0.29326, -0.47888}, {125, 0.19462, 0.30141, -0.58204},
        {150, 0.19962, 0.30921, -0.70471}, {175, 0.20525, 0.31647, -0.84901},
        {200, 0.21142, 0.32312, -1.0182},  {225, 0.21807, 0.32909, -1.2168},
        {250, 0.22511, 0.33439, -1.4512},  {275, 0.23247, 0.33904, -1.7298},
        {300, 0.24010, 0.34308, -2.0637},  {325, 0.24702, 0.34655, -2.4681},
        {350, 0.25591, 0.34951, -2.9641},  {375, 0.26400, 0.35200, -3.5814},
        {400, 0.27218, 0.35407, -4.3633},  {425, 0.28039, 0.35577, -5.3762},
        {450, 0.28863, 0.35714, -6.7262},  {475, 0.29685, 0.35823, -8.5955},
        {500, 0.30505, 0.35907, -11.324},  {525, 0.31320, 0.35968, -15.628},
        {550, 0.32129, 0.36011, -23.325},  {575, 0.32931, 0.36038, -40.770},
        {600, 0.33724, 0.36051, -116.45}};
    const double denom = 1.5 - xy[0] + 6.0 * xy[1];
    const double u = 2.0 * xy[0] / denom;
    const double v = 3.0 * xy[1] / denom;
    double res = 0.0;
    double last_dt = 0.0;
    for (int index = 1; index <= 30; ++index) {
        double du = 1.0;
        double dv = table[index][3];
        const double len = std::sqrt(1.0 + dv * dv);
        du /= len;
        dv /= len;
        const double uu = u - table[index][1];
        const double vv = v - table[index][2];
        double dt = -uu * dv + vv * du;
        if (dt <= 0.0 || index == 30) {
            if (dt > 0.0) {
                dt = 0.0;
            }
            dt = -dt;
            const double f = index == 1 ? 0.0 : dt / (last_dt + dt);
            res = 1.0e6 / (table[index - 1][0] * f +
                           table[index][0] * (1.0 - f));
            break;
        }
        last_dt = dt;
    }
    return res;
}

Matrix mapWhite(const Triple& white1, const Triple& white2)
{
    const double mb_raw[3][3] = {{0.8951, 0.2664, -0.1614},
                                 {-0.7502, 1.7135, 0.0367},
                                 {0.0389, -0.0685, 1.0296}};
    const Matrix mb = asMatrix(mb_raw);
    Triple w1 = multiply(mb, white1);
    Triple w2 = multiply(mb, white2);
    for (int i = 0; i < 3; ++i) {
        w1[i] = std::max(w1[i], 0.0);
        w2[i] = std::max(w2[i], 0.0);
    }
    Matrix a{};
    for (int i = 0; i < 3; ++i) {
        a[i][i] = std::max(
            0.1, std::min(w1[i] > 0.0 ? w2[i] / w1[i] : 10.0, 10.0));
    }
    return multiply(multiply(inverse(mb), a), mb);
}

Triple neutral(const Triple& wb, const Triple& pre_mul,
               const Matrix& cam_wb_matrix)
{
    const Matrix cam_rgb = multiply(inverse(cam_wb_matrix), xyzSrgbMatrix());
    const Triple camwb = multiply(cam_rgb, wb);
    Triple n = {camwb[0] / pre_mul[0], camwb[1] / pre_mul[1],
                camwb[2] / pre_mul[2]};
    const double mx = std::max({n[0], n[1], n[2]});
    for (double& value : n) {
        value /= mx;
    }
    return n;
}

bool secondActive(const DcpMetadata& md)
{
    return md.calibration_illuminant_2.has_value() &&
           *md.calibration_illuminant_2 != 0xFFFFu;
}

Matrix find(const DcpMetadata& md, const XY& white_xy, int preferred,
            double wbtemp)
{
    (void)white_xy; // only the automatic wrapper resolves the xy temperature
    bool has1 = true;
    bool has2 = secondActive(md);
    if (preferred == 1) {
        if (has1) {
            has2 = false;
        }
    } else if (preferred == 2) {
        if (has2) {
            has1 = false;
        }
    }
    const Matrix c1 = [&] {
        Matrix m{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r][c] = md.color_matrix_1(
                    static_cast<std::size_t>(r), static_cast<std::size_t>(c));
            }
        }
        return m;
    }();
    const Matrix c2 = [&] {
        const DcpMatrix3& src =
            md.color_matrix_2.has_value() ? *md.color_matrix_2 : md.color_matrix_1;
        Matrix m{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r][c] = src(static_cast<std::size_t>(r),
                              static_cast<std::size_t>(c));
            }
        }
        return m;
    }();

    if (has1 && has2) {
        const double t1 = md.temperature_1;
        const double t2 = md.temperature_2;
        const bool lt = t1 < t2;
        double m = 1.0;
        if (lt ? wbtemp <= t1 : wbtemp >= t1) {
            m = 1.0;
        } else if (lt ? wbtemp >= t2 : wbtemp <= t2) {
            m = 0.0;
        } else {
            const double invT = 1.0 / wbtemp;
            m = (invT - 1.0 / t2) / (1.0 / t1 - 1.0 / t2);
        }
        if (m >= 1.0) {
            return c1;
        }
        if (m <= 0.0) {
            return c2;
        }
        return mix(c1, m, c2, 1.0 - m);
    }
    return has1 ? c1 : c2;
}

// find() for the automatic (wbtemp <= 0) path; xy is the iterated estimate.
Matrix findAuto(const DcpMetadata& md, const XY& white_xy, int preferred,
                double wbtemp)
{
    if (wbtemp <= 0.0) {
        double resolved = xyToTemperature(white_xy);
        // Call the same branch shape with a positive resolved temperature; if
        // resolved is 0 the tests using this helper do not exercise it.
        return find(md, white_xy, preferred, resolved);
    }
    return find(md, white_xy, preferred, wbtemp);
}

XY neutralToXy(const DcpMetadata& md, const Triple& n, int preferred,
               double wbtemp)
{
    XY last = {0.3457, 0.3585};
    for (int pass = 0; pass < 30; ++pass) {
        const Matrix m = findAuto(md, last, preferred, wbtemp);
        XY next = xyzToXy(multiply(inverse(m), n));
        if (std::fabs(next[0] - last[0]) + std::fabs(next[1] - last[1]) <
            0.0000001) {
            return next;
        }
        if (pass == 29) {
            next[0] = (last[0] + next[0]) * 0.5;
            next[1] = (last[1] + next[1]) * 0.5;
        }
        last = next;
    }
    return last;
}

// Full independent makeXyzCam reference. wb_* / pre_mul / cam_wb / preferred
// / use_fwd have the same meaning as the module arguments.
Matrix makeXyzCam(const DcpMetadata& md, const Triple& wb_mult,
                  double wbtemp, const Triple& pre_mul,
                  const Matrix& cam_wb_matrix, int preferred, bool use_fwd)
{
    const Triple n = neutral(wb_mult, pre_mul, cam_wb_matrix);
    const XY white_xy = neutralToXy(md, n, preferred, wbtemp);

    bool has_f1 = use_fwd && md.forward_matrix_1.has_value();
    bool has_f2 = use_fwd && md.forward_matrix_2.has_value();
    bool has_c1 = true;
    bool has_c2 = secondActive(md);
    if (preferred == 1) {
        if (has_f1) {
            has_f2 = false;
        }
        if (has_c1) {
            has_c2 = false;
        }
    } else if (preferred == 2) {
        if (has_f2) {
            has_f1 = false;
        }
        if (has_c2) {
            has_c1 = false;
        }
    }

    Matrix cm1{};
    Matrix cm2{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            cm1[r][c] = md.color_matrix_1(static_cast<std::size_t>(r),
                                          static_cast<std::size_t>(c));
        }
    }
    const DcpMatrix3& second_src =
        md.color_matrix_2.has_value() ? *md.color_matrix_2 : md.color_matrix_1;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            cm2[r][c] = second_src(static_cast<std::size_t>(r),
                                   static_cast<std::size_t>(c));
        }
    }
    Matrix f1{};
    Matrix f2{};
    if (md.forward_matrix_1.has_value()) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                f1[r][c] = (*md.forward_matrix_1)(static_cast<std::size_t>(r),
                                                  static_cast<std::size_t>(c));
            }
        }
    }
    if (md.forward_matrix_2.has_value()) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                f2[r][c] = (*md.forward_matrix_2)(static_cast<std::size_t>(r),
                                                  static_cast<std::size_t>(c));
            }
        }
    }

    double m = 1.0;
    if ((has_c1 && has_c2) || (has_f1 && has_f2)) {
        const double t1 = md.temperature_1;
        const double t2 = md.temperature_2;
        const bool lt = t1 < t2;
        if (lt ? wbtemp <= t1 : wbtemp >= t1) {
            m = 1.0;
        } else if (lt ? wbtemp >= t2 : wbtemp <= t2) {
            m = 0.0;
        } else {
            const double invT = 1.0 / wbtemp;
            m = (invT - 1.0 / t2) / (1.0 / t1 - 1.0 / t2);
        }
    }

    Matrix cm{};
    if (has_c1 && has_c2) {
        cm = m >= 1.0 ? cm1 : (m <= 0.0 ? cm2 : mix(cm1, m, cm2, 1.0 - m));
    } else if (has_c1) {
        cm = cm1;
    } else {
        cm = cm2;
    }

    const Triple white_xyz = xyToXyz(white_xy);
    Matrix cam_xyz{};
    if (has_f1 || has_f2) {
        Matrix fwd{};
        if (has_f1 && has_f2) {
            fwd = m >= 1.0 ? f1 : (m <= 0.0 ? f2 : mix(f1, m, f2, 1.0 - m));
        } else if (has_f1) {
            fwd = f1;
        } else {
            fwd = f2;
        }
        const Triple camera_white = multiply(cm, white_xyz);
        Matrix wd{};
        for (int i = 0; i < 3; ++i) {
            wd[i][i] = camera_white[i];
        }
        cam_xyz = inverse(multiply(fwd, inverse(wd)));
    } else {
        const Triple white_d50 = {0.3457, 0.3585, 0.2958};
        cam_xyz = multiply(cm, mapWhite(white_d50, white_xyz));
    }

    const Matrix S = xyzSrgbMatrix();
    Matrix cam_rgb = multiply(cam_xyz, S);
    for (int i = 0; i < 3; ++i) {
        double num = 0.0;
        for (int j = 0; j < 3; ++j) {
            num += cam_rgb[i][j];
        }
        for (int j = 0; j < 3; ++j) {
            cam_rgb[i][j] /= num;
        }
    }
    return multiply(S, inverse(cam_rgb));
}

} // namespace ref

// ---------------------------------------------------------------------------
// Check helpers
// ---------------------------------------------------------------------------

void checkMatrix(int line, const char* expr, const Matrix& actual,
                 const Matrix& expected, double rel)
{
    ++g_checks;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double tol = rel * std::max(1.0, std::fabs(expected[i][j]));
            if (!(std::fabs(actual[i][j] - expected[i][j]) <= tol)) {
                ++g_failures;
                std::fprintf(stderr,
                             "FAIL %s:%d: %s[%d][%d] = %.17g, expected %.17g "
                             "(rel %.3g)\n",
                             __FILE__, line, expr, i, j, actual[i][j],
                             expected[i][j], rel);
                return;
            }
        }
    }
}

void checkTriple(int line, const char* expr, const Triple& actual,
                 const Triple& expected, double rel)
{
    ++g_checks;
    for (int i = 0; i < 3; ++i) {
        const double tol = rel * std::max(1.0, std::fabs(expected[i]));
        if (!(std::fabs(actual[i] - expected[i]) <= tol)) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: %s[%d] = %.17g, expected %.17g "
                         "(rel %.3g)\n",
                         __FILE__, line, expr, i, actual[i], expected[i], rel);
            return;
        }
    }
}

void checkXy(int line, const char* expr, const XY& actual, const XY& expected,
             double rel)
{
    ++g_checks;
    for (int i = 0; i < 2; ++i) {
        const double tol = rel * std::max(1.0, std::fabs(expected[i]));
        if (!(std::fabs(actual[i] - expected[i]) <= tol)) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: %s[%d] = %.17g, expected %.17g "
                         "(rel %.3g)\n",
                         __FILE__, line, expr, i, actual[i], expected[i], rel);
            return;
        }
    }
}

#define CHECK_MATRIX(actual, expected, rel)                                     \
    checkMatrix(__LINE__, #actual, actual, expected, rel)

#define CHECK_TRIPLE(actual, expected, rel)                                     \
    checkTriple(__LINE__, #actual, actual, expected, rel)

#define CHECK_XY(actual, expected, rel)                                         \
    checkXy(__LINE__, #actual, actual, expected, rel)

bool matricesEqual(const Matrix& a, const Matrix& b)
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            if (!(a[i][j] == b[i][j])) {
                return false;
            }
        }
    }
    return true;
}

bool triplesEqual(const Triple& a, const Triple& b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

bool xysEqual(const XY& a, const XY& b)
{
    return a[0] == b[0] && a[1] == b[1];
}

bool matrixFinite(const Matrix& m)
{
    for (const Triple& row : m) {
        for (double value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

bool tripleFinite(const Triple& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) &&
           std::isfinite(v[2]);
}

Matrix sentinelMatrix()
{
    Matrix m{};
    double v = 101.0;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m[i][j] = v;
            v += 1.0;
        }
    }
    return m;
}

DcpXyzCamResult sentinelResult()
{
    DcpXyzCamResult r;
    r.camera_to_xyz = sentinelMatrix();
    r.neutral = {701.0, 702.0, 703.0};
    r.white_xy = {0.1234, 0.5678};
    return r;
}

bool resultsEqual(const DcpXyzCamResult& a, const DcpXyzCamResult& b)
{
    return matricesEqual(a.camera_to_xyz, b.camera_to_xyz) &&
           triplesEqual(a.neutral, b.neutral) && xysEqual(a.white_xy, b.white_xy);
}

double maxAbsDiff(const Matrix& a, const Matrix& b)
{
    double d = 0.0;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            d = std::max(d, std::fabs(a[i][j] - b[i][j]));
        }
    }
    return d;
}

DcpMetadata singleMetadata(const Matrix& cm1)
{
    DcpMetadata md;
    md.color_matrix_1 = asDcpMatrix(cm1);
    md.temperature_1 = 2850.0;
    md.temperature_2 = 6500.0;
    return md;
}

DcpMetadata dualMetadata(const Matrix& cm1, const Matrix& cm2,
                         std::uint16_t illuminant_2 = 21)
{
    DcpMetadata md = singleMetadata(cm1);
    md.color_matrix_2 = asDcpMatrix(cm2);
    md.calibration_illuminant_2 = illuminant_2;
    return md;
}

DcpMetadata withForward1(DcpMetadata md, const Matrix& f1)
{
    md.forward_matrix_1 = asDcpMatrix(f1);
    return md;
}

DcpMetadata withForward2(DcpMetadata md, const Matrix& f2)
{
    md.forward_matrix_2 = asDcpMatrix(f2);
    return md;
}

DcpMetadata withForward(DcpMetadata md, const Matrix& f1, const Matrix& f2)
{
    md = withForward1(std::move(md), f1);
    return withForward2(std::move(md), f2);
}

DcpWhiteBalance wb(double temperature = 4000.0)
{
    DcpWhiteBalance w;
    w.temperature = temperature;
    w.multipliers = kWbMultipliers;
    return w;
}

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

void testConstants()
{
    // Exact float values copied from ART src/engine/iccmatrices.h (D50
    // Bradford-adapted sRGB and ProPhoto rows) so a typo in the header cannot
    // pass.
    const float expected_xyz_srgb[3][3] = {
        {0.4360747f, 0.3850649f, 0.1430804f},
        {0.2225045f, 0.7168786f, 0.0606169f},
        {0.0139322f, 0.0971045f, 0.7141733f}};
    const float expected_prophoto_xyz[3][3] = {
        {1.3459433f, -0.2556075f, -0.0511118f},
        {-0.5445989f, 1.5081673f, 0.0205351f},
        {0.0f, 0.0f, 1.2118128f}};
    const float expected_xyz_prophoto[3][3] = {
        {0.7976749f, 0.1351917f, 0.0313534f},
        {0.2880402f, 0.7118741f, 0.0000857f},
        {0.0f, 0.0f, 0.8252100f}};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            CHECK(xyz_sRGB[r][c] == expected_xyz_srgb[r][c]);
            CHECK(prophoto_xyz[r][c] == expected_prophoto_xyz[r][c]);
            CHECK(xyz_prophoto[r][c] == expected_xyz_prophoto[r][c]);
        }
    }

    // Inverse tables from the same ART header (double copy, only used to
    // verify that the float constants are mutual inverses).
    const double srgb_xyz[3][3] = {{3.1338561, -1.6168667, -0.4906146},
                                   {-0.9787684, 1.9161415, 0.0334540},
                                   {0.0719453, -0.2289914, 1.4052427}};
    CHECK_MATRIX(ref::multiply(asMatrix(xyz_sRGB), asMatrix(srgb_xyz)),
                 kIdentity, 5e-7);
    CHECK_MATRIX(ref::multiply(asMatrix(prophoto_xyz),
                               asMatrix(xyz_prophoto)),
                 kIdentity, 2e-7);
    CHECK_MATRIX(ref::multiply(ref::multiply(asMatrix(prophoto_xyz),
                                             asMatrix(xyz_prophoto)),
                               asMatrix(xyz_prophoto)),
                 asMatrix(xyz_prophoto), 2e-7);

    // ART's D50 sRGB white: xyz_sRGB * (1,1,1).
    const Triple d50_white = ref::multiply(asMatrix(xyz_sRGB), Triple{1, 1, 1});
    CHECK_REL(d50_white[0], 0.9642200022935867, 1e-15);
    CHECK_REL(d50_white[1], 0.9999999888241291, 1e-15);
    CHECK_REL(d50_white[2], 0.8252100143581629, 1e-15);
    const XY d50_xy = xyzToXy(d50_white);
    CHECK_NEAR(d50_xy[0], 0.34566918703847888, 1e-15);
    CHECK_NEAR(d50_xy[1], 0.35849617551293544, 1e-15);
}

// ---------------------------------------------------------------------------
// 3x3 linear algebra
// ---------------------------------------------------------------------------

void testLinearAlgebra()
{
    const Matrix A = {{{1.0, 2.0, 3.0}, {0.0, 1.0, 4.0}, {5.0, 6.0, 0.0}}};
    const Matrix B = {{{1.0, 0.0, 2.0}, {0.0, 1.0, 0.0}, {3.0, 0.0, 1.0}}};

    // Hand-computed product A * B.
    const Matrix expected_ab = {{{10.0, 2.0, 5.0},
                                 {12.0, 1.0, 4.0},
                                 {5.0, 6.0, 10.0}}};
    CHECK_MATRIX(multiply3x3(A, B), expected_ab, 1e-15);
    // Non-commutative: B * A differs.
    const Matrix expected_ba = {{{11.0, 14.0, 3.0},
                                 {0.0, 1.0, 4.0},
                                 {8.0, 12.0, 9.0}}};
    CHECK_MATRIX(multiply3x3(B, A), expected_ba, 1e-15);
    CHECK(!matricesEqual(multiply3x3(A, B), multiply3x3(B, A)));
    CHECK_MATRIX(multiply3x3(A, kIdentity), A, 0.0);
    CHECK_MATRIX(multiply3x3(kIdentity, B), B, 0.0);

    // Matrix-vector products (hand-computed).
    const Triple v = {1.0, 2.0, 3.0};
    const Triple expected_av = {14.0, 14.0, 17.0};
    CHECK_TRIPLE(multiply3x3v3(A, v), expected_av, 1e-15);
    const Triple expected_bv = {7.0, 2.0, 6.0};
    CHECK_TRIPLE(multiply3x3v3(B, v), expected_bv, 1e-15);

    // Hand-computed inverse of A: [[-24,18,5],[20,-15,-4],[-5,4,1]] (det = 1).
    const Matrix expected_inv_a = {{{-24.0, 18.0, 5.0},
                                    {20.0, -15.0, -4.0},
                                    {-5.0, 4.0, 1.0}}};
    Matrix inv_a{};
    CHECK(invert3x3(A, inv_a));
    CHECK_MATRIX(inv_a, expected_inv_a, 1e-12);
    CHECK_MATRIX(multiply3x3(inv_a, A), kIdentity, 1e-12);
    CHECK_MATRIX(multiply3x3(A, inv_a), kIdentity, 1e-12);

    // A realistic colour matrix: invert3x3(A) * A ~ I in both orders and
    // agrees with the independent cofactor inverse.
    Matrix inv_c1{};
    CHECK(invert3x3(kC1, inv_c1));
    CHECK_MATRIX(inv_c1, ref::inverse(kC1), 1e-12);
    CHECK_MATRIX(multiply3x3(inv_c1, kC1), kIdentity, 1e-12);
    CHECK_MATRIX(multiply3x3(kC1, inv_c1), kIdentity, 1e-12);
    CHECK_MATRIX(inv_c1, ref::inverse(kC1), 1e-12);
    Matrix inv_f1{};
    CHECK(invert3x3(kF1, inv_f1));
    CHECK_MATRIX(multiply3x3(kF1, inv_f1), kIdentity, 1e-12);

    // Singular, near-singular and non-finite matrices: false and out untouched.
    Matrix out = sentinelMatrix();
    const Matrix sentinel = out;
    Matrix zero{};
    CHECK(!invert3x3(zero, out));
    CHECK(matricesEqual(out, sentinel));

    const Matrix duplicate_rows = {{{1.0, 2.0, 3.0},
                                    {1.0, 2.0, 3.0},
                                    {4.0, 5.0, 6.0}}};
    CHECK(!invert3x3(duplicate_rows, out));
    CHECK(matricesEqual(out, sentinel));

    const Matrix nearly_singular = {{{1.0e-11, 0.0, 0.0},
                                     {0.0, 1.0, 0.0},
                                     {0.0, 0.0, 1.0}}};
    CHECK(!invert3x3(nearly_singular, out));
    CHECK(matricesEqual(out, sentinel));

    Matrix has_nan = kC1;
    has_nan[1][1] = std::numeric_limits<double>::quiet_NaN();
    CHECK(!invert3x3(has_nan, out));
    CHECK(matricesEqual(out, sentinel));

    Matrix has_inf = kC1;
    has_inf[0][2] = std::numeric_limits<double>::infinity();
    CHECK(!invert3x3(has_inf, out));
    CHECK(matricesEqual(out, sentinel));

    // Determinant threshold is |det| < 1e-10 (strict): det == 1e-10 succeeds,
    // det == 5e-11 fails.
    const Matrix boundary_ok = {{{1.0e-10, 0.0, 0.0},
                                 {0.0, 1.0, 0.0},
                                 {0.0, 0.0, 2.0}}};
    Matrix boundary_inv{};
    CHECK(invert3x3(boundary_ok, boundary_inv));
    CHECK_NEAR(boundary_inv[0][0], 1.0e10, 1.0e-2);
    CHECK_NEAR(boundary_inv[1][1], 1.0, 1e-15);
    CHECK_NEAR(boundary_inv[2][2], 0.5, 1e-15);
    CHECK_MATRIX(multiply3x3(boundary_ok, boundary_inv), kIdentity, 1e-12);
    const Matrix boundary_bad = {{{1.0e-10, 0.0, 0.0},
                                  {0.0, 1.0, 0.0},
                                  {0.0, 0.0, 0.5}}};
    out = sentinelMatrix();
    CHECK(!invert3x3(boundary_bad, out));
    CHECK(matricesEqual(out, sentinel));

    // mix3x3: element-wise weighted sum, endpoints select an operand.
    const Matrix mixed = mix3x3(A, 0.25, B, 0.75);
    const Matrix expected_mixed = {{{0.25 * 1.0 + 0.75 * 1.0,
                                     0.25 * 2.0 + 0.75 * 0.0,
                                     0.25 * 3.0 + 0.75 * 2.0},
                                    {0.25 * 0.0 + 0.75 * 0.0,
                                     0.25 * 1.0 + 0.75 * 1.0,
                                     0.25 * 4.0 + 0.75 * 0.0},
                                    {0.25 * 5.0 + 0.75 * 3.0,
                                     0.25 * 6.0 + 0.75 * 0.0,
                                     0.25 * 0.0 + 0.75 * 1.0}}};
    CHECK_MATRIX(mixed, expected_mixed, 1e-15);
    CHECK_MATRIX(mix3x3(A, 1.0, B, 0.0), A, 0.0);
    CHECK_MATRIX(mix3x3(A, 0.0, B, 1.0), B, 0.0);
    CHECK_MATRIX(mix3x3(A, 0.3, A, 0.7), A, 1e-15);

    // mapWhiteMatrix --------------------------------------------------------
    const Triple white_d50 = {0.95047, 1.0, 1.08883};
    const Triple white_d65 = {0.96422, 1.0, 0.82521};
    CHECK_MATRIX(mapWhiteMatrix(white_d50, white_d50), kIdentity, 1e-12);
    CHECK_MATRIX(mapWhiteMatrix(white_d65, white_d65), kIdentity, 1e-12);

    // Zero cone response for white1 -> every ratio is 10.0 -> 10 * I.
    const Matrix ten_identity = {{{10.0, 0.0, 0.0},
                                  {0.0, 10.0, 0.0},
                                  {0.0, 0.0, 10.0}}};
    const Triple zero_white = {0.0, 0.0, 0.0};
    CHECK_MATRIX(mapWhiteMatrix(zero_white, white_d50), ten_identity, 1e-12);
    // Ratios clamped at 10: white2 = 1000 * white1 in cone space.
    CHECK_MATRIX(mapWhiteMatrix({1.0, 1.0, 1.0}, {1000.0, 1000.0, 1000.0}),
                 ten_identity, 1e-12);
    // Ratio exactly 0.5 in every cone -> 0.5 * I.
    const Matrix half_identity = {{{0.5, 0.0, 0.0},
                                   {0.0, 0.5, 0.0},
                                   {0.0, 0.0, 0.5}}};
    CHECK_MATRIX(mapWhiteMatrix({2.0, 2.0, 2.0}, {1.0, 1.0, 1.0}),
                 half_identity, 1e-12);

    // DNG white adaptation: D50 -> D65 through xyToXyz's D50/D65 chromaticities
    // is close to ART iccmatrices.h's float d65_d50 table (the two tables
    // use slightly different reference whites, hence the 5e-4 tolerance).
    const Triple d50_xyz = xyToXyz({0.3457, 0.3585});
    const Triple d65_xyz = xyToXyz({0.3127, 0.3290});
    const double art_d65_d50[3][3] = {{0.9555766, -0.0230393, 0.0631636},
                                      {-0.0282895, 1.0099416, 0.0210077},
                                      {0.0122982, -0.0204830, 1.3299098}};
    const Matrix adapted = mapWhiteMatrix(d50_xyz, d65_xyz);
    CHECK_MATRIX(adapted, asMatrix(art_d65_d50), 5e-4);
    // Round trip back to D50 is the identity (all ratios are within limits).
    CHECK_MATRIX(ref::multiply(adapted, mapWhiteMatrix(d65_xyz, d50_xyz)),
                 kIdentity, 1e-12);
    CHECK(!matricesEqual(adapted, kIdentity));
    // Independent cone-space property: mb * M * white1 == clamp(mb * white2).
    const double mb_raw[3][3] = {{0.8951, 0.2664, -0.1614},
                                 {-0.7502, 1.7135, 0.0367},
                                 {0.0389, -0.0685, 1.0296}};
    const Matrix mb = asMatrix(mb_raw);
    const Triple mapped = ref::multiply(mb, ref::multiply(adapted, d50_xyz));
    const Triple cone_d65 = ref::multiply(mb, d65_xyz);
    for (int i = 0; i < 3; ++i) {
        CHECK_REL(mapped[i], cone_d65[i], 1e-12);
    }
    // Negative cone response of white2 is clamped to zero, and the DNG
    // ratio/clamp then floors each scale at 0.1: with white1 = {1,1,1},
    // mb*white1 = {1.0001, 1.0, 1.0}; white2 = {-1,0,0} gives cone response
    // {-0.8951, 0.7502, -0.0389} -> clamped {0, 0.7502, 0} -> ratios
    // {0, 0.7502, 0} -> scales {max(0.1,0)=0.1, 0.7502, 0.1}; mapped cone
    // response is scale * (mb*white1) = {0.10001, 0.7502, 0.1}.
    const Matrix neg_adapt = mapWhiteMatrix({1.0, 1.0, 1.0}, {-1.0, 0.0, 0.0});
    const Triple neg_mapped =
        ref::multiply(mb, ref::multiply(neg_adapt, Triple{1.0, 1.0, 1.0}));
    CHECK_REL(neg_mapped[0], 0.1 * 1.0001, 1e-12);
    CHECK_REL(neg_mapped[1], 0.7502, 1e-12);
    CHECK_REL(neg_mapped[2], 0.1, 1e-12);
    // A completely zero scale floors at 0.1, not 0.
    CHECK_MATRIX(neg_adapt,
                 ref::mapWhite(Triple{1.0, 1.0, 1.0}, Triple{-1.0, 0.0, 0.0}),
                 1e-12);
}

// ---------------------------------------------------------------------------
// xy / XYZ helpers and xyCoordToTemperature
// ---------------------------------------------------------------------------

void testXyHelpers()
{
    const Triple d65_xyz = {0.95047, 1.0, 1.08883};
    const XY d65_xy = xyzToXy(d65_xyz);
    CHECK_NEAR(d65_xy[0], 0.31272661468101209, 1e-15);
    CHECK_NEAR(d65_xy[1], 0.32902313032606195, 1e-15);

    // S * (1,1,1) -> ART's D50 sRGB white chromaticity.
    const XY d50_product_xy = xyzToXy(
        multiply3x3v3(asMatrix(xyz_sRGB), Triple{1.0, 1.0, 1.0}));
    CHECK_NEAR(d50_product_xy[0], 0.34566918703847888, 1e-15);
    CHECK_NEAR(d50_product_xy[1], 0.35849617551293544, 1e-15);

    // Total <= 0 (or non-finite in CaptRAW) falls back to D50.
    const XY fallback = {0.3457, 0.3585};
    CHECK_XY(xyzToXy({0.0, 0.0, 0.0}), fallback, 0.0);
    CHECK_XY(xyzToXy({-1.0, -2.0, 1.0}), fallback, 0.0);
    CHECK_XY(xyzToXy({1.0, 1.0, -2.0}), fallback, 0.0);
    CHECK_XY(xyzToXy({kNaN, 1.0, 1.0}), fallback, 0.0);
    CHECK_XY(xyzToXy({kInf, 1.0, 1.0}), fallback, 0.0);
    CHECK_XY(xyzToXy({1.0, -kInf, 1.0}), fallback, 0.0);

    // xyToXyz locked values.
    CHECK_TRIPLE(xyToXyz({0.3457, 0.3585}),
                 (Triple{0.96429567642956771, 1.0, 0.82510460251046025}),
                 1e-15);
    CHECK_TRIPLE(xyToXyz({0.3127, 0.3290}),
                 (Triple{0.95045592705167159, 1.0, 1.0890577507598784}),
                 1e-15);
    CHECK_TRIPLE(xyToXyz({0.2, 0.2}), (Triple{1.0, 1.0, 3.0}), 1e-15);
    CHECK_TRIPLE(xyToXyz({0.5, 0.4}), (Triple{1.25, 1.0, 0.25}), 1e-14);

    // Clamping behaviour from ART: per-component clamp then x+y <= 0.999999.
    CHECK_TRIPLE(xyToXyz({0.6, 0.6}),
                 (Triple{1.0, 1.0, 2.000002000170534e-06}), 1e-6);
    CHECK_TRIPLE(xyToXyz({0.0, 0.0}), (Triple{1.0, 1.0, 999998.0}), 1e-12);
    CHECK_TRIPLE(xyToXyz({-1.0, 0.5}),
                 (Triple{1.9999999999999999e-06, 1.0,
                         0.99999799999999994}),
                 1e-9);
    CHECK_TRIPLE(xyToXyz({2.0, 0.5}),
                 (Triple{1.9999979999999999, 1.0,
                         3.0000009999207333e-06}),
                 1e-9);
    // CaptRAW safety: non-finite coordinates use D50 instead of NaN.
    CHECK_TRIPLE(xyToXyz({kNaN, 0.3}), xyToXyz({0.3457, 0.3585}), 1e-15);
    CHECK_TRIPLE(xyToXyz({0.3, kInf}), xyToXyz({0.3457, 0.3585}), 1e-15);

    // Round trip xyzToXy(xyToXyz(xy)) == xy for interior coordinates.
    const XY roundtrip_points[] = {{0.3127, 0.3290}, {0.3457, 0.3585},
                                   {0.2, 0.2},       {0.5, 0.4},
                                   {0.30, 0.40},     {0.4, 0.30}};
    for (const XY& xy : roundtrip_points) {
        const XY back = xyzToXy(xyToXyz(xy));
        CHECK_NEAR(back[0], xy[0], 1e-12);
        CHECK_NEAR(back[1], xy[1], 1e-12);
    }

    // xyCoordToTemperature: table points u,v converted back to xy must return
    // exactly 1e6 / r for that table row (10 -> 100000K, 600 -> 1666.67K).
    struct TempPoint {
        double x;
        double y;
        double kelvin;
    };
    const TempPoint temp_points[] = {
        {0.24258347506937603, 0.23801808253513565, 100000.0},
        {0.25645269265099668, 0.25763351681047303, 20000.0},
        {0.28063070147845237, 0.28827854671280279, 10000.0},
        {0.36276075456632401, 0.36496212751328033, 4444.4444444444},
        {0.44746290230454494, 0.4074160420576543, 2857.1428571429},
        {0.51540634079149927, 0.41465165001794119, 2105.2631578947},
        {0.56508042895442356, 0.40271447721179626, 1666.6666666667}};
    for (const TempPoint& p : temp_points) {
        const double t = xyCoordToTemperature({p.x, p.y});
        CHECK_REL(t, p.kelvin, 1e-8);
        CHECK_REL(xyCoordToTemperature({p.x, p.y}), ref::xyToTemperature({p.x, p.y}),
                  1e-12);
    }
    // Locked values for non-table chromaticities (independent Python
    // evaluation of ART's loop).
    CHECK_REL(xyCoordToTemperature({0.3457, 0.3585}), 5000.70660507, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.3127, 0.3290}), 6503.7071848, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.4, 0.35}), 3234.98077189, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.5, 0.4}), 2151.54606873, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.7, 0.3}), 1666.66666667, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.9, 0.9}), 1971.79014042, 1e-8);
    CHECK_REL(xyCoordToTemperature({0.2, 0.1}), 100000.0, 1e-8);
    // Mid-table interpolation agrees with the reference loop.
    CHECK_REL(xyCoordToTemperature({0.330, 0.340}), ref::xyToTemperature({0.330, 0.340}),
              1e-12);
    CHECK_REL(xyCoordToTemperature({0.380, 0.380}), ref::xyToTemperature({0.380, 0.380}),
              1e-12);
    // Temperature decreases as the locus moves from 20000K to 1666K.
    CHECK(xyCoordToTemperature({0.25645269265099668, 0.25763351681047303}) >
          xyCoordToTemperature({0.36276075456632401, 0.36496212751328033}));
    CHECK(xyCoordToTemperature({0.36276075456632401, 0.36496212751328033}) >
          xyCoordToTemperature({0.51540634079149927, 0.41465165001794119}));

    // CaptRAW safety: degenerate chromaticities return 0.0, not NaN/kInf.
    CHECK(xyCoordToTemperature({1.5, 0.0}) == 0.0);
    CHECK(xyCoordToTemperature({3.0, 0.25}) == 0.0);
    CHECK(xyCoordToTemperature({kNaN, 0.3}) == 0.0);
    CHECK(xyCoordToTemperature({0.3, kInf}) == 0.0);
    CHECK(xyCoordToTemperature({-kInf, 0.3}) == 0.0);
}

// ---------------------------------------------------------------------------
// computeCameraNeutral: white balance multipliers + pre_mul + cam_wb_matrix
// ---------------------------------------------------------------------------

void testComputeCameraNeutral()
{
    // The cam_wb_matrix constant is xyz_sRGB * synthetic rgb_cam. Verify
    // that construction against the public float constants.
    const double rgb_cam_raw[3][3] = {{1.0, 0.2, -0.1},
                                      {-0.1, 1.1, 0.2},
                                      {0.05, -0.15, 0.9}};
    CHECK_MATRIX(kCamWb, multiply3x3(asMatrix(xyz_sRGB), asMatrix(rgb_cam_raw)),
                 1e-14);

    DcpWhiteBalance w;
    w.temperature = 4000.0;
    w.multipliers = kWbMultipliers;

    Triple neutral{};
    CHECK(computeCameraNeutral(w, kPreMul, kCamWb, neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(neutral, kNeutralLocked, 1e-12);
    // Independent reference formula (cofactor inverse, test-local constants).
    CHECK_TRIPLE(neutral, ref::neutral(kWbMultipliers, kPreMul, kCamWb), 1e-12);
    // Normalisation: max entry is 1, all entries finite.
    CHECK(neutral[0] == 1.0);
    CHECK(std::isfinite(neutral[0]) && std::isfinite(neutral[1]) &&
          std::isfinite(neutral[2]));

    // pre_mul = 1, multipliers = 1: pure inverse(cam_wb_matrix) * xyz_sRGB.
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{1.0, 1.0, 1.0}},
                               {1.0, 1.0, 1.0}, kCamWb, neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(neutral, kNeutralOnesLocked, 1e-12);

    // Cam_wb_matrix = identity: cam_rgb = xyz_sRGB directly. Locked values.
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{1.0, 1.0, 1.0}},
                               {1.0, 1.0, 1.0}, kIdentity, neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(neutral,
                 (Triple{0.96422001306958516, 1.0, 0.82521002358060358}),
                 1e-12);
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{1.0, 1.0, 1.0}},
                               {0.5, 1.0, 2.0}, kIdentity, neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(neutral,
                 (Triple{1.0, 0.51855384997481524, 0.21395791738276501}),
                 1e-12);
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{1.2, 1.0, 0.8}},
                               {1.0, 1.0, 1.0}, kIdentity, neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(neutral,
                 (Triple{0.99074113411606013, 1.0, 0.66367369058295589}),
                 1e-12);

    // pre_mul semantics: neutral_i = camwb_i / pre_mul_i then normalise.
    const Triple wb_ones = {1.0, 1.0, 1.0};
    Triple n_pre1{};
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, wb_ones}, {1.0, 1.0, 1.0},
                               kCamWb, n_pre1) == DcpColorStatus::Ok);
    CHECK_TRIPLE(n_pre1, kNeutralOnesLocked, 1e-12);
    Triple n_pre2{};
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, wb_ones}, {0.5, 1.0, 2.0},
                               kCamWb, n_pre2) == DcpColorStatus::Ok);
    CHECK_TRIPLE(n_pre2,
                 (Triple{1.0, 0.40547263681592072, 0.30845771144278628}),
                 1e-12);
    // Explicit independent relation: pre {0.5,1,2} doubles R, keeps G,
    // halves B relative to pre {1,1,1}; renormalise by the new maximum.
    {
        Triple expected = {n_pre1[0] / 0.5, n_pre1[1] / 1.0, n_pre1[2] / 2.0};
        const double mx = std::max({expected[0], expected[1], expected[2]});
        for (double& value : expected) {
            value /= mx;
        }
        CHECK_TRIPLE(n_pre2, expected, 1e-12);
    }

    // Scaling multipliers or pre_mul by a common factor cancels in the
    // normalisation.
    Triple scaled_wb{};
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{4.8, 4.0, 3.2}},
                               {1.0, 2.0, 4.0}, kCamWb, scaled_wb) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(scaled_wb, kNeutralLocked, 1e-12);

    // Temperature does not enter the neutral, but must be finite.
    Triple diff_temp{};
    CHECK(computeCameraNeutral(DcpWhiteBalance{1234.0, kWbMultipliers},
                               kPreMul, kCamWb, diff_temp) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(diff_temp, kNeutralLocked, 1e-14);
    CHECK(computeCameraNeutral(DcpWhiteBalance{-1.0, kWbMultipliers}, kPreMul,
                               kCamWb, diff_temp) == DcpColorStatus::Ok);
    CHECK_TRIPLE(diff_temp, kNeutralLocked, 1e-14);

    // Error cases leave out untouched.
    Triple out = {901.0, 902.0, 903.0};
    const Triple sentinel = out;

    const Triple zero_pre_cases[] = {{0.0, 1.0, 1.0}, {1.0, 0.0, 1.0},
                                     {1.0, 1.0, 0.0}};
    for (const Triple& pre : zero_pre_cases) {
        CHECK(computeCameraNeutral(w, pre, kCamWb, out) ==
              DcpColorStatus::InvalidInput);
        CHECK(triplesEqual(out, sentinel));
    }
    CHECK(computeCameraNeutral(w, Triple{kNaN, 1.0, 1.0}, kCamWb, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    CHECK(computeCameraNeutral(w, {1.0, kInf, 1.0}, kCamWb, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));

    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{kNaN, 1.0, 1.0}},
                               kPreMul, kCamWb, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    CHECK(computeCameraNeutral(DcpWhiteBalance{kNaN, kWbMultipliers}, kPreMul,
                               kCamWb, out) == DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    CHECK(computeCameraNeutral(DcpWhiteBalance{kInf, kWbMultipliers}, kPreMul,
                               kCamWb, out) == DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));

    // Non-finite cam_wb_matrix -> InvalidInput; finite singular -> SingularMatrix.
    Matrix bad_cam = kCamWb;
    bad_cam[2][1] = kNaN;
    CHECK(computeCameraNeutral(w, kPreMul, bad_cam, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    Matrix singular_cam = kCamWb;
    singular_cam[1] = singular_cam[0];
    CHECK(computeCameraNeutral(w, kPreMul, singular_cam, out) ==
          DcpColorStatus::SingularMatrix);
    CHECK(triplesEqual(out, sentinel));
    CHECK(computeCameraNeutral(w, kPreMul, Matrix{}, out) ==
          DcpColorStatus::SingularMatrix);
    CHECK(triplesEqual(out, sentinel));

    // Zero/negative neutral: max entry is not > 0 -> InvalidInput (ART would
    // divide by zero or produce a meaningless normalisation).
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{0.0, 0.0, 0.0}},
                               kPreMul, kCamWb, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{-1.0, -1.0, -1.0}},
                               kPreMul, kCamWb, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(triplesEqual(out, sentinel));
    // A single zero multiplier is allowed as long as the max stays positive.
    Triple partial_zero{};
    CHECK(computeCameraNeutral(DcpWhiteBalance{4000.0, Triple{1.0, 0.0, 0.0}},
                               kPreMul, kCamWb, partial_zero) ==
          DcpColorStatus::Ok);
    CHECK(std::isfinite(partial_zero[0]) && std::isfinite(partial_zero[1]) &&
          std::isfinite(partial_zero[2]));
    CHECK(std::max({partial_zero[0], partial_zero[1], partial_zero[2]}) ==
          1.0);
}

// ---------------------------------------------------------------------------
// findXyztoCamera
// ---------------------------------------------------------------------------

void testFindXyztoCamera()
{
    Matrix out = sentinelMatrix();
    const Matrix sentinel = out;
    const XY some_xy = {0.3457, 0.3585};

    // Single ColorMatrix1: always returned, whatever the preferred value or
    // temperature (the wbtemp <= 0 xy->temperature path is not needed).
    const DcpMetadata single = singleMetadata(kC1);
    for (int preferred : {0, 1, 2, -1, 3, 99}) {
        for (double wbtemp : {4000.0, -1.0, 0.0, 9000.0}) {
            CHECK(findXyztoCamera(single, some_xy, preferred, wbtemp, out) ==
                  DcpColorStatus::Ok);
            CHECK_MATRIX(out, kC1, 0.0);
        }
    }
    // Degenerate finite xy is harmless when only one matrix exists.
    CHECK(findXyztoCamera(single, {1.5, 0.0}, 0, 0.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);

    // Dual matrix, temperatures 2850 -> 6500.
    const DcpMetadata dual = dualMetadata(kC1, kC2);
    const double mix_4000 =
        (1.0 / 4000.0 - 1.0 / 6500.0) / (1.0 / 2850.0 - 1.0 / 6500.0);
    CHECK_NEAR(mix_4000, 0.48801369863013699, 1e-14);
    const Matrix expected_4000 = ref::mix(kC1, mix_4000, kC2, 1.0 - mix_4000);

    out = sentinelMatrix();
    CHECK(findXyztoCamera(dual, some_xy, 0, 2000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    CHECK(findXyztoCamera(dual, some_xy, 0, 2850.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    CHECK(findXyztoCamera(dual, some_xy, 0, 6500.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    CHECK(findXyztoCamera(dual, some_xy, 0, 9000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);

    CHECK(findXyztoCamera(dual, some_xy, 0, 4000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, expected_4000, 1e-12);
    CHECK_REL(out[0][0], 0.70128082191780816, 1e-12); // locked 0.6722*mix + 0.729*(1-mix)
    CHECK(!matricesEqual(out, kC1) && !matricesEqual(out, kC2));
    // preferred 1 and 2 force an endpoint even in the middle of the range.
    CHECK(findXyztoCamera(dual, some_xy, 1, 4000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    CHECK(findXyztoCamera(dual, some_xy, 2, 4000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    // Other preferred values behave as automatic (ART only special-cases 1/2).
    for (int preferred : {-1, 0, 3, 42}) {
        CHECK(findXyztoCamera(dual, some_xy, preferred, 4000.0, out) ==
              DcpColorStatus::Ok);
        CHECK_MATRIX(out, expected_4000, 1e-12);
    }

    // Reversed stored temperatures (6500 -> 2850): lower temperature still
    // selects ColorMatrix1.
    DcpMetadata rev = dualMetadata(kC1, kC2);
    rev.temperature_1 = 6500.0;
    rev.temperature_2 = 2850.0;
    const double rev_mix_4000 =
        (1.0 / 4000.0 - 1.0 / 2850.0) / (1.0 / 6500.0 - 1.0 / 2850.0);
    CHECK_NEAR(rev_mix_4000, 0.5119863013698629, 1e-14);
    CHECK(findXyztoCamera(rev, some_xy, 0, 2000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    CHECK(findXyztoCamera(rev, some_xy, 0, 9000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    CHECK(findXyztoCamera(rev, some_xy, 0, 4000.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, ref::mix(kC1, rev_mix_4000, kC2, 1.0 - rev_mix_4000),
                 1e-12);

    // Automatic path (wbtemp <= 0): temperature is derived from white_xy with
    // the DNG reference helper. Table row 15 chromaticity is 4444.4444K.
    const XY xy_4444 = {0.36276075456632401, 0.36496212751328033};
    const double temp_4444 = xyCoordToTemperature(xy_4444);
    CHECK_REL(temp_4444, 4444.4444444444443, 1e-12);
    const double auto_mix =
        (1.0 / temp_4444 - 1.0 / 6500.0) / (1.0 / 2850.0 - 1.0 / 6500.0);
    CHECK_NEAR(auto_mix, 0.36113013698630136, 1e-12);
    for (double wbtemp : {0.0, -1.0, -123.0}) {
        CHECK(findXyztoCamera(dual, xy_4444, 0, wbtemp, out) ==
              DcpColorStatus::Ok);
        CHECK_MATRIX(out, ref::mix(kC1, auto_mix, kC2, 1.0 - auto_mix), 1e-12);
        CHECK_REL(out[0][0], 0.70848780821917812, 1e-12);
    }
    // A positive wbtemp takes precedence over white_xy.
    CHECK(findXyztoCamera(dual, xy_4444, 0, 6500.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    CHECK(findXyztoCamera(dual, xy_4444, 0, 2850.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    // preferred 1/2 ignore the temperature entirely in automatic xy terms too.
    CHECK(findXyztoCamera(dual, xy_4444, 1, 0.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    CHECK(findXyztoCamera(dual, xy_4444, 2, 0.0, out) == DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);

    // Second illuminant gating (ART short(-1) sentinel 0xFFFF etc.).
    // 0xFFFF: ColorMatrix2 inactive despite tag 50722 and differing temps.
    DcpMetadata sentinel_md = dualMetadata(kC1, kC2, 0xFFFFu);
    for (int preferred : {0, 1, 2}) {
        for (double wbtemp : {2000.0, 4000.0, 9000.0}) {
            CHECK(findXyztoCamera(sentinel_md, some_xy, preferred, wbtemp,
                                  out) == DcpColorStatus::Ok);
            CHECK_MATRIX(out, kC1, 0.0);
        }
    }
    // Other raw SHORT values (including 0, 32768, 65534) are active.
    for (std::uint16_t illuminant : {std::uint16_t(0), std::uint16_t(32768),
                                     std::uint16_t(65534)}) {
        const DcpMetadata active = dualMetadata(kC1, kC2, illuminant);
        CHECK(findXyztoCamera(active, some_xy, 0, 9000.0, out) ==
              DcpColorStatus::Ok);
        CHECK_MATRIX(out, kC2, 0.0);
        CHECK(findXyztoCamera(active, some_xy, 0, 4000.0, out) ==
              DcpColorStatus::Ok);
        CHECK_MATRIX(out, expected_4000, 1e-12);
    }
    // Tag 50779 absent but ColorMatrix2 present: matrix 2 is ignored.
    DcpMetadata no_illum2 = singleMetadata(kC1);
    no_illum2.color_matrix_2 = asDcpMatrix(kC2);
    for (int preferred : {0, 1, 2}) {
        CHECK(findXyztoCamera(no_illum2, some_xy, preferred, 4000.0, out) ==
              DcpColorStatus::Ok);
        CHECK_MATRIX(out, kC1, 0.0);
    }
    // Active second illuminant without tag 50722: ColorMatrix1 fallback.
    DcpMetadata fallback2 = singleMetadata(kC1);
    fallback2.calibration_illuminant_2 = std::uint16_t(21);
    CHECK(findXyztoCamera(fallback2, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    // Both active matrices are the same ColorMatrix1, so the automatic mix
    // is numerically ColorMatrix1 but not bit-identical.
    CHECK_MATRIX(out, kC1, 1e-14);
    CHECK(findXyztoCamera(fallback2, some_xy, 2, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);

    // will_interpolate is metadata metadata only: findXyztoCamera ignores it.
    DcpMetadata will_false = dual;
    will_false.will_interpolate = false;
    CHECK(findXyztoCamera(will_false, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, expected_4000, 1e-12);
    DcpMetadata will_true = single;
    will_true.will_interpolate = true;
    CHECK(findXyztoCamera(will_true, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);

    // Error paths: out must stay untouched.
    out = sentinelMatrix();
    DcpMetadata empty;
    CHECK(findXyztoCamera(empty, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::NoColorMatrix);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(empty, some_xy, 2, 4000.0, out) ==
          DcpColorStatus::NoColorMatrix);
    CHECK(matricesEqual(out, sentinel));

    DcpMetadata zero_cm1 = single;
    zero_cm1.color_matrix_1 = DcpMatrix3{};
    CHECK(findXyztoCamera(zero_cm1, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::NoColorMatrix);
    CHECK(matricesEqual(out, sentinel));

    DcpMetadata nan_cm1 = single;
    nan_cm1.color_matrix_1.values[4] = kNaN;
    CHECK(findXyztoCamera(nan_cm1, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    DcpMetadata inf_cm1 = single;
    inf_cm1.color_matrix_1.values[0] = kInf;
    CHECK(findXyztoCamera(inf_cm1, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));

    // Active ColorMatrix2 is validated only when it is actually used:
    // preferred 1 drops it before validation; the 0xFFFF sentinel ignores it.
    DcpMetadata bad_cm2 = dual;
    bad_cm2.color_matrix_2->values[0] = kNaN;
    CHECK(findXyztoCamera(bad_cm2, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(bad_cm2, some_xy, 2, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(bad_cm2, some_xy, 1, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    DcpMetadata bad_cm2_sentinel = bad_cm2;
    bad_cm2_sentinel.calibration_illuminant_2 = std::uint16_t(0xFFFF);
    CHECK(findXyztoCamera(bad_cm2_sentinel, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);

    // Non-finite white_xy / wbtemp.
    out = sentinelMatrix();
    CHECK(findXyztoCamera(dual, XY{kNaN, 0.3585}, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(dual, {0.3457, kInf}, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(dual, some_xy, 0, kNaN, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(dual, some_xy, 0, kInf, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    // Even with one matrix, non-finite white_xy/wbtemp are rejected by this
    // API contract.
    CHECK(findXyztoCamera(single, XY{kNaN, 0.3585}, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(single, some_xy, 0, kNaN, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(matricesEqual(out, sentinel));

    // Failed automatic xy -> temperature conversion: denormalised 1.5-x+6y=0.
    out = sentinelMatrix();
    CHECK(findXyztoCamera(dual, {1.5, 0.0}, 0, 0.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(dual, {3.0, 0.25}, 0, -1.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));

    // Invalid illuminant temperatures: only when the dual mix is required.
    DcpMetadata bad_temp = dual;
    bad_temp.temperature_2 = kNaN;
    CHECK(findXyztoCamera(bad_temp, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));
    CHECK(findXyztoCamera(bad_temp, some_xy, 1, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    DcpMetadata neg_temp = dual;
    neg_temp.temperature_2 = -5.0;
    out = sentinelMatrix();
    CHECK(findXyztoCamera(neg_temp, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));
    DcpMetadata inf_temp = dual;
    inf_temp.temperature_1 = kInf;
    CHECK(findXyztoCamera(inf_temp, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));
    // temperature_1 == NaN is harmless for a single-matrix profile.
    DcpMetadata single_bad_temp = single;
    single_bad_temp.temperature_1 = kNaN;
    CHECK(findXyztoCamera(single_bad_temp, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);

    // ART's NaN mix case: temperature_2 == 0, 0 < wbtemp < temperature_1
    // produces (-kInf)/(-kInf). Report InvalidInterpolation instead.
    DcpMetadata zero_t2 = dual;
    zero_t2.temperature_1 = 6500.0;
    zero_t2.temperature_2 = 0.0;
    out = sentinelMatrix();
    CHECK(findXyztoCamera(zero_t2, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(matricesEqual(out, sentinel));
    // Outside that window the ART branch is finite: wbtemp >= t1 -> matrix 1;
    // wbtemp <= t2 -> matrix 0.
    CHECK(findXyztoCamera(zero_t2, some_xy, 0, 7000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC1, 0.0);
    // wbtemp == 0 triggers xy->temperature; for some_xy it is ~5000.7K, which
    // is also inside the NaN window for t1=6500, t2=0.
    CHECK(findXyztoCamera(zero_t2, some_xy, 0, 0.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    // The failed call left the previous kC1 result untouched.
    CHECK_MATRIX(out, kC1, 0.0);

    // temperature_1 == 0 (unknown) is accepted: for t2 > 0 and 0 < wbtemp < t2
    // ART's mix is 0, selecting matrix 2.
    DcpMetadata zero_t1 = dual;
    zero_t1.temperature_1 = 0.0;
    zero_t1.temperature_2 = 6500.0;
    CHECK(findXyztoCamera(zero_t1, some_xy, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    CHECK(findXyztoCamera(zero_t1, some_xy, 0, 7000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
    CHECK(findXyztoCamera(zero_t1, some_xy, 0, 1.0, out) ==
          DcpColorStatus::Ok);
    CHECK_MATRIX(out, kC2, 0.0);
}

// ---------------------------------------------------------------------------
// neutralToXy
// ---------------------------------------------------------------------------

void testNeutralToXy()
{
    XY out = {11.0, 22.0};
    const XY sentinel = out;

    // Identity colour matrix: a single pass gives xyzToXy(neutral).
    const DcpMetadata identity_md = singleMetadata(kIdentity);
    CHECK(neutralToXy(identity_md, {0.2, 0.3, 0.5}, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_NEAR(out[0], 0.2, 1e-15);
    CHECK_NEAR(out[1], 0.3, 1e-15);
    CHECK(neutralToXy(identity_md, {0.96422, 1.0, 0.82521}, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_NEAR(out[0], 0.96422 / 2.78943, 1e-15);
    CHECK_NEAR(out[1], 1.0 / 2.78943, 1e-15);
    // Zero neutral -> xyzToXy fallback D50, which equals the starting point.
    CHECK(neutralToXy(identity_md, {0.0, 0.0, 0.0}, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_XY(out, (XY{0.3457, 0.3585}), 0.0);

    // Single ColorMatrix1: fixed point is xyzToXy(inverse(C1) * neutral).
    // ref::neutral gives the normalised camera neutral for the WB/pre_mul path.
    const Triple neutral = ref::neutral(kWbMultipliers, kPreMul, kCamWb);
    CHECK_TRIPLE(neutral, kNeutralLocked, 1e-12);
    const DcpMetadata single = singleMetadata(kC1);
    const XY single_expected = ref::xyzToXy(
        ref::multiply(ref::inverse(kC1), neutral));
    CHECK(neutralToXy(single, neutral, 0, 4000.0, out) == DcpColorStatus::Ok);
    CHECK_XY(out, single_expected, 1e-12);
    CHECK_XY(out, kSingleWhiteXyLocked, 1e-12);

    // Dual illuminant: automatic temperature interpolation changes the fixed
    // point smoothly between the two endpoint white points.
    const DcpMetadata dual = dualMetadata(kC1, kC2);
    XY at_2850{}, at_4000{}, at_6500{};
    CHECK(neutralToXy(dual, neutral, 0, 2850.0, at_2850) == DcpColorStatus::Ok);
    CHECK(neutralToXy(dual, neutral, 0, 4000.0, at_4000) == DcpColorStatus::Ok);
    CHECK(neutralToXy(dual, neutral, 0, 6500.0, at_6500) == DcpColorStatus::Ok);
    CHECK_XY(at_2850, single_expected, 1e-12);
    CHECK_XY(at_6500, kDual6500WhiteXyLocked, 1e-12);
    CHECK_XY(at_4000, kDual4000WhiteXyLocked, 1e-12);
    CHECK_XY(at_4000, ref::neutralToXy(dual, neutral, 0, 4000.0), 1e-10);
    CHECK(at_2850[0] > at_4000[0] && at_4000[0] > at_6500[0]);
    CHECK(at_2850[1] < at_4000[1] && at_4000[1] < at_6500[1]);
    // Endpoint beyond each side equals the closest endpoint.
    XY beyond_lo{}, beyond_hi{};
    CHECK(neutralToXy(dual, neutral, 0, 1000.0, beyond_lo) == DcpColorStatus::Ok);
    CHECK(neutralToXy(dual, neutral, 0, 20000.0, beyond_hi) == DcpColorStatus::Ok);
    CHECK_XY(beyond_lo, at_2850, 1e-15);
    CHECK_XY(beyond_hi, at_6500, 1e-15);
    // C2-only fixed point equals xyzToXy(inverse(C2) * neutral).
    const XY c2_expected =
        ref::xyzToXy(ref::multiply(ref::inverse(kC2), neutral));
    CHECK_XY(at_6500, c2_expected, 1e-12);

    // preferred 1 / 2 select the matching single-matrix fixed point.
    XY preferred1{}, preferred2{};
    CHECK(neutralToXy(dual, neutral, 1, 4000.0, preferred1) ==
          DcpColorStatus::Ok);
    CHECK(neutralToXy(dual, neutral, 2, 4000.0, preferred2) ==
          DcpColorStatus::Ok);
    CHECK_XY(preferred1, at_2850, 1e-12);
    CHECK_XY(preferred2, at_6500, 1e-12);
    CHECK(!xysEqual(preferred1, preferred2));

    // Reversed temperature order and the automatic xy-derived temperature
    // path (wbtemp <= 0) against the independent iterative reference.
    DcpMetadata rev = dualMetadata(kC1, kC2);
    rev.temperature_1 = 6500.0;
    rev.temperature_2 = 2850.0;
    XY rev_4000{};
    CHECK(neutralToXy(rev, neutral, 0, 4000.0, rev_4000) == DcpColorStatus::Ok);
    CHECK_XY(rev_4000, kRev4000WhiteXyLocked, 1e-12);
    CHECK_XY(rev_4000, ref::neutralToXy(rev, neutral, 0, 4000.0), 1e-10);
    XY rev_2000{}, rev_9000{};
    CHECK(neutralToXy(rev, neutral, 0, 2000.0, rev_2000) == DcpColorStatus::Ok);
    CHECK(neutralToXy(rev, neutral, 0, 9000.0, rev_9000) == DcpColorStatus::Ok);
    CHECK_XY(rev_2000, at_6500, 1e-12);
    CHECK_XY(rev_9000, at_2850, 1e-12);

    for (double wbtemp : {0.0, -1.0}) {
        XY auto_xy{};
        CHECK(neutralToXy(dual, neutral, 0, wbtemp, auto_xy) ==
              DcpColorStatus::Ok);
        CHECK_XY(auto_xy, ref::neutralToXy(dual, neutral, 0, wbtemp), 1e-10);
        CHECK_XY(auto_xy, kSingleWhiteXyLocked, 1e-10);
        XY auto_rev{};
        CHECK(neutralToXy(rev, neutral, 0, wbtemp, auto_rev) ==
              DcpColorStatus::Ok);
        CHECK_XY(auto_rev, ref::neutralToXy(rev, neutral, 0, wbtemp), 1e-10);
        CHECK_XY(auto_rev, kDual6500WhiteXyLocked, 1e-10);
    }

    // Single-matrix profiles ignore temperature fields entirely.
    DcpMetadata single_bad_temps = single;
    single_bad_temps.temperature_1 = kNaN;
    single_bad_temps.temperature_2 = -123.0;
    CHECK(neutralToXy(single_bad_temps, neutral, 0, 4000.0, out) ==
          DcpColorStatus::Ok);
    CHECK_XY(out, single_expected, 1e-12);

    // Error cases leave out untouched.
    out = sentinel;
    DcpMetadata empty;
    CHECK(neutralToXy(empty, neutral, 0, 4000.0, out) ==
          DcpColorStatus::NoColorMatrix);
    CHECK(xysEqual(out, sentinel));
    CHECK(neutralToXy(dual, Triple{kNaN, 0.3, 0.5}, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));
    CHECK(neutralToXy(dual, {0.3, 0.5, kInf}, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));
    CHECK(neutralToXy(dual, neutral, 0, kNaN, out) == DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));
    CHECK(neutralToXy(dual, neutral, 0, kInf, out) == DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));

    // Finite non-zero but singular ColorMatrix1: findXyztoCamera returns it
    // (single matrix, no interpolation), the inversion inside the loop fails.
    const Matrix singular_cm1 = {{{1.0, 0.0, 0.0},
                                  {2.0, 0.0, 0.0},
                                  {0.0, 0.0, 1.0}}};
    const DcpMetadata singular_md = singleMetadata(singular_cm1);
    CHECK(neutralToXy(singular_md, neutral, 0, 4000.0, out) ==
          DcpColorStatus::SingularMatrix);
    CHECK(xysEqual(out, sentinel));

    // Dual-matrix interpolation errors propagate from findXyztoCamera.
    DcpMetadata bad_temps = dual;
    bad_temps.temperature_2 = kNaN;
    CHECK(neutralToXy(bad_temps, neutral, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(xysEqual(out, sentinel));
    DcpMetadata neg_temps = dual;
    neg_temps.temperature_1 = -1.0;
    CHECK(neutralToXy(neg_temps, neutral, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInterpolation);
    CHECK(xysEqual(out, sentinel));
    DcpMetadata bad_cm2 = dual;
    bad_cm2.color_matrix_2->values[3] = kInf;
    CHECK(neutralToXy(bad_cm2, neutral, 0, 4000.0, out) ==
          DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));

    // F2 regression: a finite but huge neutral whose inverse(camera) * neutral
    // product overflows to inf/NaN must be rejected as InvalidInput. It must
    // not fall through xyzToXy's non-finite -> D50 guard and return Ok/D50
    // (the starting point is D50, so that would look like immediate
    // convergence). For kC1 the inverse row sums are about 1.83, 1.17, 1.61,
    // so DBL_MAX * (1,1,1) overflows every component.
    const double dbl_max = std::numeric_limits<double>::max();
    out = sentinel;
    CHECK(neutralToXy(single, Triple{dbl_max, dbl_max, dbl_max}, 0, 4000.0,
                      out) == DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));
    // Mixed signs overflow to a mix of +inf/-inf (and NaN if summed); also
    // rejected without touching out.
    CHECK(neutralToXy(single, Triple{dbl_max, -dbl_max, dbl_max}, 0, 4000.0,
                      out) == DcpColorStatus::InvalidInput);
    CHECK(xysEqual(out, sentinel));
}

// ---------------------------------------------------------------------------
// makeXyzCam
// ---------------------------------------------------------------------------

void checkMakeSuccess(const char* label, const DcpMetadata& md,
                      const DcpWhiteBalance& w, const Triple& pre_mul,
                      const Matrix& cam_wb_matrix, int preferred, bool use_fwd,
                      const Matrix& expected_locked_or_ref, double rel,
                      bool check_locked, int line)
{
    DcpXyzCamResult result = sentinelResult();
    const DcpColorStatus status = makeXyzCam(md, w, pre_mul, cam_wb_matrix,
                                            preferred, use_fwd, result);
    ++g_checks;
    if (status != DcpColorStatus::Ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: makeXyzCam(%s) returned %s\n",
                     __FILE__, line, label, dcpColorStatusMessage(status));
        return;
    }
    if (!matrixFinite(result.camera_to_xyz) ||
        !std::isfinite(result.white_xy[0]) ||
        !std::isfinite(result.white_xy[1]) || !tripleFinite(result.neutral)) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: makeXyzCam(%s) returned non-finite output\n",
                     __FILE__, line, label);
        return;
    }
    // Compare with locked values (tight) and with the independent reference
    // (slightly looser because of its different inverse arithmetic order).
    if (check_locked) {
        checkMatrix(line, label, result.camera_to_xyz,
                    expected_locked_or_ref, rel);
    } else {
        checkMatrix(line, label, result.camera_to_xyz, expected_locked_or_ref,
                    rel);
    }

    // Invariant: camera_to_xyz * (1,1,1) == xyz_sRGB * (1,1,1), ART's D50
    // sRGB white (row normalisation in makeXyzCam).
    const Triple mapped_white =
        multiply3x3v3(result.camera_to_xyz, Triple{1.0, 1.0, 1.0});
    const Triple s_white =
        multiply3x3v3(asMatrix(xyz_sRGB), Triple{1.0, 1.0, 1.0});
    for (int i = 0; i < 3; ++i) {
        CHECK_NEAR(mapped_white[i], s_white[i], 1e-12);
    }

    // Intermediates must agree with the public helpers for the same inputs.
    Triple expected_neutral{};
    CHECK(computeCameraNeutral(w, pre_mul, cam_wb_matrix, expected_neutral) ==
          DcpColorStatus::Ok);
    CHECK_TRIPLE(result.neutral, expected_neutral, 0.0);
    CHECK(std::max({result.neutral[0], result.neutral[1], result.neutral[2]}) ==
          1.0);
    XY expected_xy{};
    CHECK(neutralToXy(md, expected_neutral, preferred, w.temperature,
                      expected_xy) == DcpColorStatus::Ok);
    CHECK_XY(result.white_xy, expected_xy, 0.0);
}

// Variant of checkMakeSuccess for comparisons against another makeXyzCam
// result (endpoint equality tests) plus the D50-white row-sum invariant.
void checkMakeEquals(const char* label, const DcpMetadata& md,
                     const DcpWhiteBalance& w, const Triple& pre_mul,
                     const Matrix& cam_wb_matrix, int preferred, bool use_fwd,
                     const Matrix& expected, double rel, int line)
{
    DcpXyzCamResult result = sentinelResult();
    const DcpColorStatus status = makeXyzCam(md, w, pre_mul, cam_wb_matrix,
                                            preferred, use_fwd, result);
    ++g_checks;
    if (status != DcpColorStatus::Ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: makeXyzCam(%s) returned %s\n",
                     __FILE__, line, label, dcpColorStatusMessage(status));
        return;
    }
    checkMatrix(line, label, result.camera_to_xyz, expected, rel);
}

void checkMakeFailure(const char* label, const DcpMetadata& md,
                      const DcpWhiteBalance& w, const Triple& pre_mul,
                      const Matrix& cam_wb_matrix, int preferred, bool use_fwd,
                      DcpColorStatus expected_status, int line)
{
    DcpXyzCamResult result = sentinelResult();
    const DcpXyzCamResult before = result;
    const DcpColorStatus status = makeXyzCam(md, w, pre_mul, cam_wb_matrix,
                                            preferred, use_fwd, result);
    ++g_checks;
    if (status != expected_status) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: makeXyzCam(%s) status = %d (%s), expected "
                     "%d (%s)\n",
                     __FILE__, line, label, static_cast<int>(status),
                     dcpColorStatusMessage(status), static_cast<int>(expected_status),
                     dcpColorStatusMessage(expected_status));
    }
    ++g_checks;
    if (!resultsEqual(result, before)) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: makeXyzCam(%s) modified out on failure\n",
                     __FILE__, line, label);
    }
}

#define CHECK_MAKE_OK(label, md, w, pre, camwb, preferred, use_fwd, expected, rel) \
    checkMakeSuccess(label, md, w, pre, camwb, preferred, use_fwd, expected,    \
                     rel, true, __LINE__)
#define CHECK_MAKE_REF(label, md, w, pre, camwb, preferred, use_fwd, expected, rel) \
    checkMakeSuccess(label, md, w, pre, camwb, preferred, use_fwd, expected,    \
                     rel, false, __LINE__)
#define CHECK_MAKE_EQUALS(label, md, w, pre, camwb, preferred, use_fwd, expected, rel) \
    checkMakeEquals(label, md, w, pre, camwb, preferred, use_fwd, expected, rel, __LINE__)
#define CHECK_MAKE_FAIL(label, md, w, pre, camwb, preferred, use_fwd, expected) \
    checkMakeFailure(label, md, w, pre, camwb, preferred, use_fwd, expected, __LINE__)

void testMakeXyzCam()
{
    const DcpWhiteBalance w4000 = wb(4000.0);
    const DcpMetadata single = singleMetadata(kC1);
    const DcpMetadata dual = dualMetadata(kC1, kC2);
    const DcpMetadata dual_c2_only = singleMetadata(kC2);

    // --- Single ColorMatrix1, no forward matrix ---------------------------
    // Locked values from the independent Python reference and the test's
    // independent C++ reference.
    CHECK_MAKE_OK("single color 4000", single, w4000, kPreMul, kCamWb, 0,
                  false, kSingleResultLocked, 1e-12);
    {
        DcpXyzCamResult result = sentinelResult();
        CHECK(makeXyzCam(single, w4000, kPreMul, kCamWb, 0, false, result) ==
              DcpColorStatus::Ok);
        CHECK_XY(result.white_xy, kSingleWhiteXyLocked, 1e-12);
        CHECK_TRIPLE(result.neutral, kNeutralLocked, 1e-12);
        CHECK_MAKE_REF("single color 4000 ref", single, w4000, kPreMul, kCamWb,
                       0, false,
                       ref::makeXyzCam(single, kWbMultipliers, 4000.0, kPreMul,
                                       kCamWb, 0, false),
                       1e-10);
    }
    // Temperature is irrelevant with one matrix and no forward matrix.
    CHECK_MAKE_EQUALS("single temp ignored", single, wb(20000.0), kPreMul,
                      kCamWb, 0, false, kSingleResultLocked, 1e-12);
    CHECK_MAKE_EQUALS("single pref ignored", single, w4000, kPreMul, kCamWb, 2,
                      false, kSingleResultLocked, 1e-12);
    // metadata.will_interpolate must not change the computation.
    {
        DcpMetadata md = single;
        md.will_interpolate = true;
        CHECK_MAKE_EQUALS("single will_interpolate=true", md, w4000, kPreMul,
                          kCamWb, 0, false, kSingleResultLocked, 1e-12);
    }

    // --- Dual ColourMatrix1/2 automatic interpolation ---------------------
    CHECK_MAKE_EQUALS("dual 2000 == C1", dual, wb(2000.0), kPreMul, kCamWb, 0,
                      false, kSingleResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual 2850 == C1", dual, wb(2850.0), kPreMul, kCamWb, 0,
                      false, kSingleResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual 9000 == C2", dual, wb(9000.0), kPreMul, kCamWb, 0,
                      false, kDual6500ResultLocked, 1e-13);
    CHECK_MAKE_OK("dual 6500 == C2", dual, wb(6500.0), kPreMul, kCamWb, 0,
                  false, kDual6500ResultLocked, 1e-12);
    CHECK_MAKE_OK("dual 4000 auto", dual, w4000, kPreMul, kCamWb, 0, false,
                  kDual4000ResultLocked, 1e-12);
    CHECK_MAKE_REF("dual 4000 auto ref", dual, w4000, kPreMul, kCamWb, 0,
                   false,
                   ref::makeXyzCam(dual, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 0, false),
                   1e-10);
    // A dual-matrix profile with will_interpolate=false still interpolates:
    // unlike ART's rendering heuristic, makeXyzCam never reads the flag.
    {
        DcpMetadata md = dual;
        md.will_interpolate = false;
        CHECK_MAKE_EQUALS("dual will_interpolate=false", md, w4000, kPreMul,
                          kCamWb, 0, false, kDual4000ResultLocked, 1e-12);
    }
    // Intermediate temperature differs from both endpoint results. (The
    // fixed-point white xy and mapWhiteMatrix make the final matrix a
    // nonlinear function of the endpoint results, so it is checked against
    // the independent reference instead of a convex combination.)
    {
        DcpXyzCamResult mid{}, lo{}, hi{};
        CHECK(makeXyzCam(dual, w4000, kPreMul, kCamWb, 0, false, mid) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(dual, wb(2850.0), kPreMul, kCamWb, 0, false, lo) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(dual, wb(6500.0), kPreMul, kCamWb, 0, false, hi) ==
              DcpColorStatus::Ok);
        CHECK(!matricesEqual(mid.camera_to_xyz, lo.camera_to_xyz));
        CHECK(!matricesEqual(mid.camera_to_xyz, hi.camera_to_xyz));
    }
    // Locked intermediate white points (same as neutralToXy results).
    {
        DcpXyzCamResult mid{};
        CHECK(makeXyzCam(dual, w4000, kPreMul, kCamWb, 0, false, mid) ==
              DcpColorStatus::Ok);
        CHECK_XY(mid.white_xy, kDual4000WhiteXyLocked, 1e-12);
    }

    // preferred illuminant 1 / 2 and out-of-range values (automatic).
    CHECK_MAKE_EQUALS("dual pref1", dual, w4000, kPreMul, kCamWb, 1, false,
                      kSingleResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual pref2", dual, w4000, kPreMul, kCamWb, 2, false,
                      kDual6500ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual pref3 auto", dual, w4000, kPreMul, kCamWb, 3, false,
                      kDual4000ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual pref-1 auto", dual, w4000, kPreMul, kCamWb, -1,
                      false, kDual4000ResultLocked, 1e-13);

    // --- Reversed temperature order ---------------------------------------
    DcpMetadata rev = dual;
    rev.temperature_1 = 6500.0;
    rev.temperature_2 = 2850.0;
    CHECK_MAKE_OK("dual reversed 4000", rev, w4000, kPreMul, kCamWb, 0, false,
                  kRev4000ResultLocked, 1e-12);
    CHECK_MAKE_REF("dual reversed 4000 ref", rev, w4000, kPreMul, kCamWb, 0,
                   false,
                   ref::makeXyzCam(rev, kWbMultipliers, 4000.0, kPreMul, kCamWb,
                                   0, false),
                   1e-10);
    CHECK_MAKE_EQUALS("dual reversed 2000 == C2", rev, wb(2000.0), kPreMul,
                      kCamWb, 0, false, kDual6500ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("dual reversed 9000 == C1", rev, wb(9000.0), kPreMul,
                      kCamWb, 0, false, kSingleResultLocked, 1e-13);

    // --- Forward-matrix paths ---------------------------------------------
    // ForwardMatrix1 only (one colour matrix): forward path is always chosen
    // when use_forward_matrix=true, for every preferred value.
    const DcpMetadata fwd_single =
        withForward1(single, kF1); // cm1=C1, fwd1=F1, no illuminant 2
    CHECK_MAKE_OK("forward single 4000", fwd_single, w4000, kPreMul, kCamWb, 0,
                  true, kFwd2850ResultLocked, 1e-12);
    CHECK_MAKE_REF("forward single 4000 ref", fwd_single, w4000, kPreMul,
                   kCamWb, 0, true,
                   ref::makeXyzCam(fwd_single, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 0, true),
                   1e-10);
    for (int preferred : {0, 1, 2, 7}) {
        CHECK_MAKE_EQUALS("forward single preferred", fwd_single, w4000,
                          kPreMul, kCamWb, preferred, true,
                          kFwd2850ResultLocked, 1e-12);
    }
    // use_forward_matrix=false falls back to the ColorMatrix path.
    CHECK_MAKE_EQUALS("forward single disabled", fwd_single, w4000, kPreMul,
                      kCamWb, 0, false, kSingleResultLocked, 1e-12);
    {
        DcpXyzCamResult fwd_result{}, col_result{};
        CHECK(makeXyzCam(fwd_single, w4000, kPreMul, kCamWb, 0, true,
                         fwd_result) == DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd_single, w4000, kPreMul, kCamWb, 0, false,
                         col_result) == DcpColorStatus::Ok);
        CHECK(maxAbsDiff(fwd_result.camera_to_xyz, col_result.camera_to_xyz) >
              0.01);
    }

    // Both forward matrices + dual colour matrices.
    const DcpMetadata fwd_dual = withForward(dual, kF1, kF2);
    CHECK_MAKE_OK("forward dual 4000", fwd_dual, w4000, kPreMul, kCamWb, 0,
                  true, kFwd4000ResultLocked, 1e-12);
    CHECK_MAKE_REF("forward dual 4000 ref", fwd_dual, w4000, kPreMul, kCamWb,
                   0, true,
                   ref::makeXyzCam(fwd_dual, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 0, true),
                   1e-10);
    CHECK_MAKE_OK("forward dual 2850", fwd_dual, wb(2850.0), kPreMul, kCamWb,
                  0, true, kFwd2850ResultLocked, 1e-12);
    CHECK_MAKE_OK("forward dual 6500", fwd_dual, wb(6500.0), kPreMul, kCamWb,
                  0, true, kFwd6500ResultLocked, 1e-12);
    CHECK_MAKE_EQUALS("forward dual 2000 == 2850", fwd_dual, wb(2000.0),
                      kPreMul, kCamWb, 0, true, kFwd2850ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("forward dual 9000 == 6500", fwd_dual, wb(9000.0),
                      kPreMul, kCamWb, 0, true, kFwd6500ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("forward dual pref1", fwd_dual, w4000, kPreMul, kCamWb,
                      1, true, kFwd2850ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("forward dual pref2", fwd_dual, w4000, kPreMul, kCamWb,
                      2, true, kFwd6500ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("forward dual pref3 == auto", fwd_dual, w4000, kPreMul,
                      kCamWb, 3, true, kFwd4000ResultLocked, 1e-13);
    // Turning the forward path off gives the colour-matrix result.
    CHECK_MAKE_EQUALS("forward dual disabled", fwd_dual, w4000, kPreMul,
                      kCamWb, 0, false, kDual4000ResultLocked, 1e-12);
    {
        DcpXyzCamResult a{}, b{};
        CHECK(makeXyzCam(fwd_dual, w4000, kPreMul, kCamWb, 0, true, a) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd_dual, w4000, kPreMul, kCamWb, 0, false, b) ==
              DcpColorStatus::Ok);
        CHECK(maxAbsDiff(a.camera_to_xyz, b.camera_to_xyz) > 0.01);
        // Independent reference with forward disabled.
        checkMatrix(__LINE__, "forward dual disabled ref", b.camera_to_xyz,
                    ref::makeXyzCam(fwd_dual, kWbMultipliers, 4000.0, kPreMul,
                                    kCamWb, 0, false),
                    1e-10);
    }
    // Intermediate forward matrix is a convex mix of the F1/F2 endpoint
    // results (the colour-matrix interpolation uses the same weight).
    {
        DcpXyzCamResult mid{}, lo{}, hi{};
        CHECK(makeXyzCam(fwd_dual, w4000, kPreMul, kCamWb, 0, true, mid) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd_dual, wb(2850.0), kPreMul, kCamWb, 0, true, lo) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd_dual, wb(6500.0), kPreMul, kCamWb, 0, true, hi) ==
              DcpColorStatus::Ok);
        CHECK(!matricesEqual(mid.camera_to_xyz, lo.camera_to_xyz));
        CHECK(!matricesEqual(mid.camera_to_xyz, hi.camera_to_xyz));
        CHECK(maxAbsDiff(mid.camera_to_xyz, kFwd4000ResultLocked) < 1e-12);
    }

    // --- ForwardMatrix only on one side (preferred filtering asymmetry) ----
    // Only F1 present in a dual-colour profile: with preferred=2, F2 is absent
    // so F1 survives while the colour matrix switches to C2.
    const DcpMetadata fwd1_only = withForward1(dual, kF1);
    CHECK_MAKE_REF("fwd1-only auto", fwd1_only, w4000, kPreMul, kCamWb, 0,
                   true,
                   ref::makeXyzCam(fwd1_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 0, true),
                   1e-10);
    CHECK_MAKE_REF("fwd1-only pref1", fwd1_only, w4000, kPreMul, kCamWb, 1,
                   true,
                   ref::makeXyzCam(fwd1_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 1, true),
                   1e-10);
    CHECK_MAKE_REF("fwd1-only pref2", fwd1_only, w4000, kPreMul, kCamWb, 2,
                   true,
                   ref::makeXyzCam(fwd1_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 2, true),
                   1e-10);
    {
        DcpXyzCamResult auto_r{}, p1{}, p2{};
        CHECK(makeXyzCam(fwd1_only, w4000, kPreMul, kCamWb, 0, true, auto_r) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd1_only, w4000, kPreMul, kCamWb, 1, true, p1) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd1_only, w4000, kPreMul, kCamWb, 2, true, p2) ==
              DcpColorStatus::Ok);
        // In the forward branch camera_white cancels in the final
        // camera_to_xyz (F * diag(1/cw) * D with D_i = cw_i * (inv(F)*d)_i),
        // so p1/p2/auto share the same F1-derived matrix while their white
        // points and colour-matrix choices differ.
        CHECK(maxAbsDiff(p2.camera_to_xyz, p1.camera_to_xyz) < 1e-12);
        CHECK(maxAbsDiff(p2.camera_to_xyz, auto_r.camera_to_xyz) < 1e-12);
        CHECK(std::fabs(p2.white_xy[0] - p1.white_xy[0]) > 1e-3);
        CHECK(std::fabs(p2.white_xy[0] - auto_r.white_xy[0]) > 1e-4);
    }
    // Only F2 present in a dual-colour profile: with preferred=1, F1 is absent
    // so F2 survives while the colour matrix stays C1.
    const DcpMetadata fwd2_only = withForward2(dual, kF2);
    CHECK_MAKE_REF("fwd2-only auto", fwd2_only, w4000, kPreMul, kCamWb, 0,
                   true,
                   ref::makeXyzCam(fwd2_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 0, true),
                   1e-10);
    CHECK_MAKE_REF("fwd2-only pref1", fwd2_only, w4000, kPreMul, kCamWb, 1,
                   true,
                   ref::makeXyzCam(fwd2_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 1, true),
                   1e-10);
    CHECK_MAKE_REF("fwd2-only pref2", fwd2_only, w4000, kPreMul, kCamWb, 2,
                   true,
                   ref::makeXyzCam(fwd2_only, kWbMultipliers, 4000.0, kPreMul,
                                   kCamWb, 2, true),
                   1e-10);
    {
        DcpXyzCamResult p1{}, p2{};
        CHECK(makeXyzCam(fwd2_only, w4000, kPreMul, kCamWb, 1, true, p1) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(fwd2_only, w4000, kPreMul, kCamWb, 2, true, p2) ==
              DcpColorStatus::Ok);
        // Both use F2 here, but preferred=1 pairs it with C1 and preferred=2
        // with C2, so their white points differ; camera_to_xyz depends only
        // on F2 because camera_white cancels in the forward branch.
        CHECK(maxAbsDiff(p1.camera_to_xyz, p2.camera_to_xyz) < 1e-12);
        CHECK(std::fabs(p1.white_xy[0] - p2.white_xy[0]) > 1e-3);
    }

    // --- Illuminant gating nuances ----------------------------------------
    // Active second illuminant but no ColorMatrix2: fallback to ColorMatrix1.
    {
        DcpMetadata md = single;
        md.color_matrix_2.reset();
        md.calibration_illuminant_2 = std::uint16_t(21);
        CHECK_MAKE_EQUALS("active illum2 without cm2 auto", md, w4000, kPreMul,
                          kCamWb, 0, false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("active illum2 without cm2 pref2", md, w4000, kPreMul,
                          kCamWb, 2, false, kSingleResultLocked, 1e-13);
    }
    // Tag 50779 absent but ColorMatrix2 and ForwardMatrix2 present: matrix 2
    // is ignored for the colour path, but forward matrices are still active
    // and both of them trigger temperature interpolation.
    {
        DcpMetadata md = withForward(single, kF1, kF2);
        md.color_matrix_2 = asDcpMatrix(kC2); // no calibration_illuminant_2
        CHECK_MAKE_EQUALS("no illum2: forward disabled", md, w4000, kPreMul,
                          kCamWb, 0, false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_REF("no illum2: both forwards auto", md, w4000, kPreMul,
                       kCamWb, 0, true,
                       ref::makeXyzCam(md, kWbMultipliers, 4000.0, kPreMul,
                                       kCamWb, 0, true),
                       1e-10);
        // The forward mix uses the temperature weight even with a single
        // colour matrix: T=2850 gives pure F1, T=6500 pure F2, and these
        // differ from each other.
        DcpXyzCamResult lo{}, hi{};
        CHECK(makeXyzCam(md, wb(2850.0), kPreMul, kCamWb, 0, true, lo) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(md, wb(6500.0), kPreMul, kCamWb, 0, true, hi) ==
              DcpColorStatus::Ok);
        CHECK(!matricesEqual(lo.camera_to_xyz, hi.camera_to_xyz));
        CHECK_XY(lo.white_xy, kSingleWhiteXyLocked, 1e-12);
        // preferred=1 clears the second forward matrix's influence (F2 is
        // dropped because F1 exists); preferred=2 drops F1 (F2 exists).
        CHECK_MAKE_EQUALS("no illum2 both fwd pref1", md, wb(6500.0), kPreMul,
                          kCamWb, 1, true, lo.camera_to_xyz, 1e-12);
        CHECK_MAKE_EQUALS("no illum2 both fwd pref2", md, wb(2850.0), kPreMul,
                          kCamWb, 2, true, hi.camera_to_xyz, 1e-12);
        // Bad temperatures only matter when a mix is actually formed.
        DcpMetadata bad_t = md;
        bad_t.temperature_1 = kNaN;
        DcpXyzCamResult r{};
        CHECK(makeXyzCam(bad_t, w4000, kPreMul, kCamWb, 0, true, r) ==
              DcpColorStatus::InvalidInterpolation);
        CHECK(makeXyzCam(bad_t, w4000, kPreMul, kCamWb, 0, false, r) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(bad_t, w4000, kPreMul, kCamWb, 1, true, r) ==
              DcpColorStatus::Ok); // only F1 remains -> no mix needed
    }
    // 0xFFFF sentinel: ColorMatrix2 inactive, but both forward matrices are
    // still present and interpolate by temperature.
    {
        DcpMetadata md = withForward(dualMetadata(kC1, kC2, 0xFFFFu), kF1, kF2);
        CHECK_MAKE_EQUALS("sentinel color path", md, w4000, kPreMul, kCamWb, 0,
                          false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("sentinel color path pref2", md, w4000, kPreMul,
                          kCamWb, 2, false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_REF("sentinel fwd auto", md, w4000, kPreMul, kCamWb, 0, true,
                       ref::makeXyzCam(md, kWbMultipliers, 4000.0, kPreMul,
                                       kCamWb, 0, true),
                       1e-10);
        DcpXyzCamResult p1{}, p2{};
        CHECK(makeXyzCam(md, w4000, kPreMul, kCamWb, 1, true, p1) ==
              DcpColorStatus::Ok);
        CHECK(makeXyzCam(md, w4000, kPreMul, kCamWb, 2, true, p2) ==
              DcpColorStatus::Ok);
        CHECK_XY(p1.white_xy, kSingleWhiteXyLocked, 1e-12);
        // preferred=2: only F2 survives (F1 dropped), colour matrix stays C1
        // because ColorMatrix2 is inactive; result differs from preferred=1.
        CHECK(!matricesEqual(p1.camera_to_xyz, p2.camera_to_xyz));
        CHECK_MATRIX(p1.camera_to_xyz, kFwd2850ResultLocked, 1e-12);
        CHECK_XY(p2.white_xy, kSingleWhiteXyLocked, 1e-12);
    }
    // Other raw SHORT values than 0xFFFF keep ColorMatrix2 active.
    for (std::uint16_t illuminant : {std::uint16_t(0), std::uint16_t(32768),
                                     std::uint16_t(65534)}) {
        const DcpMetadata md = dualMetadata(kC1, kC2, illuminant);
        CHECK_MAKE_EQUALS("active illuminant SHORT value", md, w4000, kPreMul,
                          kCamWb, 0, false, kDual4000ResultLocked, 1e-12);
    }

    // --- Default DcpWhiteBalance (temperature -1, multipliers 1) ----------
    {
        DcpWhiteBalance def;
        CHECK(def.temperature == -1.0);
        CHECK(def.multipliers[0] == 1.0 && def.multipliers[1] == 1.0 &&
              def.multipliers[2] == 1.0);
        DcpXyzCamResult result = sentinelResult();
        CHECK(makeXyzCam(dual, def, Triple{1.0, 1.0, 1.0}, kIdentity, 0, false,
                         result) == DcpColorStatus::Ok);
        // temperature -1 behaves as <= t1: first matrix, first white point.
        CHECK_MATRIX(result.camera_to_xyz,
                     ref::makeXyzCam(dual, Triple{1.0, 1.0, 1.0}, -1.0,
                                     Triple{1.0, 1.0, 1.0}, kIdentity, 0, false),
                     1e-10);
        CHECK_TRIPLE(result.neutral,
                     (Triple{0.96422001306958516, 1.0, 0.82521002358060358}),
                     1e-12);
        CHECK_XY(result.white_xy, (XY{0.41205159533524716, 0.2832070907770905}),
                 1e-10);
    }

    // --- Temperature edge cases -------------------------------------------
    // temperature_1 == 0 (unknown), temperature_2 > 0: finite mix 0 for
    // 0 < wbtemp < t2 selects ColorMatrix2.
    {
        DcpMetadata md = dual;
        md.temperature_1 = 0.0;
        md.temperature_2 = 6500.0;
        CHECK_MAKE_EQUALS("t1=0 t2=6500 mid == C2", md, w4000, kPreMul, kCamWb,
                          0, false, kDual6500ResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("t1=0 t2=6500 beyond == C2", md, wb(7000.0), kPreMul,
                          kCamWb, 0, false, kDual6500ResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("t1=0 t2=6500 below t2 == C2", md, wb(1.0), kPreMul,
                          kCamWb, 0, false, kDual6500ResultLocked, 1e-13);
    }
    // ART's NaN mix case: t1 = 6500, t2 = 0, 0 < wbtemp < t1. Outside that
    // window the branch is finite; preferred 1/2 avoid the mix altogether.
    {
        DcpMetadata md = dual;
        md.temperature_1 = 6500.0;
        md.temperature_2 = 0.0;
        CHECK_MAKE_FAIL("t2=0 NaN mix window", md, w4000, kPreMul, kCamWb, 0,
                        false, DcpColorStatus::InvalidInterpolation);
        CHECK_MAKE_EQUALS("t2=0 above t1 == C1", md, wb(7000.0), kPreMul,
                          kCamWb, 0, false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("t2=0 pref1 == C1", md, w4000, kPreMul, kCamWb, 1,
                          false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("t2=0 pref2 == C2", md, w4000, kPreMul, kCamWb, 2,
                          false, kDual6500ResultLocked, 1e-13);
    }
    // Invalid temperatures only matter when a dual mix is actually formed.
    {
        DcpMetadata single_nan_temp = single;
        single_nan_temp.temperature_1 = kNaN;
        CHECK_MAKE_EQUALS("single NaN temp ignored", single_nan_temp, w4000,
                          kPreMul, kCamWb, 0, false, kSingleResultLocked, 1e-13);

        DcpMetadata dual_nan_temp = dual;
        dual_nan_temp.temperature_1 = kNaN;
        CHECK_MAKE_FAIL("dual NaN temp auto", dual_nan_temp, w4000, kPreMul,
                        kCamWb, 0, false, DcpColorStatus::InvalidInterpolation);
        CHECK_MAKE_EQUALS("dual NaN temp pref1", dual_nan_temp, w4000, kPreMul,
                          kCamWb, 1, false, kSingleResultLocked, 1e-13);
        CHECK_MAKE_EQUALS("dual NaN temp pref2", dual_nan_temp, w4000, kPreMul,
                          kCamWb, 2, false, kDual6500ResultLocked, 1e-13);

        DcpMetadata dual_neg_temp = dual;
        dual_neg_temp.temperature_2 = -10.0;
        CHECK_MAKE_FAIL("dual negative temp auto", dual_neg_temp, w4000,
                        kPreMul, kCamWb, 0, false,
                        DcpColorStatus::InvalidInterpolation);
        DcpMetadata dual_inf_temp = dual;
        dual_inf_temp.temperature_2 = kInf;
        CHECK_MAKE_FAIL("dual kInf temp auto", dual_inf_temp, w4000, kPreMul,
                        kCamWb, 0, false, DcpColorStatus::InvalidInterpolation);
    }

    // --- Error cases: status + out untouched -------------------------------
    const DcpMetadata empty;
    CHECK_MAKE_FAIL("empty metadata", empty, w4000, kPreMul, kCamWb, 0, false,
                    DcpColorStatus::NoColorMatrix);
    CHECK_MAKE_FAIL("empty metadata pref2", empty, w4000, kPreMul, kCamWb, 2,
                    true, DcpColorStatus::NoColorMatrix);
    DcpMetadata zero_cm1 = single;
    zero_cm1.color_matrix_1 = DcpMatrix3{};
    CHECK_MAKE_FAIL("zero cm1", zero_cm1, w4000, kPreMul, kCamWb, 0, false,
                    DcpColorStatus::NoColorMatrix);
    CHECK_MAKE_FAIL("zero cm1 forward", withForward1(zero_cm1, kF1), w4000,
                    kPreMul, kCamWb, 0, true, DcpColorStatus::NoColorMatrix);

    DcpMetadata nan_cm1 = single;
    nan_cm1.color_matrix_1.values[3] = kNaN;
    CHECK_MAKE_FAIL("NaN cm1", nan_cm1, w4000, kPreMul, kCamWb, 0, false,
                    DcpColorStatus::InvalidInput);
    DcpMetadata inf_cm1 = single;
    inf_cm1.color_matrix_1.values[8] = kInf;
    CHECK_MAKE_FAIL("kInf cm1", inf_cm1, w4000, kPreMul, kCamWb, 0, false,
                    DcpColorStatus::InvalidInput);

    // Active second colour matrix with a non-finite entry: rejected when
    // auto/preferred 2 use it, ignored for preferred 1 and for the 0xFFFF
    // sentinel.
    DcpMetadata bad_cm2 = dual;
    bad_cm2.color_matrix_2->values[4] = kNaN;
    CHECK_MAKE_FAIL("bad cm2 auto", bad_cm2, w4000, kPreMul, kCamWb, 0, false,
                    DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("bad cm2 pref2", bad_cm2, w4000, kPreMul, kCamWb, 2, false,
                    DcpColorStatus::InvalidInput);
    CHECK_MAKE_EQUALS("bad cm2 pref1", bad_cm2, w4000, kPreMul, kCamWb, 1,
                      false, kSingleResultLocked, 1e-13);
    DcpMetadata bad_cm2_sentinel = bad_cm2;
    bad_cm2_sentinel.calibration_illuminant_2 = std::uint16_t(0xFFFF);
    CHECK_MAKE_EQUALS("bad cm2 sentinel", bad_cm2_sentinel, w4000, kPreMul,
                      kCamWb, 0, false, kSingleResultLocked, 1e-13);

    // Forward matrices are validated only when use_forward_matrix is true and
    // after preferred-illuminant filtering drops them.
    DcpMetadata bad_fwd1 = withForward1(single, kF1);
    bad_fwd1.forward_matrix_1->values[0] = kNaN;
    CHECK_MAKE_FAIL("bad fwd1 enabled", bad_fwd1, w4000, kPreMul, kCamWb, 0,
                    true, DcpColorStatus::InvalidInput);
    CHECK_MAKE_EQUALS("bad fwd1 disabled", bad_fwd1, w4000, kPreMul, kCamWb, 0,
                      false, kSingleResultLocked, 1e-13);
    DcpMetadata bad_fwd2 = withForward(dual, kF1, kF2);
    bad_fwd2.forward_matrix_2->values[1] = kInf;
    CHECK_MAKE_FAIL("bad fwd2 pref2", bad_fwd2, w4000, kPreMul, kCamWb, 2,
                    true, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("bad fwd2 auto", bad_fwd2, w4000, kPreMul, kCamWb, 0, true,
                    DcpColorStatus::InvalidInput);
    CHECK_MAKE_EQUALS("bad fwd2 pref1 dropped", bad_fwd2, w4000, kPreMul,
                      kCamWb, 1, true, kFwd2850ResultLocked, 1e-13);
    CHECK_MAKE_EQUALS("bad fwd2 disabled", bad_fwd2, w4000, kPreMul, kCamWb, 0,
                      false, kDual4000ResultLocked, 1e-13);

    // White-balance / pre_mul / cam_wb_matrix errors.
    const DcpMetadata fwd_single_only = withForward1(single, kF1);
    const Triple pre_zero_r = {0.0, 1.0, 1.0};
    const Triple pre_zero_g = {1.0, 0.0, 1.0};
    const Triple pre_zero_b = {1.0, 1.0, 0.0};
    const Triple pre_nan = {kNaN, 1.0, 1.0};
    const Triple pre_inf = {1.0, 1.0, kInf};
    CHECK_MAKE_FAIL("zero pre_mul R", dual, w4000, pre_zero_r, kCamWb, 0,
                    false, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("zero pre_mul G", dual, w4000, pre_zero_g, kCamWb, 0,
                    false, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("zero pre_mul B", dual, w4000, pre_zero_b, kCamWb, 0,
                    false, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("NaN pre_mul", dual, w4000, pre_nan, kCamWb, 0, false,
                    DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("kInf pre_mul", dual, w4000, pre_inf, kCamWb, 0, false,
                    DcpColorStatus::InvalidInput);
    DcpWhiteBalance w_bad_mult = w4000;
    w_bad_mult.multipliers[1] = kNaN;
    CHECK_MAKE_FAIL("NaN wb multiplier", dual, w_bad_mult, kPreMul, kCamWb, 0,
                    false, DcpColorStatus::InvalidInput);
    DcpWhiteBalance w_bad_temp = w4000;
    w_bad_temp.temperature = kNaN;
    CHECK_MAKE_FAIL("NaN wb temperature dual", dual, w_bad_temp, kPreMul,
                    kCamWb, 0, false, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("NaN wb temperature single", single, w_bad_temp, kPreMul,
                    kCamWb, 0, false, DcpColorStatus::InvalidInput);
    CHECK_MAKE_FAIL("NaN wb temperature forward", fwd_single_only, w_bad_temp,
                    kPreMul, kCamWb, 0, true, DcpColorStatus::InvalidInput);
    DcpWhiteBalance w_inf_temp = w4000;
    w_inf_temp.temperature = kInf;
    CHECK_MAKE_FAIL("kInf wb temperature", dual, w_inf_temp, kPreMul, kCamWb, 0,
                    false, DcpColorStatus::InvalidInput);
    DcpWhiteBalance w_zero_mult = DcpWhiteBalance{4000.0, Triple{0.0, 0.0, 0.0}};
    CHECK_MAKE_FAIL("zero wb multipliers", dual, w_zero_mult, kPreMul, kCamWb,
                    0, false, DcpColorStatus::InvalidInput);
    DcpWhiteBalance w_neg_mult = DcpWhiteBalance{4000.0, Triple{-1.0, -1.0, -1.0}};
    CHECK_MAKE_FAIL("negative wb multipliers", dual, w_neg_mult, kPreMul,
                    kCamWb, 0, false, DcpColorStatus::InvalidInput);

    Matrix singular_cam = kCamWb;
    singular_cam[2] = singular_cam[0];
    CHECK_MAKE_FAIL("singular cam_wb_matrix", dual, w4000, kPreMul,
                    singular_cam, 0, false, DcpColorStatus::SingularMatrix);
    Matrix zero_cam = {};
    CHECK_MAKE_FAIL("zero cam_wb_matrix", dual, w4000, kPreMul, zero_cam, 0,
                    false, DcpColorStatus::SingularMatrix);
    Matrix nan_cam = kCamWb;
    nan_cam[0][1] = kNaN;
    CHECK_MAKE_FAIL("NaN cam_wb_matrix", dual, w4000, kPreMul, nan_cam, 0,
                    false, DcpColorStatus::InvalidInput);

    // Non-zero but singular ColorMatrix1: neutralToXy's inversion fails.
    const Matrix singular_colour = {{{1.0, 0.0, 0.0},
                                     {2.0, 0.0, 0.0},
                                     {0.0, 0.0, 1.0}}};
    const DcpMetadata singular_colour_md = singleMetadata(singular_colour);
    CHECK_MAKE_FAIL("singular ColorMatrix1", singular_colour_md, w4000,
                    kPreMul, kCamWb, 0, false, DcpColorStatus::SingularMatrix);
    CHECK_MAKE_FAIL("singular ColorMatrix1 pref2", singular_colour_md, w4000,
                    kPreMul, kCamWb, 2, false, DcpColorStatus::SingularMatrix);

    // Singular ForwardMatrix1 (duplicate rows) only matters on the forward
    // path; with use_forward_matrix=false the colour path is unaffected.
    const Matrix singular_forward = {{{1.0, 0.0, 0.0},
                                      {1.0, 0.0, 0.0},
                                      {0.0, 0.0, 1.0}}};
    const DcpMetadata singular_forward_md =
        withForward1(single, singular_forward);
    CHECK_MAKE_FAIL("singular ForwardMatrix1", singular_forward_md, w4000,
                    kPreMul, kCamWb, 0, true, DcpColorStatus::SingularMatrix);
    CHECK_MAKE_EQUALS("singular ForwardMatrix1 disabled", singular_forward_md,
                      w4000, kPreMul, kCamWb, 0, false, kSingleResultLocked,
                      1e-13);

    // Numerically zero row sum during the final row normalisation. With
    // C1 = identity, cam_wb_matrix = identity and unit WB/pre_mul the neutral
    // is the D50 sRGB white, and a forward matrix whose inverse maps that
    // white to a vector with third component 0 makes row 3 of cam_xyz*S sum
    // to (numerical) zero. ART divides by that ~1e-17 value; this module
    // reports SingularMatrix.
    {
        const Triple d50_white_ref =
            ref::multiply(ref::xyzSrgbMatrix(), Triple{1.0, 1.0, 1.0});
        const double b = d50_white_ref[2] / d50_white_ref[1];
        const Matrix row_sum_forward = {{{1.0, 0.0, 0.0},
                                         {0.0, 1.0, 0.0},
                                         {0.0, b, 1.0}}};
        const DcpMetadata row_sum_md =
            withForward1(singleMetadata(kIdentity), row_sum_forward);
        const DcpWhiteBalance w_ones =
            DcpWhiteBalance{4000.0, Triple{1.0, 1.0, 1.0}};
        const Triple pre_ones = {1.0, 1.0, 1.0};
        // Sanity: the same setup with ForwardMatrix1 = identity must succeed.
        const DcpMetadata identity_forward_md =
            withForward1(singleMetadata(kIdentity), kIdentity);
        DcpXyzCamResult identity_result = sentinelResult();
        ++g_checks;
        if (makeXyzCam(identity_forward_md, w_ones, pre_ones, kIdentity, 0,
                       true, identity_result) != DcpColorStatus::Ok) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: identity-forward setup did not succeed\n",
                         __FILE__, __LINE__);
        }
        // Colour-matrix-only result for the same identity camera matrix,
        // used to check that disabling the forward path ignores the
        // degenerate ForwardMatrix1.
        DcpXyzCamResult identity_colour_result = sentinelResult();
        ++g_checks;
        if (makeXyzCam(singleMetadata(kIdentity), w_ones, pre_ones, kIdentity,
                       0, false, identity_colour_result) !=
            DcpColorStatus::Ok) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: identity colour setup did not succeed\n",
                         __FILE__, __LINE__);
        }
        CHECK_MAKE_FAIL("forward degenerate row sum", row_sum_md, w_ones,
                        pre_ones, kIdentity, 0, true,
                        DcpColorStatus::SingularMatrix);
        // ... but without the forward matrix the same metadata is fine
        // (use_forward_matrix=false ignores the forward matrix).
        CHECK_MAKE_EQUALS("degenerate forward disabled", row_sum_md, w_ones,
                          pre_ones, kIdentity, 0, false,
                          identity_colour_result.camera_to_xyz, 1e-12);
    }

    // F1 regression: a finite-but-huge ColorMatrix1 makes the row
    // normalisation in makeXyzCam overflow to Inf. That is a non-finite
    // intermediate from finite operands -> InvalidInput (not SingularMatrix,
    // which is reserved for failed inversions and finite zero row sums); out
    // stays untouched. (Only the row-sum/scale non-finite branches are
    // InvalidInput in this loop; the finite zero row sum above remains
    // SingularMatrix.)
    {
        const double dbl_max = std::numeric_limits<double>::max();
        const Matrix huge_cm1 = {{{dbl_max, 0.0, 0.0},
                                  {0.0, 1.0e-100, 0.0},
                                  {0.0, 0.0, 1.0}}};
        DcpMetadata huge_md;
        huge_md.color_matrix_1 = asDcpMatrix(huge_cm1);
        huge_md.temperature_1 = 4000.0;
        const DcpWhiteBalance huge_wb =
            DcpWhiteBalance{4000.0, Triple{1.0, 1.0, 1.0}};
        const Triple ones = {1.0, 1.0, 1.0};

        // Sanity: the neutral and xy steps succeed for this matrix (its
        // determinant ~1.8e208 and its inverse are finite), so the failure
        // comes from the later row-normalisation overflow.
        Triple huge_neutral{};
        CHECK(computeCameraNeutral(huge_wb, ones, kIdentity, huge_neutral) ==
              DcpColorStatus::Ok);
        CHECK(tripleFinite(huge_neutral));
        XY huge_xy = {11.0, 22.0};
        CHECK(neutralToXy(huge_md, huge_neutral, 0, 4000.0, huge_xy) ==
              DcpColorStatus::Ok);
        CHECK(std::isfinite(huge_xy[0]) && std::isfinite(huge_xy[1]));

        CHECK_MAKE_FAIL("finite overflow row sum", huge_md, huge_wb, ones,
                        kIdentity, 0, false, DcpColorStatus::InvalidInput);
    }
}

void testStatusMessages()
{
    const DcpColorStatus statuses[] = {
        DcpColorStatus::Ok, DcpColorStatus::NoColorMatrix,
        DcpColorStatus::SingularMatrix, DcpColorStatus::InvalidInput,
        DcpColorStatus::InvalidInterpolation};
    for (DcpColorStatus status : statuses) {
        const char* const message = dcpColorStatusMessage(status);
        CHECK(message != nullptr);
        CHECK(message != nullptr && message[0] != '\0');
    }
    CHECK(std::strcmp(dcpColorStatusMessage(DcpColorStatus::Ok),
                      dcpColorStatusMessage(DcpColorStatus::InvalidInput)) !=
          0);
    CHECK(std::strcmp(dcpColorStatusMessage(DcpColorStatus::SingularMatrix),
                      dcpColorStatusMessage(DcpColorStatus::InvalidInput)) !=
          0);
    const char* const unknown =
        dcpColorStatusMessage(static_cast<DcpColorStatus>(12345));
    CHECK(unknown != nullptr && unknown[0] != '\0');
}

} // namespace

int main()
{
    testConstants();
    testLinearAlgebra();
    testXyHelpers();
    testComputeCameraNeutral();
    testFindXyztoCamera();
    testNeutralToXy();
    testMakeXyzCam();
    testStatusMessages();
    std::printf("dcp_color_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}

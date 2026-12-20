// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Self-contained smoke test for the prepared DCP apply/step2 module
// (captraw/dcp_apply.hpp). CaptRAW-written test code; no ART test sources were
// copied. All metadata, tables and curves here are synthetic. Expected pixel
// values come from hand calculations, from the independent double-precision
// reference formulas in namespace ref below, or from the separately tested
// public building blocks of dcp_color/dcp_tables composed in test code. They
// prove this slice matches its documented ART-derived formulas; they are NOT
// an ART rendering/pixel oracle (no ICCStore, ICC profile or Imagefloat is
// involved). Optional argv/env directory scan of real .dcp files checks only
// preparation/application robustness, not pixel equality with ART.

#include "captraw/dcp_apply.hpp"
#include "captraw/dcp_color.hpp"
#include "captraw/dcp_metadata.hpp"
#include "captraw/dcp_tables.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace captraw::dcp;

using Matrix = ColorMatrix3;
using Triple = ColorTriple;

int g_checks = 0;
int g_failures = 0;

const double kNaN = std::numeric_limits<double>::quiet_NaN();
const double kInf = std::numeric_limits<double>::infinity();
const float kFloatNaN = std::numeric_limits<float>::quiet_NaN();
const float kFloatInf = std::numeric_limits<float>::infinity();
const float kFloatMax = std::numeric_limits<float>::max();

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

// ===========================================================================
// Synthetic fixture constants
// ===========================================================================

const Matrix kIdentity = {{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};

// Realistic synthetic camera matrices (XYZ D50 -> camera RGB, DCP convention),
// same fixtures as dcp_color_smoke. 2850K -> C1, 6500K -> C2.
const Matrix kC1 = {{{0.6722, -0.0635, -0.0963},
                     {-0.4287, 1.2465, 0.2028},
                     {-0.0908, 0.2162, 0.5683}}};
const Matrix kC2 = {{{0.7290, -0.0990, -0.1170},
                     {-0.4260, 1.2050, 0.1700},
                     {-0.0770, 0.1900, 0.5400}}};
// Synthetic forward matrices (camera RGB -> XYZ D50).
const Matrix kF1 = {{{0.70, 0.20, 0.10}, {0.10, 0.80, 0.10}, {0.02, 0.10, 0.88}}};
const Matrix kF2 = {{{0.66, 0.22, 0.12}, {0.12, 0.78, 0.10}, {0.03, 0.12, 0.85}}};

// Camera-WB matrix (xyz_sRGB * synthetic rgb_cam) used as cam_wb_matrix.
const Matrix kCamWb = {{{0.40472223386168482, 0.48932427093386655,
                         0.16217786818742755},
                        {0.15384748224169015, 0.82397481668740513,
                         0.17568047828972339},
                        {0.039930416271090508, 0.0024753894656896732,
                         0.66078366469591854}}};

const Triple kWbMultipliers = {1.2, 1.0, 0.8};
const Triple kPreMul = {0.5, 1.0, 2.0};

// ART iccmatrices.h sRGB_xyz is a constexpr float[3][3] in upstream:
// XYZ D50 -> D50-adapted sRGB. Keep the float literals; the public helper
// must promote these exact float values to double (static_cast<double>(...)),
// not expose unrounded double literals. sRgbWorkingSpace().inverse_matrix is
// checked against this table in testWorkingSpaceHelpers().
const float kSrgbXyz[3][3] = {{3.1338561f, -1.6168667f, -0.4906146f},
                              {-0.9787684f, 1.9161415f, 0.0334540f},
                              {0.0719453f, -0.2289914f, 1.4052427f}};

// ART iccmatrices.h sRGBd65_xyz (float) is NOT what iccstore uses for "sRGB".
const float kSrgbD65Xyz[3][3] = {{3.2404542f, -1.5371385f, -0.4985314f},
                                 {-0.9692660f, 1.8760108f, 0.0415560f},
                                 {0.0556434f, -0.2040259f, 1.0572252f}};

// ===========================================================================
// Reference helpers (test-local, independent of dcp_apply.cpp)
// ===========================================================================

namespace ref {

Matrix multiply(const Matrix& a, const Matrix& b)
{
    Matrix out{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                out[i][j] += a[i][k] * b[k][j];
            }
        }
    }
    return out;
}

Triple mul(const Matrix& a, const Triple& b)
{
    Triple out{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out[i] += a[i][j] * b[j];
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

// Flat row-major copy (std::vector<float>::data()).
Matrix asMatrix(const float* m)
{
    Matrix out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r][c] = static_cast<double>(m[r * 3 + c]);
        }
    }
    return out;
}

// ART rt_math max(a, b) = a < b ? b : a; FCLIP/CLIP01 macros from
// dcp.cc step2ApplyTile. Kept in the test so the expected values do not depend
// on dcp_apply.cpp or dcp_tables.cpp internals.
float artMax(float a, float b) noexcept
{
    return a < b ? b : a;
}

float fclip(float a) noexcept
{
    return static_cast<float>(
        a > 0.0 ? (a < 65535.5 ? static_cast<double>(a) : 65535.5) : 0.0);
}

float clip01(float a) noexcept
{
    return a > 0.0f ? (a < 1.0f ? a : 1.0f) : 0.0f;
}

// Applies ART's LookTable stage to one already-ProPhoto RGB pixel using the
// separately tested dcp_tables primitives (rgbToHsvDcp/applyHsdTable/
// hsvToRgbDcp). Double input/output, float HSV stage as in ART.
Triple lookStage(const Triple& in, const DcpTableInfo& info,
                 const std::vector<HsbModify>& data)
{
    float cr = fclip(static_cast<float>(in[0]));
    float cg = fclip(static_cast<float>(in[1]));
    float cb = fclip(static_cast<float>(in[2]));
    float h = 0.0f;
    float s = 0.0f;
    float v = 0.0f;
    rgbToHsvDcp(cr, cg, cb, h, s, v);
    if (applyHsdTable(info, data, h, s, v)) {
        s = clip01(s);
        v = clip01(v);
        if (h < 0.0f) {
            h += 6.0f;
        } else if (h >= 6.0f) {
            h -= 6.0f;
        }
        hsvToRgbDcp(h, s, v, cr, cg, cb);
    }
    return Triple{static_cast<double>(cr), static_cast<double>(cg),
                  static_cast<double>(cb)};
}

// Applies the Adobe tone curve (the same public, separately tested dcp_tables
// type the module uses) to one RGB triple.
Triple toneStage(const DcpToneCurve& curve, const Triple& in)
{
    AdobeToneCurve tone;
    const DcpTablesStatus status = tone.build(curve);
    CHECK(status == DcpTablesStatus::Ok);
    float r = static_cast<float>(in[0]);
    float g = static_cast<float>(in[1]);
    float b = static_cast<float>(in[2]);
    tone.apply(r, g, b);
    return Triple{static_cast<double>(r), static_cast<double>(g),
                  static_cast<double>(b)};
}

Triple clampAtZero(const Triple& in)
{
    return Triple{
        static_cast<double>(artMax(static_cast<float>(in[0]), 0.0f)),
        static_cast<double>(artMax(static_cast<float>(in[1]), 0.0f)),
        static_cast<double>(artMax(static_cast<float>(in[2]), 0.0f))};
}

// Reference for ART DCPProfile::apply's HueSatMap/ProPhoto path (double
// matrices, float HSV stage using public dcp_tables functions).
Triple applyHueSatRef(const DcpXyzCamResult& cam, const Triple& camera,
                      const Matrix& work_inverse,
                      const std::vector<float>& prophoto_matrix,
                      const std::vector<float>& xyz_prophoto_matrix,
                      const DcpTableInfo& info,
                      const std::vector<HsbModify>& base)
{
    // prophoto_xyz * xyz_cam (camera RGB -> ProPhoto RGB).
    const Matrix pro = multiply(asMatrix(prophoto_matrix.data()),
                                cam.camera_to_xyz);
    Triple pixel = mul(pro, camera);
    float r = static_cast<float>(pixel[0]);
    float g = static_cast<float>(pixel[1]);
    float b = static_cast<float>(pixel[2]);
    float h = 0.0f;
    float s = 0.0f;
    float v = 0.0f;
    if (rgbToHsvDcp(r, g, b, h, s, v)) {
        if (applyHsdTable(info, base, h, s, v)) {
            if (h < 0.0f) {
                h += 6.0f;
            } else if (h >= 6.0f) {
                h -= 6.0f;
            }
            hsvToRgbDcp(h, s, v, r, g, b);
        }
    }
    const Matrix work =
        multiply(work_inverse, asMatrix(xyz_prophoto_matrix.data()));
    return mul(work, Triple{static_cast<double>(r), static_cast<double>(g),
                            static_cast<double>(b)});
}

// Reference for ART step2ApplyTile's slow path (or fast path when neither look
// nor tone is active and pro_photo is true). All geometry is double; the HSV,
// look-table and tone stages use the public dcp_tables primitives on float.
Triple step2Ref(const Triple& working_in, const std::vector<float>& w_rows,
                const std::vector<float>& winv_rows,
                const std::vector<float>& prophoto_rows,
                const std::vector<float>& xyz_prophoto_rows, bool pro_photo,
                float exp_scale, bool look_active, const DcpTableInfo& look_info,
                const std::vector<HsbModify>& look_data, bool tone_active,
                const DcpToneCurve& tone_curve)
{
    const Matrix w = asMatrix(w_rows.data());
    const Matrix winv = asMatrix(winv_rows.data());
    const Matrix pro = asMatrix(prophoto_rows.data());
    const Matrix xyzpro = asMatrix(xyz_prophoto_rows.data());

    const float sr = static_cast<float>(working_in[0]) * exp_scale;
    const float sg = static_cast<float>(working_in[1]) * exp_scale;
    const float sb = static_cast<float>(working_in[2]) * exp_scale;
    if (!tone_active && !look_active) {
        return Triple{static_cast<double>(sr), static_cast<double>(sg),
                      static_cast<double>(sb)};
    }

    Triple rgb{static_cast<double>(sr), static_cast<double>(sg),
               static_cast<double>(sb)};
    const Matrix working_to_prophoto = multiply(pro, w);
    const Matrix prophoto_to_working = multiply(winv, xyzpro);
    if (!pro_photo) {
        rgb = mul(working_to_prophoto, rgb);
    }
    rgb = clampAtZero(rgb);
    if (look_active) {
        rgb = lookStage(rgb, look_info, look_data);
    }
    if (tone_active) {
        rgb = toneStage(tone_curve, rgb);
    }
    if (!pro_photo) {
        rgb = mul(prophoto_to_working, rgb);
    }
    return rgb;
}

} // namespace ref

// ===========================================================================
// Metadata / input fixture builders
// ===========================================================================

DcpMatrix3 asDcpMatrix(const Matrix& m)
{
    DcpMatrix3 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.values[static_cast<std::size_t>(r * 3 + c)] = m[r][c];
        }
    }
    return out;
}

DcpWhiteBalance wb(double temperature = 4000.0)
{
    DcpWhiteBalance w;
    w.temperature = temperature;
    w.multipliers = kWbMultipliers;
    return w;
}

DcpMetadata singleMetadata(const Matrix& cm1)
{
    DcpMetadata md;
    md.color_matrix_1 = asDcpMatrix(cm1);
    return md;
}

// ART constructor: second matrix/table/forward set is active only when
// calibration_illuminant_2 is present and not the signed-short -1 sentinel
// (raw 0xFFFF).
DcpMetadata dualMetadata(const Matrix& cm1, const Matrix& cm2,
                         std::uint16_t illuminant2 = 21)
{
    DcpMetadata md;
    md.color_matrix_1 = asDcpMatrix(cm1);
    md.color_matrix_2 = asDcpMatrix(cm2);
    md.calibration_illuminant_1 = std::uint16_t(17); // standard light A
    md.calibration_illuminant_2 = illuminant2;
    md.temperature_1 = illuminantTemperature(std::uint16_t(17)); // 2850 K
    md.temperature_2 = illuminantTemperature(illuminant2);       // 6500 / 0 K
    md.will_interpolate = (cm1 != cm2);
    return md;
}

DcpMetadata withForward(DcpMetadata md, const Matrix& fm1, const Matrix& fm2)
{
    md.forward_matrix_1 = asDcpMatrix(fm1);
    md.forward_matrix_2 = asDcpMatrix(fm2);
    return md;
}

HsbModify hs(float hue_shift, float sat_scale, float val_scale)
{
    HsbModify entry;
    entry.hue_shift = hue_shift;
    entry.sat_scale = sat_scale;
    entry.val_scale = val_scale;
    return entry;
}

DcpTableDims dims(std::uint32_t h, std::uint32_t s, std::uint32_t v)
{
    DcpTableDims d;
    d.hue_divisions = h;
    d.sat_divisions = s;
    d.val_divisions = v;
    return d;
}

DcpHueSatMap hueSatMap(std::uint32_t h, std::uint32_t s, std::uint32_t v,
                       std::vector<HsbModify> data1)
{
    DcpHueSatMap map;
    map.dims = dims(h, s, v);
    map.srgb_gamma = false;
    map.data1 = std::move(data1);
    return map;
}

DcpHueSatMap constantHueSat(std::uint32_t h, std::uint32_t s, std::uint32_t v,
                            HsbModify entry)
{
    return hueSatMap(h, s, v,
                     std::vector<HsbModify>(static_cast<std::size_t>(h) * s * v,
                                            entry));
}

DcpLookTable lookTable(std::uint32_t h, std::uint32_t s, std::uint32_t v,
                       std::vector<HsbModify> data)
{
    DcpLookTable table;
    table.dims = dims(h, s, v);
    table.srgb_gamma = false;
    table.data = std::move(data);
    return table;
}

DcpLookTable constantLook(std::uint32_t h, std::uint32_t s, std::uint32_t v,
                          HsbModify entry)
{
    return lookTable(h, s, v,
                     std::vector<HsbModify>(static_cast<std::size_t>(h) * s * v,
                                            entry));
}

DcpToneCurve makeToneCurve(std::initializer_list<DcpCurvePoint> points,
                           bool identity_flag = false)
{
    DcpToneCurve curve;
    curve.points.assign(points.begin(), points.end());
    curve.is_identity = identity_flag;
    return curve;
}

// Linear two-point tone curve y = 0.5 x (non-identity, valid [0,1]).
DcpToneCurve linearToneHalf()
{
    return makeToneCurve({{0.0, 0.0}, {1.0, 0.5}});
}

DcpMetadata withHueSat(DcpMetadata md, DcpHueSatMap map)
{
    md.hue_sat_map = std::move(map);
    return md;
}

DcpMetadata withLook(DcpMetadata md, DcpLookTable table)
{
    md.look_table = std::move(table);
    return md;
}

DcpMetadata withTone(DcpMetadata md, DcpToneCurve curve)
{
    md.tone_curve = std::move(curve);
    return md;
}

DcpMetadata withBaseline(DcpMetadata md, double offset)
{
    md.baseline_exposure_offset = offset;
    return md;
}

// Full synthetic profile: C1 only, constant HueSat (hue 0, sat 0.5, val 1),
// constant LookTable (hue +30 deg, sat 0.5, val 1.5), linear tone y = 0.5x,
// baseline exposure offset +1 EV (scale 2).
DcpMetadata fullMetadata()
{
    DcpMetadata md = singleMetadata(kC1);
    md = withHueSat(md, constantHueSat(6, 2, 1, hs(0.0f, 0.5f, 1.0f)));
    md = withLook(md, constantLook(6, 2, 1, hs(30.0f, 0.5f, 1.5f)));
    md = withTone(md, linearToneHalf());
    md = withBaseline(md, 1.0);
    return md;
}

DcpApplySettings settings(bool hue, bool look, bool tone, bool baseline)
{
    DcpApplySettings s;
    s.apply_hue_sat_map = hue;
    s.apply_look_table = look;
    s.apply_tone_curve = tone;
    s.apply_baseline_exposure = baseline;
    return s;
}

DcpPrepareInput baseInput(const DcpWorkingSpace& working_space)
{
    DcpPrepareInput input;
    input.white_balance = wb(4000.0);
    input.pre_mul = kPreMul;
    input.cam_wb_matrix = kCamWb;
    input.preferred_illuminant = 0;
    input.working_space = working_space;
    return input;
}

// Flat float[3][3] copies for reference helpers.
std::vector<float> flat(const float m[3][3])
{
    return std::vector<float>{m[0][0], m[0][1], m[0][2], m[1][0], m[1][1],
                              m[1][2], m[2][0], m[2][1], m[2][2]};
}

const std::vector<float> kProphotoXyzFlat = flat(prophoto_xyz);
const std::vector<float> kXyzProphotoFlat = flat(xyz_prophoto);
const std::vector<float> kXyzSrgbFlat = flat(xyz_sRGB);
std::vector<float> matrixFlat(const Matrix& m)
{
    std::vector<float> out(9);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out[static_cast<std::size_t>(i * 3 + j)] =
                static_cast<float>(m[i][j]);
        }
    }
    return out;
}

// Synthetic working space with an explicit inverse computed by dcp_color's
// invert3x3 (both matrices remain finite and invertible).
DcpWorkingSpace workingSpaceFromMatrix(const Matrix& matrix, bool is_pro_photo)
{
    Matrix inverse{};
    const bool ok = invert3x3(matrix, inverse);
    CHECK(ok);
    DcpWorkingSpace space;
    space.matrix = matrix;
    space.inverse_matrix = inverse;
    space.is_pro_photo = is_pro_photo;
    return space;
}

// ===========================================================================
// Plan snapshots for "out unchanged on failure" checks
// ===========================================================================

struct PlanProbe {
    bool valid = false;
    bool has_hue_sat = false;
    bool hue_sat_active = false;
    bool has_look = false;
    bool look_active = false;
    bool has_tone = false;
    bool tone_active = false;
    bool has_baseline = false;
    bool baseline_active = false;
    bool pro_photo = false;
    bool need_step2 = false;
    float baseline = 0.0f;
    Matrix camera_to_xyz{};
    std::array<double, 2> white_xy{};
    float camera_probe[3] = {0.0f, 0.0f, 0.0f};
    float step2_probe[3] = {0.0f, 0.0f, 0.0f};
};

PlanProbe probePlan(const DcpPreparedProfile& plan)
{
    PlanProbe probe;
    probe.valid = plan.valid();
    probe.has_hue_sat = plan.hasHueSatMap();
    probe.hue_sat_active = plan.hueSatMapActive();
    probe.has_look = plan.hasLookTable();
    probe.look_active = plan.lookTableActive();
    probe.has_tone = plan.hasToneCurve();
    probe.tone_active = plan.toneCurveActive();
    probe.has_baseline = plan.hasBaselineExposureOffset();
    probe.baseline_active = plan.baselineExposureActive();
    probe.pro_photo = plan.workingSpaceIsProPhoto();
    probe.need_step2 = plan.needStep2();
    probe.baseline = plan.baselineScale();
    probe.camera_to_xyz = plan.cameraToXyz();
    probe.white_xy = plan.whiteXy();

    float r = 501.25f;
    float g = 23456.5f;
    float b = 40000.75f;
    (void)applyCameraRgb(plan, r, g, b);
    probe.camera_probe[0] = r;
    probe.camera_probe[1] = g;
    probe.camera_probe[2] = b;

    r = 12345.5f;
    g = 6789.25f;
    b = 40000.0f;
    (void)applyWorkingSpaceStep2(plan, r, g, b);
    probe.step2_probe[0] = r;
    probe.step2_probe[1] = g;
    probe.step2_probe[2] = b;
    return probe;
}

bool sameProbe(const PlanProbe& a, const PlanProbe& b)
{
    return a.valid == b.valid && a.has_hue_sat == b.has_hue_sat &&
           a.hue_sat_active == b.hue_sat_active && a.has_look == b.has_look &&
           a.look_active == b.look_active && a.has_tone == b.has_tone &&
           a.tone_active == b.tone_active &&
           a.has_baseline == b.has_baseline &&
           a.baseline_active == b.baseline_active &&
           a.pro_photo == b.pro_photo && a.need_step2 == b.need_step2 &&
           a.baseline == b.baseline &&
           a.camera_to_xyz == b.camera_to_xyz && a.white_xy == b.white_xy &&
           a.camera_probe[0] == b.camera_probe[0] &&
           a.camera_probe[1] == b.camera_probe[1] &&
           a.camera_probe[2] == b.camera_probe[2] &&
           a.step2_probe[0] == b.step2_probe[0] &&
           a.step2_probe[1] == b.step2_probe[1] &&
           a.step2_probe[2] == b.step2_probe[2];
}

void expectPrepareError(const char* label, const DcpMetadata& md,
                        const DcpPrepareInput& input, DcpApplyStatus expected,
                        DcpPreparedProfile& out, int line)
{
    const PlanProbe before = probePlan(out);
    const DcpApplyStatus status = prepareDcpApply(md, input, out);
    ++g_checks;
    if (status != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: prepare(%s) status %d (%s), expected %d "
                     "(%s)\n",
                     __FILE__, line, label, static_cast<int>(status),
                     dcpApplyStatusMessage(status), static_cast<int>(expected),
                     dcpApplyStatusMessage(expected));
    }
    ++g_checks;
    if (!sameProbe(before, probePlan(out))) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: prepare(%s) modified out on failure\n",
                     __FILE__, line, label);
    }
}

#define CHECK_PREPARE_ERROR(label, md, input, expected, out)                    \
    expectPrepareError(label, md, input, expected, out, __LINE__)

bool sameFloatBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size() == b.size() &&
           (a.empty() ||
            std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

// A moved-from DcpPreparedProfile must be reset to the default-constructed
// (not prepared) state and must refuse every pixel/tile call with
// NotPrepared without modifying any output.
void checkMovedFromReset(DcpPreparedProfile& source, int line)
{
    const bool flags_reset =
        !source.valid() && !source.hasHueSatMap() &&
        !source.hueSatMapActive() && !source.hasLookTable() &&
        !source.lookTableActive() && !source.hasToneCurve() &&
        !source.toneCurveActive() && !source.hasBaselineExposureOffset() &&
        !source.baselineExposureActive() && source.baselineScale() == 1.0f &&
        !source.needStep2() && !source.workingSpaceIsProPhoto();
    ++g_checks;
    if (!flags_reset) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan is not reset to the default "
                     "state\n",
                     __FILE__, line);
    }
    bool matrices_zero = true;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            matrices_zero = matrices_zero &&
                            source.cameraToXyz()[r][c] == 0.0;
        }
    }
    ++g_checks;
    if (!matrices_zero || source.whiteXy()[0] != 0.0 ||
        source.whiteXy()[1] != 0.0) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan kept cameraToXyz/whiteXy "
                     "values\n",
                     __FILE__, line);
    }

    // Single-pixel API: NotPrepared, output unchanged.
    float r = 501.25f;
    float g = 23456.5f;
    float b = 40000.75f;
    const float before_r = r;
    const float before_g = g;
    const float before_b = b;
    DcpApplyStatus status = applyCameraRgb(source, r, g, b);
    ++g_checks;
    if (status != DcpApplyStatus::NotPrepared || r != before_r ||
        g != before_g || b != before_b) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan applyCameraRgb status %d, "
                     "pixel changed or not NotPrepared\n",
                     __FILE__, line, static_cast<int>(status));
    }
    status = applyWorkingSpaceStep2(source, r, g, b);
    ++g_checks;
    if (status != DcpApplyStatus::NotPrepared || r != before_r ||
        g != before_g || b != before_b) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan applyWorkingSpaceStep2 "
                     "status %d, pixel changed or not NotPrepared\n",
                     __FILE__, line, static_cast<int>(status));
    }
    status = applyComplete(source, r, g, b);
    ++g_checks;
    if (status != DcpApplyStatus::NotPrepared || r != before_r ||
        g != before_g || b != before_b) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan applyComplete status %d, "
                     "pixel changed or not NotPrepared\n",
                     __FILE__, line, static_cast<int>(status));
    }

    // Tile API: NotPrepared, tile unchanged.
    float tr[2] = {1000.0f, 2000.0f};
    float tg[2] = {3000.0f, 4000.0f};
    float tb[2] = {5000.0f, 6000.0f};
    DcpTile tile;
    tile.r = tr;
    tile.g = tg;
    tile.b = tb;
    tile.width = 2;
    tile.height = 1;
    tile.stride = 0;
    const DcpApplyStatus tile_status = applyCompleteTile(source, tile);
    bool tile_unchanged = tile_status == DcpApplyStatus::NotPrepared;
    for (int i = 0; i < 2; ++i) {
        tile_unchanged = tile_unchanged && tr[i] == 1000.0f * (i + 1) &&
                         tg[i] == 3000.0f + 1000.0f * i &&
                         tb[i] == 5000.0f + 1000.0f * i;
    }
    tile_unchanged = tile_unchanged &&
                     applyCameraRgbTile(source, tile) ==
                         DcpApplyStatus::NotPrepared &&
                     applyWorkingSpaceStep2Tile(source, tile) ==
                         DcpApplyStatus::NotPrepared;
    ++g_checks;
    if (!tile_unchanged) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: moved-from plan tile call not NotPrepared or "
                     "modified the tile\n",
                     __FILE__, line);
    }
}

void checkTripleNear(const char* label, int line, float r, float g, float b,
                     const Triple& expected, double relative)
{
    const double actual[3] = {static_cast<double>(r), static_cast<double>(g),
                              static_cast<double>(b)};
    for (int i = 0; i < 3; ++i) {
        ++g_checks;
        const double e = expected[static_cast<std::size_t>(i)];
        if (!(std::fabs(actual[i] - e) <= relative * std::max(1.0, std::fabs(e)))) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: %s channel %d = %.17g, expected %.17g "
                         "(rel %.3g)\n",
                         __FILE__, line, label, i, actual[i], e, relative);
        }
    }
}

#define CHECK_TRIPLE(label, r, g, b, expected, relative)                        \
    checkTripleNear(label, __LINE__, r, g, b, expected, relative)

// ===========================================================================
// Working-space helpers
// ===========================================================================

void testWorkingSpaceHelpers()
{
    const DcpWorkingSpace pp = proPhotoWorkingSpace();
    CHECK(pp.is_pro_photo);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            CHECK(pp.matrix[r][c] == static_cast<double>(xyz_prophoto[r][c]));
            CHECK(pp.inverse_matrix[r][c] ==
                  static_cast<double>(prophoto_xyz[r][c]));
        }
    }
    const Matrix pp_product = ref::multiply(pp.matrix, pp.inverse_matrix);
    const Matrix pp_product_rev =
        ref::multiply(pp.inverse_matrix, pp.matrix);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double expected = r == c ? 1.0 : 0.0;
            CHECK_NEAR(pp_product[r][c], expected, 2e-6);
            CHECK_NEAR(pp_product_rev[r][c], expected, 2e-6);
        }
    }

    const DcpWorkingSpace srgb = sRgbWorkingSpace();
    CHECK(!srgb.is_pro_photo);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            CHECK(srgb.matrix[r][c] == static_cast<double>(xyz_sRGB[r][c]));
            // Must equal ART's float constant promoted to double, bit for bit.
            CHECK(srgb.inverse_matrix[r][c] ==
                  static_cast<double>(kSrgbXyz[r][c]));
            // And converting back to float (what prepareDcpApply does for the
            // working inverse matrix) reproduces the ART float exactly.
            CHECK(static_cast<float>(srgb.inverse_matrix[r][c]) ==
                  kSrgbXyz[r][c]);
            // Guard against mixing up the D50-adapted table with D65.
            CHECK(srgb.inverse_matrix[r][c] !=
                  static_cast<double>(kSrgbD65Xyz[r][c]));
        }
    }
    // Regression for F1: the old unrounded double literal 3.1338561 differs
    // from ART's float 3.1338561f promoted to double; the helper must return
    // the float-derived value.
    CHECK(srgb.inverse_matrix[0][0] == static_cast<double>(3.1338561f));
    CHECK(srgb.inverse_matrix[0][0] != 3.1338561);
    const Matrix srgb_product = ref::multiply(srgb.matrix, srgb.inverse_matrix);
    const Matrix srgb_product_rev =
        ref::multiply(srgb.inverse_matrix, srgb.matrix);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double expected = r == c ? 1.0 : 0.0;
            CHECK_NEAR(srgb_product[r][c], expected, 5e-6);
            CHECK_NEAR(srgb_product_rev[r][c], expected, 5e-6);
        }
    }
    // The two built-in spaces must not be the same matrix.
    CHECK(pp.matrix != srgb.matrix);
    CHECK(pp.inverse_matrix != srgb.inverse_matrix);
}

void testStatusMessages()
{
    const DcpApplyStatus statuses[] = {
        DcpApplyStatus::Ok,
        DcpApplyStatus::NoColorMatrix,
        DcpApplyStatus::SingularMatrix,
        DcpApplyStatus::InvalidInput,
        DcpApplyStatus::InvalidInterpolation,
        DcpApplyStatus::InvalidTableDimensions,
        DcpApplyStatus::TableSizeMismatch,
        DcpApplyStatus::InvalidTableData,
        DcpApplyStatus::InvalidToneCurve,
        DcpApplyStatus::NonFiniteResult,
        DcpApplyStatus::OutOfMemory,
        DcpApplyStatus::InternalError,
        DcpApplyStatus::NotPrepared,
        DcpApplyStatus::InvalidArgument};
    for (DcpApplyStatus status : statuses) {
        const char* const message = dcpApplyStatusMessage(status);
        CHECK(message != nullptr);
        CHECK(message != nullptr && message[0] != '\0');
    }
    CHECK(std::strcmp(dcpApplyStatusMessage(DcpApplyStatus::Ok),
                      dcpApplyStatusMessage(DcpApplyStatus::InvalidInput)) != 0);
    CHECK(std::strcmp(dcpApplyStatusMessage(DcpApplyStatus::SingularMatrix),
                      dcpApplyStatusMessage(DcpApplyStatus::InvalidInput)) != 0);
    CHECK(std::strcmp(dcpApplyStatusMessage(DcpApplyStatus::NotPrepared),
                      dcpApplyStatusMessage(DcpApplyStatus::InvalidInput)) != 0);
    const char* const unknown =
        dcpApplyStatusMessage(static_cast<DcpApplyStatus>(12345));
    CHECK(unknown != nullptr && unknown[0] != '\0');
}

// ===========================================================================
// Preparation basics, switches and auto-disable
// ===========================================================================

void testPrepareBasicsAndSwitches()
{
    const DcpMetadata md = fullMetadata();
    DcpPrepareInput in = baseInput(proPhotoWorkingSpace());
    DcpPreparedProfile plan;
    const PlanProbe empty_probe = probePlan(plan);
    CHECK(!plan.valid());
    CHECK(!plan.hasHueSatMap());
    CHECK(!plan.hueSatMapActive());
    CHECK(!plan.hasLookTable());
    CHECK(!plan.lookTableActive());
    CHECK(!plan.hasToneCurve());
    CHECK(!plan.toneCurveActive());
    CHECK(!plan.hasBaselineExposureOffset());
    CHECK(!plan.baselineExposureActive());
    CHECK(plan.baselineScale() == 1.0f);
    CHECK(!plan.needStep2());
    CHECK(!plan.workingSpaceIsProPhoto());

    CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
    CHECK(plan.valid());
    CHECK(plan.hasHueSatMap());
    CHECK(plan.hueSatMapActive());
    CHECK(plan.hasLookTable());
    CHECK(plan.lookTableActive());
    CHECK(plan.hasToneCurve());
    CHECK(plan.toneCurveActive());
    CHECK(plan.hasBaselineExposureOffset());
    CHECK(plan.baselineExposureActive());
    CHECK(plan.baselineScale() == 2.0f);
    CHECK(plan.needStep2());
    CHECK(plan.workingSpaceIsProPhoto());
    CHECK(!sameProbe(empty_probe, probePlan(plan)));

    // cameraToXyz/whiteXy are exactly makeXyzCam's result with ART's
    // use_forward_matrix = hue_sat_active || requested look switch (true).
    DcpXyzCamResult cam{};
    CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                     in.preferred_illuminant, true, cam) == DcpColorStatus::Ok);
    CHECK(plan.cameraToXyz() == cam.camera_to_xyz);
    CHECK(plan.whiteXy() == cam.white_xy);
    DcpXyzCamResult cam_fast{};
    CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                     in.preferred_illuminant, false, cam_fast) ==
          DcpColorStatus::Ok);
    // No forward matrix in this fixture: forward request does not change xyz.
    CHECK(plan.cameraToXyz() == cam_fast.camera_to_xyz);

    // All switches off: only presence flags remain true.
    {
        DcpPrepareInput off = in;
        off.settings = settings(false, false, false, false);
        DcpPreparedProfile plan_off;
        CHECK(prepareDcpApply(md, off, plan_off) == DcpApplyStatus::Ok);
        CHECK(plan_off.valid());
        CHECK(plan_off.hasHueSatMap());
        CHECK(!plan_off.hueSatMapActive());
        CHECK(plan_off.hasLookTable());
        CHECK(!plan_off.lookTableActive());
        CHECK(plan_off.hasToneCurve());
        CHECK(!plan_off.toneCurveActive());
        CHECK(plan_off.hasBaselineExposureOffset());
        CHECK(!plan_off.baselineExposureActive());
        CHECK(plan_off.baselineScale() == 1.0f);
        CHECK(!plan_off.needStep2());
        CHECK(!plan_off.hueSatMapActive());
    }

    // One switch off at a time.
    {
        DcpPrepareInput i = in;
        i.settings = settings(false, true, true, true);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(!p.hueSatMapActive() && p.lookTableActive() &&
              p.toneCurveActive() && p.baselineExposureActive());
        CHECK(p.needStep2());
    }
    {
        DcpPrepareInput i = in;
        i.settings = settings(true, false, true, true);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hueSatMapActive() && !p.lookTableActive() &&
              p.toneCurveActive() && p.baselineExposureActive());
        CHECK(p.needStep2());
        CHECK(p.cameraToXyz() == cam.camera_to_xyz);
    }
    {
        DcpPrepareInput i = in;
        i.settings = settings(true, true, false, true);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hueSatMapActive() && p.lookTableActive() &&
              !p.toneCurveActive() && p.baselineExposureActive());
        CHECK(p.needStep2());
    }
    {
        DcpPrepareInput i = in;
        i.settings = settings(true, true, true, false);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hueSatMapActive() && p.lookTableActive() &&
              p.toneCurveActive() && !p.baselineExposureActive());
        CHECK(p.baselineScale() == 1.0f);
        CHECK(p.needStep2());
    }
    {
        // Look + tone off, baseline on: needStep2 is true because bl_scale!=1.
        DcpPrepareInput i = in;
        i.settings = settings(true, false, false, true);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(!p.lookTableActive() && !p.toneCurveActive());
        CHECK(p.baselineExposureActive() && p.baselineScale() == 2.0f);
        CHECK(p.needStep2());
    }
    {
        // Only HueSatMapper active: step2 has nothing to do.
        DcpPrepareInput i = in;
        i.settings = settings(true, false, false, false);
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(md, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hueSatMapActive() && !p.needStep2());
        float r = 1234.5f;
        float g = -567.25f;
        float b = 70000.5f;
        const float before_r = r;
        const float before_g = g;
        const float before_b = b;
        CHECK(applyWorkingSpaceStep2(p, r, g, b) == DcpApplyStatus::Ok);
        CHECK(r == before_r && g == before_g && b == before_b);
    }

    // Missing tables / curves / offset: requests stay on but stages disable.
    {
        DcpMetadata minimal = singleMetadata(kC1);
        DcpPrepareInput i = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(minimal, i, p) == DcpApplyStatus::Ok);
        CHECK(p.valid());
        CHECK(!p.hasHueSatMap() && !p.hueSatMapActive());
        CHECK(!p.hasLookTable() && !p.lookTableActive());
        CHECK(!p.hasToneCurve() && !p.toneCurveActive());
        CHECK(!p.hasBaselineExposureOffset() && !p.baselineExposureActive());
        CHECK(p.baselineScale() == 1.0f);
        CHECK(!p.needStep2());
        DcpXyzCamResult expected_cam{};
        CHECK(makeXyzCam(minimal, i.white_balance, i.pre_mul, i.cam_wb_matrix,
                         i.preferred_illuminant, true, expected_cam) ==
              DcpColorStatus::Ok);
        CHECK(p.cameraToXyz() == expected_cam.camera_to_xyz);
    }

    // Identity tone curve (all x == y): disabled like ART has_tone_curve=false,
    // regardless of the is_identity flag.
    {
        DcpMetadata identity = singleMetadata(kC1);
        identity = withTone(identity, makeToneCurve({{0.0, 0.0},
                                                     {0.25, 0.25},
                                                     {1.0, 1.0}}, true));
        DcpPrepareInput i = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(identity, i, p) == DcpApplyStatus::Ok);
        CHECK(!p.hasToneCurve());
        CHECK(!p.toneCurveActive());
        CHECK(!p.needStep2());
        DcpMetadata identity_flagged_false = singleMetadata(kC1);
        identity_flagged_false = withTone(
            identity_flagged_false,
            makeToneCurve({{0.0, 0.0}, {0.5, 0.5}, {1.0, 1.0}}, false));
        CHECK(prepareDcpApply(identity_flagged_false, i, p) ==
              DcpApplyStatus::Ok);
        CHECK(!p.hasToneCurve() && !p.toneCurveActive());
    }

    // Points decide, not the is_identity flag: non-identity points with
    // is_identity=true are still an active tone curve.
    {
        DcpMetadata non_identity = singleMetadata(kC1);
        DcpToneCurve curve = linearToneHalf();
        curve.is_identity = true;
        non_identity = withTone(non_identity, curve);
        DcpPrepareInput i = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(non_identity, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hasToneCurve());
        CHECK(p.toneCurveActive());
        CHECK(p.needStep2());
    }

    // Empty LookTable data / empty HueSat data1 are "absent" for ART's
    // getHas* checks: no error, stage disabled.
    {
        DcpMetadata empty_tables = singleMetadata(kC1);
        DcpLookTable empty_look;
        empty_look.dims = dims(6, 2, 1);
        empty_look.data.clear();
        empty_tables.look_table = empty_look;
        DcpHueSatMap empty_hue = hueSatMap(6, 2, 1, {});
        empty_tables.hue_sat_map = empty_hue;
        DcpPrepareInput i = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(empty_tables, i, p) == DcpApplyStatus::Ok);
        CHECK(!p.hasHueSatMap() && !p.hueSatMapActive());
        CHECK(!p.hasLookTable() && !p.lookTableActive());
        CHECK(!p.needStep2());
    }

    // A non-empty but identity-valued LookTable is active (ART only checks
    // empty()), so needStep2 is true.
    {
        DcpMetadata identity_look = singleMetadata(kC1);
        identity_look =
            withLook(identity_look,
                     constantLook(6, 2, 1, hs(0.0f, 1.0f, 1.0f)));
        DcpPrepareInput i = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(identity_look, i, p) == DcpApplyStatus::Ok);
        CHECK(p.hasLookTable() && p.lookTableActive());
        CHECK(p.needStep2());
    }
}

// ===========================================================================
// applyCameraRgb (ART DCPProfile::apply)
// ===========================================================================

void testApplyCameraRgb()
{
    DcpMetadata md = singleMetadata(kC1);
    md = withHueSat(md, constantHueSat(6, 2, 1, hs(0.0f, 0.5f, 1.0f)));
    DcpPrepareInput in = baseInput(proPhotoWorkingSpace());
    DcpPreparedProfile plan;
    CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
    CHECK(plan.hueSatMapActive());

    DcpXyzCamResult cam{};
    CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                     in.preferred_illuminant, true, cam) == DcpColorStatus::Ok);
    CHECK(plan.cameraToXyz() == cam.camera_to_xyz);

    DcpTableInfo info{};
    CHECK(makeHueSatTableInfo(*md.hue_sat_map, info) == DcpTablesStatus::Ok);
    const std::vector<HsbModify> base =
        makeHueSatMap(md, in.white_balance.temperature,
                      in.preferred_illuminant);
    CHECK(base.size() == static_cast<std::size_t>(info.array_count));
    CHECK(base.size() == 12u);
    CHECK(base[0].hue_shift == 0.0f && base[0].sat_scale == 0.5f &&
          base[0].val_scale == 1.0f);

    const Matrix work_inv = ref::asMatrix(prophoto_xyz); // ProPhoto working inverse
    const Matrix cam_to_pp = ref::multiply(ref::asMatrix(prophoto_xyz),
                                           cam.camera_to_xyz);

    // --- HueSatMap slow path, non-negative ProPhoto pixel -----------------
    {
        // 50000,30000,10000 maps to a positive, clearly saturated ProPhoto
        // pixel ((57059.8, 16140.5, 9766.5) with this fixture): r is max and
        // g > b, so h is small (~0.135 turns).
        const Triple camera = {50000.0, 30000.0, 10000.0};
        const Triple pp = ref::mul(cam_to_pp, camera);
        CHECK(std::min({pp[0], pp[1], pp[2]}) >= 0.0);
        const Triple expected =
            ref::applyHueSatRef(cam, camera, work_inv, kProphotoXyzFlat,
                                kXyzProphotoFlat, info, base);
        float r = 50000.0f;
        float g = 30000.0f;
        float b = 10000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("huesat slow path", r, g, b, expected, 5e-5);

        // The LUT must actually change the pixel relative to matrix-only.
        const Matrix work = ref::multiply(work_inv,
                                          ref::asMatrix(xyz_prophoto));
        const Triple matrix_only = ref::mul(work, pp);
        const double diff = std::fabs(expected[0] - matrix_only[0]) +
                            std::fabs(expected[1] - matrix_only[1]) +
                            std::fabs(expected[2] - matrix_only[2]);
        CHECK(diff > 1.0);

        // Hand-derived relation: constant table leaves h and v, halves s.
        float h0 = 0.0f;
        float s0 = 0.0f;
        float v0 = 0.0f;
        CHECK(rgbToHsvDcp(static_cast<float>(pp[0]),
                          static_cast<float>(pp[1]),
                          static_cast<float>(pp[2]), h0, s0, v0));
        float hr = h0 + 0.0f;
        float sr = s0 * 0.5f;
        float vr = v0 * 1.0f;
        if (hr < 0.0f) {
            hr += 6.0f;
        } else if (hr >= 6.0f) {
            hr -= 6.0f;
        }
        float er = 0.0f;
        float eg = 0.0f;
        float eb = 0.0f;
        hsvToRgbDcp(hr, sr, vr, er, eg, eb);
        const Triple hand = ref::mul(work, Triple{er, eg, eb});
        CHECK_TRIPLE("huesat hand table", r, g, b, hand, 5e-5);
    }

    // --- Negative ProPhoto pixel: LUT skipped, only matrices --------------
    {
        const Triple camera = {-4000.0, 1000.0, 1000.0};
        const Triple pp = ref::mul(cam_to_pp, camera);
        CHECK(std::min({pp[0], pp[1], pp[2]}) < 0.0);
        const Matrix work = ref::multiply(work_inv,
                                          ref::asMatrix(xyz_prophoto));
        const Triple expected = ref::mul(work, pp);
        float r = -4000.0f;
        float g = 1000.0f;
        float b = 1000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("huesat negative skip", r, g, b, expected, 5e-5);

        // If the implementation had clamped negatives and applied the LUT
        // (as step2 does), the result would be detectably different.
        const Triple clamped = ref::clampAtZero(pp);
        Triple wrong = expected;
        float wh = 0.0f;
        float ws = 0.0f;
        float wv = 0.0f;
        if (rgbToHsvDcp(static_cast<float>(clamped[0]),
                        static_cast<float>(clamped[1]),
                        static_cast<float>(clamped[2]), wh, ws, wv)) {
            ws *= 0.5f;
            if (wh < 0.0f) {
                wh += 6.0f;
            }
            float wr = 0.0f;
            float wg = 0.0f;
            float wb = 0.0f;
            hsvToRgbDcp(wh, ws, wv, wr, wg, wb);
            wrong = ref::mul(work, Triple{wr, wg, wb});
        }
        const double sensitivity = std::fabs(expected[0] - wrong[0]) +
                                   std::fabs(expected[1] - wrong[1]) +
                                   std::fabs(expected[2] - wrong[2]);
        CHECK(sensitivity > 1.0);
    }

    // --- Hue wrap once after the table (hue_shift = -60 deg) --------------
    {
        DcpMetadata wrap_md = singleMetadata(kC1);
        wrap_md = withHueSat(
            wrap_md, constantHueSat(6, 2, 1, hs(-60.0f, 1.0f, 1.0f)));
        DcpPrepareInput wrap_in = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile wrap_plan;
        CHECK(prepareDcpApply(wrap_md, wrap_in, wrap_plan) ==
              DcpApplyStatus::Ok);
        DcpTableInfo wrap_info{};
        CHECK(makeHueSatTableInfo(*wrap_md.hue_sat_map, wrap_info) ==
              DcpTablesStatus::Ok);
        const std::vector<HsbModify> wrap_base = makeHueSatMap(
            wrap_md, wrap_in.white_balance.temperature,
            wrap_in.preferred_illuminant);
        const Triple camera = {50000.0, 30000.0, 10000.0};
        const Triple pp = ref::mul(cam_to_pp, camera);
        CHECK(std::min({pp[0], pp[1], pp[2]}) >= 0.0);
        float h0 = 0.0f;
        float s0 = 0.0f;
        float v0 = 0.0f;
        CHECK(rgbToHsvDcp(static_cast<float>(pp[0]),
                          static_cast<float>(pp[1]),
                          static_cast<float>(pp[2]), h0, s0, v0));
        // Fixture guard: the hue must wrap below zero after -1 turn.
        CHECK(h0 >= 0.0f && h0 < 1.0f);
        const Triple expected =
            ref::applyHueSatRef(cam, camera, work_inv, kProphotoXyzFlat,
                                kXyzProphotoFlat, wrap_info, wrap_base);
        float r = 50000.0f;
        float g = 30000.0f;
        float b = 10000.0f;
        CHECK(applyCameraRgb(wrap_plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("huesat hue wrap", r, g, b, expected, 5e-5);

        // Direct check that the wrapped hue (= h0 - 1 + 6) is what is used.
        float wr = 0.0f;
        float wg = 0.0f;
        float wb = 0.0f;
        hsvToRgbDcp(h0 + 5.0f, s0, v0, wr, wg, wb);
        const Triple hand = ref::mul(
            ref::multiply(work_inv, ref::asMatrix(xyz_prophoto)),
            Triple{wr, wg, wb});
        CHECK_TRIPLE("huesat wrapped hand", r, g, b, hand, 5e-5);
    }

    // --- Fast path (HueSat switch off) -------------------------------------
    {
        DcpPrepareInput fast_in = in;
        fast_in.settings.apply_hue_sat_map = false;
        fast_in.settings.apply_look_table = false;
        DcpPreparedProfile fast_plan;
        CHECK(prepareDcpApply(md, fast_in, fast_plan) == DcpApplyStatus::Ok);
        CHECK(!fast_plan.hueSatMapActive());
        CHECK(fast_plan.hasHueSatMap());
        DcpXyzCamResult fast_cam{};
        CHECK(makeXyzCam(md, fast_in.white_balance, fast_in.pre_mul,
                         fast_in.cam_wb_matrix, fast_in.preferred_illuminant,
                         false, fast_cam) == DcpColorStatus::Ok);
        CHECK(fast_plan.cameraToXyz() == fast_cam.camera_to_xyz);

        const Triple camera = {50000.0, 30000.0, 10000.0};
        const Triple expected =
            ref::mul(ref::multiply(work_inv, fast_cam.camera_to_xyz), camera);
        float r = 50000.0f;
        float g = 30000.0f;
        float b = 10000.0f;
        CHECK(applyCameraRgb(fast_plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("fast path matrix", r, g, b, expected, 5e-5);

        // Fast and slow paths must differ for this non-identity table.
        float sr = 50000.0f;
        float sg = 30000.0f;
        float sb = 10000.0f;
        CHECK(applyCameraRgb(plan, sr, sg, sb) == DcpApplyStatus::Ok);
        const double difference =
            std::fabs(static_cast<double>(r) - sr) +
            std::fabs(static_cast<double>(g) - sg) +
            std::fabs(static_cast<double>(b) - sb);
        CHECK(difference > 1.0);
    }

    // --- Identity-valued table: slow path ~= fast path ---------------------
    {
        DcpMetadata identity_md = singleMetadata(kC1);
        identity_md = withHueSat(
            identity_md, constantHueSat(6, 2, 1, hs(0.0f, 1.0f, 1.0f)));
        DcpPrepareInput slow_in = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile slow_plan;
        CHECK(prepareDcpApply(identity_md, slow_in, slow_plan) ==
              DcpApplyStatus::Ok);
        DcpPrepareInput fast_in = slow_in;
        fast_in.settings.apply_hue_sat_map = false;
        DcpPreparedProfile fast_plan;
        CHECK(prepareDcpApply(identity_md, fast_in, fast_plan) ==
              DcpApplyStatus::Ok);
        const float inputs[][3] = {{30000.0f, 12000.0f, 8000.0f},
                                   {5000.0f, 20000.0f, 60000.0f},
                                   {10.0f, 10.0f, 10.0f},
                                   {0.0f, 0.0f, 0.0f}};
        for (const auto& input : inputs) {
            float fr = input[0];
            float fg = input[1];
            float fb = input[2];
            float sr = input[0];
            float sg = input[1];
            float sb = input[2];
            CHECK(applyCameraRgb(fast_plan, fr, fg, fb) == DcpApplyStatus::Ok);
            CHECK(applyCameraRgb(slow_plan, sr, sg, sb) == DcpApplyStatus::Ok);
            CHECK_REL(sr, fr, 2e-5);
            CHECK_REL(sg, fg, 2e-5);
            CHECK_REL(sb, fb, 2e-5);
        }
    }

    // --- Invalid pixel inputs leave the pixel untouched ---------------------
    {
        for (int channel = 0; channel < 3; ++channel) {
            for (float bad : {kFloatNaN, kFloatInf}) {
                float r = 111.0f;
                float g = 222.0f;
                float b = 333.0f;
                if (channel == 0) {
                    r = bad;
                } else if (channel == 1) {
                    g = bad;
                } else {
                    b = bad;
                }
                const float before_r = r;
                const float before_g = g;
                const float before_b = b;
                CHECK(applyCameraRgb(plan, r, g, b) ==
                      DcpApplyStatus::InvalidInput);
                CHECK(std::memcmp(&r, &before_r, sizeof(float)) == 0);
                CHECK(std::memcmp(&g, &before_g, sizeof(float)) == 0);
                CHECK(std::memcmp(&b, &before_b, sizeof(float)) == 0);
            }
        }
    }

    // --- Default-constructed plan: NotPrepared, pixel untouched -------------
    {
        DcpPreparedProfile invalid_plan;
        float r = 111.0f;
        float g = 222.0f;
        float b = 333.0f;
        CHECK(applyCameraRgb(invalid_plan, r, g, b) ==
              DcpApplyStatus::NotPrepared);
        CHECK(r == 111.0f && g == 222.0f && b == 333.0f);
        CHECK(applyWorkingSpaceStep2(invalid_plan, r, g, b) ==
              DcpApplyStatus::NotPrepared);
        CHECK(applyComplete(invalid_plan, r, g, b) ==
              DcpApplyStatus::NotPrepared);
        CHECK(r == 111.0f && g == 222.0f && b == 333.0f);
    }

    // --- Finite input overflow: NonFiniteResult, pixel untouched ------------
    {
        // Working space diag(0.25,...) has inverse diag(4,...), so the fast
        // matrix = 4 * xyz_cam and FLT_MAX overflows every channel.
        Matrix small = {{{0.25, 0.0, 0.0}, {0.0, 0.25, 0.0}, {0.0, 0.0, 0.25}}};
        DcpPrepareInput huge_in =
            baseInput(workingSpaceFromMatrix(small, false));
        huge_in.settings = settings(false, false, false, false);
        DcpPreparedProfile huge_plan;
        CHECK(prepareDcpApply(singleMetadata(kC1), huge_in, huge_plan) ==
              DcpApplyStatus::Ok);
        float r = kFloatMax;
        float g = kFloatMax;
        float b = kFloatMax;
        CHECK(applyCameraRgb(huge_plan, r, g, b) ==
              DcpApplyStatus::NonFiniteResult);
        CHECK(r == kFloatMax && g == kFloatMax && b == kFloatMax);
    }
}

// ===========================================================================
// applyWorkingSpaceStep2 (ART setStep2ApplyState + step2ApplyTile)
// ===========================================================================

void testApplyStep2BaselineAndClip()
{
    const DcpPrepareInput pp_in = baseInput(proPhotoWorkingSpace());

    // --- 1. All step2 switches off: no-op -----------------------------------
    {
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, false, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(fullMetadata(), in, plan) == DcpApplyStatus::Ok);
        CHECK(!plan.needStep2());
        const float inputs[][3] = {{1000.0f, -500.0f, 40000.0f},
                                   {0.0f, 0.0f, 0.0f},
                                   {70000.0f, 123.5f, 65535.0f}};
        for (const auto& input : inputs) {
            float r = input[0];
            float g = input[1];
            float b = input[2];
            CHECK(applyWorkingSpaceStep2(plan, r, g, b) ==
                  DcpApplyStatus::Ok);
            CHECK(r == input[0] && g == input[1] && b == input[2]);
        }
        float r = kFloatNaN;
        float g = 1.0f;
        float b = 2.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) ==
              DcpApplyStatus::InvalidInput);
        CHECK(std::isnan(r) && g == 1.0f && b == 2.0f);
    }

    // --- 2. Baseline only (Look/Tone off): fast multiply, no clipping ------
    {
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, false, false, true);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(fullMetadata(), in, plan) == DcpApplyStatus::Ok);
        CHECK(plan.baselineExposureActive());
        CHECK(plan.baselineScale() == 2.0f);
        CHECK(!plan.lookTableActive() && !plan.toneCurveActive());
        CHECK(plan.needStep2());

        float r = 1000.0f;
        float g = -500.0f;
        float b = 40000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK(r == 2000.0f);
        CHECK(g == -1000.0f);
        CHECK(b == 80000.0f); // ART fast path does not clip to 65535

        r = 7.25f;
        g = 0.0f;
        b = -3.5f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK(r == 14.5f && g == 0.0f && b == -7.0f);

        // Fractional offset: bl_scale = powf(2, (float)offset) (exact same
        // float arithmetic as ART's powf(2, double->float conversion)).
        {
            DcpMetadata md = singleMetadata(kC1);
            md = withBaseline(md, 0.5);
            DcpPreparedProfile frac_plan;
            CHECK(prepareDcpApply(md, in, frac_plan) == DcpApplyStatus::Ok);
            CHECK(frac_plan.baselineScale() == std::pow(2.0f, 0.5f));
            float fr = 1024.0f;
            float fg = -1.0f;
            float fb = 30000.0f;
            CHECK(applyWorkingSpaceStep2(frac_plan, fr, fg, fb) ==
                  DcpApplyStatus::Ok);
            CHECK(fr == 1024.0f * frac_plan.baselineScale());
            CHECK(fg == -1.0f * frac_plan.baselineScale());
            CHECK(fb == 30000.0f * frac_plan.baselineScale());
        }
    }

    // --- 3. Tone only; hand-computed values for linear y = 0.5 x -----------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, linearToneHalf());
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, false, true, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        CHECK(plan.toneCurveActive() && !plan.lookTableActive());
        CHECK(plan.needStep2());

        // (40000, 20000, 10000) -> LUT halves max and min, middle keeps hue:
        // r' = 20000, b' = 5000, g' = 5000 + (20000-5000)*(20000-10000)/(40000-10000) = 10000.
        float r = 40000.0f;
        float g = 20000.0f;
        float b = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 20000.0, 0.1);
        CHECK_NEAR(g, 10000.0, 0.1);
        CHECK_NEAR(b, 5000.0, 0.1);

        // Gray: AdobeToneCurve case r >= g == b maps r and g through LUT.
        r = 42000.0f;
        g = 42000.0f;
        b = 42000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 21000.0, 0.1);
        CHECK_NEAR(g, 21000.0, 0.1);
        CHECK_NEAR(b, 21000.0, 0.1);

        // Negative/above-white channels: max(.,0) then AdobeToneCurve's
        // LIM(0, 65535) -> (80000, 2000, 0) clipped to (65535, 2000, 0) ->
        // (32767.5, 1000, 0) with the hue-preserving middle channel.
        r = 80000.0f;
        g = 2000.0f;
        b = -1000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 32767.5, 0.1);
        CHECK_NEAR(g, 1000.0, 0.1);
        CHECK_NEAR(b, 0.0, 0.001);

        // Exactly at white: LUT[65535] ~= 32767.5.
        r = 65535.0f;
        g = 65535.0f;
        b = 65535.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 32767.5, 0.1);
        CHECK_NEAR(g, 32767.5, 0.1);
        CHECK_NEAR(b, 32767.5, 0.1);
    }

    // --- 4. Baseline + tone: scale before clipping/tone ---------------------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, linearToneHalf());
        md = withBaseline(md, 1.0);
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, false, true, true);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        CHECK(plan.baselineScale() == 2.0f);

        // (20000,10000,5000) * 2 -> (40000,20000,10000) -> tone halves back.
        float r = 20000.0f;
        float g = 10000.0f;
        float b = 5000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 20000.0, 0.1);
        CHECK_NEAR(g, 10000.0, 0.1);
        CHECK_NEAR(b, 5000.0, 0.1);

        // (40000,1000,-500) * 2 -> (80000,2000,-1000) -> max0 ->
        // (80000,2000,0) -> LIM (65535,2000,0) -> (32767.5,1000,0).
        r = 40000.0f;
        g = 1000.0f;
        b = -500.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_NEAR(r, 32767.5, 0.1);
        CHECK_NEAR(g, 1000.0, 0.1);
        CHECK_NEAR(b, 0.0, 0.001);
    }

    // --- 5. LookTable only: max0 -> FCLIP(65535.5) -> HSV -> table ->
    //        CLIP01(s,v) -> hue wrap -> HSV->RGB ------------------------------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withLook(md, constantLook(6, 2, 1, hs(30.0f, 0.5f, 1.5f)));
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, true, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        DcpTableInfo look_info{};
        CHECK(makeLookTableInfo(*md.look_table, look_info) == DcpTablesStatus::Ok);
        const std::vector<HsbModify>& look_data = md.look_table->data;

        // Pixel with a negative channel and a channel above 65535.5.
        const Triple input = {70000.0, 40000.0, -1000.0};
        const Triple expected = ref::step2Ref(
            input, matrixFlat(proPhotoWorkingSpace().matrix),
            matrixFlat(proPhotoWorkingSpace().inverse_matrix),
            kProphotoXyzFlat, kXyzProphotoFlat, true, 1.0f, true, look_info,
            look_data, false, DcpToneCurve{});
        float r = 70000.0f;
        float g = 40000.0f;
        float b = -1000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("look table FCLIP/CLIP01", r, g, b, expected, 5e-5);

        // Hand check of the clipping pipeline: FCLIP gives (65535.5, 40000, 0).
        // h = 40000/65535.5, s = 1, v = 65535.5/65535; table adds 0.5 turns,
        // halves s and multiplies v by 1.5; CLIP01 clamps s -> 0.5, v -> 1.0;
        // h stays < 6 so no wrap. hsv2rgb(h+0.5, 0.5, 1.0).
        float h = 0.0f;
        float s = 0.0f;
        float v = 0.0f;
        CHECK(rgbToHsvDcp(ref::fclip(70000.0f), ref::fclip(40000.0f),
                          ref::fclip(0.0f), h, s, v));
        CHECK_NEAR(h, 40000.0 / 65535.5, 1e-6);
        CHECK_NEAR(s, 1.0, 1e-6);
        CHECK(v > 1.0f);
        h += 0.5f;
        s = ref::clip01(s * 0.5f);
        v = ref::clip01(v * 1.5f);
        CHECK(s == 0.5f);
        CHECK(v == 1.0f);
        float hr = 0.0f;
        float hg = 0.0f;
        float hb = 0.0f;
        hsvToRgbDcp(h, s, v, hr, hg, hb);
        CHECK_NEAR(r, hr, std::max(0.1, std::fabs(hr) * 5e-5));
        CHECK_NEAR(g, hg, std::max(0.1, std::fabs(hg) * 5e-5));
        CHECK_NEAR(b, hb, std::max(0.1, std::fabs(hb) * 5e-5));
        // v was clipped to 1.0, so no channel may exceed 65535.
        CHECK(r <= 65535.01f && g <= 65535.01f && b <= 65535.01f);
        CHECK(std::max({r, g, b}) == 65535.0f);

        // Without the look switch the same pixel only gets tone/baseline
        // (both off here) => unchanged, proving the look switch matters.
        DcpPrepareInput off = in;
        off.settings = settings(false, false, false, false);
        DcpPreparedProfile off_plan;
        CHECK(prepareDcpApply(md, off, off_plan) == DcpApplyStatus::Ok);
        float orr = 70000.0f;
        float org = 40000.0f;
        float orb = -1000.0f;
        CHECK(applyWorkingSpaceStep2(off_plan, orr, org, orb) ==
              DcpApplyStatus::Ok);
        CHECK(orr == 70000.0f && org == 40000.0f && orb == -1000.0f);
    }

    // --- 6. Look + tone order: look first, then Adobe tone curve -----------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withLook(md, constantLook(6, 2, 1, hs(30.0f, 0.5f, 1.5f)));
        md = withTone(md, linearToneHalf());
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, true, true, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        DcpTableInfo look_info{};
        CHECK(makeLookTableInfo(*md.look_table, look_info) == DcpTablesStatus::Ok);

        const Triple input = {50000.0, 30000.0, 10000.0};
        const Triple expected = ref::step2Ref(
            input, matrixFlat(proPhotoWorkingSpace().matrix),
            matrixFlat(proPhotoWorkingSpace().inverse_matrix),
            kProphotoXyzFlat, kXyzProphotoFlat, true, 1.0f, true, look_info,
            md.look_table->data, true, *md.tone_curve);
        float r = 50000.0f;
        float g = 30000.0f;
        float b = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("look then tone", r, g, b, expected, 5e-5);

        // Sensitivity: the reversed order (tone then look) must differ.
        const Triple tone_first =
            ref::lookStage(ref::toneStage(*md.tone_curve, input), look_info,
                           md.look_table->data);
        const double difference = std::fabs(expected[0] - tone_first[0]) +
                                  std::fabs(expected[1] - tone_first[1]) +
                                  std::fabs(expected[2] - tone_first[2]);
        CHECK(difference > 1.0);
    }

    // --- 7. ProPhoto flag false with ProPhoto matrices: round trip ----------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, linearToneHalf());
        DcpWorkingSpace prophoto_not_flagged = proPhotoWorkingSpace();
        prophoto_not_flagged.is_pro_photo = false;
        DcpPrepareInput in = baseInput(prophoto_not_flagged);
        in.settings = settings(false, false, true, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        CHECK(!plan.workingSpaceIsProPhoto());

        const Triple input = {40000.0, 20000.0, 10000.0};
        const Triple expected = ref::step2Ref(
            input, matrixFlat(prophoto_not_flagged.matrix),
            matrixFlat(prophoto_not_flagged.inverse_matrix), kProphotoXyzFlat,
            kXyzProphotoFlat, false, 1.0f, false, DcpTableInfo{}, {}, true,
            *md.tone_curve);
        float r = 40000.0f;
        float g = 20000.0f;
        float b = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("prophoto matrices, flag false", r, g, b, expected, 5e-5);

        // The round trip is numerically (almost) the identity, so the result
        // matches the already-ProPhoto plan within float rounding.
        DcpPrepareInput in_true = baseInput(proPhotoWorkingSpace());
        in_true.settings = in.settings;
        DcpPreparedProfile plan_true;
        CHECK(prepareDcpApply(md, in_true, plan_true) == DcpApplyStatus::Ok);
        float tr = 40000.0f;
        float tg = 20000.0f;
        float tb = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan_true, tr, tg, tb) ==
              DcpApplyStatus::Ok);
        CHECK_REL(r, tr, 2e-5);
        CHECK_REL(g, tg, 2e-5);
        CHECK_REL(b, tb, 2e-5);
    }

    // --- 8. Non-ProPhoto working space (sRGB): explicit round trip ----------
    {
        const DcpWorkingSpace srgb = sRgbWorkingSpace();
        // Non-linear so the working->ProPhoto->working round trip is
        // observably different from applying the curve directly in sRGB
        // (a linear tone scaling would commute with the linear matrices).
        const DcpToneCurve nonlinear =
            makeToneCurve({{0.0, 0.0}, {0.35, 0.2}, {1.0, 0.9}});
        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, nonlinear);
        DcpPrepareInput in = baseInput(srgb);
        in.settings = settings(false, false, true, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        CHECK(!plan.workingSpaceIsProPhoto());

        const Triple input = {40000.0, 20000.0, 10000.0};
        const Triple expected = ref::step2Ref(
            input, matrixFlat(srgb.matrix), matrixFlat(srgb.inverse_matrix),
            kProphotoXyzFlat, kXyzProphotoFlat, false, 1.0f, false,
            DcpTableInfo{}, {}, true, *md.tone_curve);
        float r = 40000.0f;
        float g = 20000.0f;
        float b = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("srgb working step2 tone", r, g, b, expected, 5e-5);

        // The working->ProPhoto->working round trip matters: direct tone on
        // the working-space pixel gives a clearly different answer.
        const Triple direct_tone = ref::toneStage(*md.tone_curve, input);
        const double difference =
            std::fabs(expected[0] - direct_tone[0]) +
            std::fabs(expected[1] - direct_tone[1]) +
            std::fabs(expected[2] - direct_tone[2]);
        CHECK(difference > 1.0);

        // Fast path vs slow path conversion: without tone/look (identity
        // baseline) step2 returns immediately with no working-space round
        // trip, while an active identity-valued look table forces the slow
        // path and the round trip. Both should be ~identity, but the fast
        // path is bit-exact.
        DcpPrepareInput fast_in = in;
        fast_in.settings = settings(false, false, false, false);
        DcpPreparedProfile fast_plan;
        CHECK(prepareDcpApply(md, fast_in, fast_plan) == DcpApplyStatus::Ok);
        float fr = 12345.0f;
        float fg = 54321.0f;
        float fb = 999.0f;
        CHECK(applyWorkingSpaceStep2(fast_plan, fr, fg, fb) ==
              DcpApplyStatus::Ok);
        CHECK(fr == 12345.0f && fg == 54321.0f && fb == 999.0f);

        DcpMetadata no_tone = singleMetadata(kC1);
        no_tone = withLook(no_tone,
                           constantLook(6, 2, 1, hs(0.0f, 1.0f, 1.0f)));
        DcpPrepareInput slow_in = baseInput(srgb);
        slow_in.settings = settings(false, true, false, false);
        DcpPreparedProfile slow_plan;
        CHECK(prepareDcpApply(no_tone, slow_in, slow_plan) ==
              DcpApplyStatus::Ok);
        CHECK(slow_plan.lookTableActive() && !slow_plan.toneCurveActive());
        float sr = 12345.0f;
        float sg = 54321.0f;
        float sb = 999.0f;
        CHECK(applyWorkingSpaceStep2(slow_plan, sr, sg, sb) ==
              DcpApplyStatus::Ok);
        CHECK_REL(sr, 12345.0, 2e-5);
        CHECK_REL(sg, 54321.0, 2e-5);
        CHECK_REL(sb, 999.0, 2e-5);
        // Identity look table + HSV round trip is not bit-exact (HSV float
        // arithmetic), but close to the input; the slow path was taken.
        CHECK(!(sr == 12345.0f && sg == 54321.0f && sb == 999.0f));
    }

    // --- 9. is_pro_photo=true skips step2 conversion even with arbitrary
    //        invertible working matrices ------------------------------------
    {
        const Matrix w = {{{2.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 0.5}}};
        DcpWorkingSpace flagged = workingSpaceFromMatrix(w, true);
        DcpWorkingSpace not_flagged = flagged;
        not_flagged.is_pro_photo = false;

        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, linearToneHalf());
        DcpPrepareInput in_flag = baseInput(flagged);
        in_flag.settings = settings(false, false, true, false);
        DcpPreparedProfile plan_flag;
        CHECK(prepareDcpApply(md, in_flag, plan_flag) == DcpApplyStatus::Ok);
        DcpPrepareInput in_plain = baseInput(not_flagged);
        in_plain.settings = in_flag.settings;
        DcpPreparedProfile plan_plain;
        CHECK(prepareDcpApply(md, in_plain, plan_plain) == DcpApplyStatus::Ok);

        float fr = 40000.0f;
        float fg = 20000.0f;
        float fb = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan_flag, fr, fg, fb) ==
              DcpApplyStatus::Ok);
        // Already ProPhoto: tone is applied directly, no working matrices.
        CHECK_NEAR(fr, 20000.0, 0.1);
        CHECK_NEAR(fg, 10000.0, 0.1);
        CHECK_NEAR(fb, 5000.0, 0.1);

        float pr = 40000.0f;
        float pg = 20000.0f;
        float pb = 10000.0f;
        CHECK(applyWorkingSpaceStep2(plan_plain, pr, pg, pb) ==
              DcpApplyStatus::Ok);
        const Triple expected_plain = ref::step2Ref(
            Triple{40000.0, 20000.0, 10000.0}, matrixFlat(w),
            matrixFlat(flagged.inverse_matrix), kProphotoXyzFlat,
            kXyzProphotoFlat, false, 1.0f, false, DcpTableInfo{}, {}, true,
            *md.tone_curve);
        CHECK_TRIPLE("arbitrary working matrices", pr, pg, pb, expected_plain,
                     5e-5);
        const double difference = std::fabs(static_cast<double>(fr) - pr) +
                                  std::fabs(static_cast<double>(fg) - pg) +
                                  std::fabs(static_cast<double>(fb) - pb);
        CHECK(difference > 1.0);
    }

    // --- 10. Step2 InvalidInput / NonFiniteResult ---------------------------
    {
        DcpPrepareInput in = pp_in;
        in.settings = settings(false, false, true, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(fullMetadata(), in, plan) == DcpApplyStatus::Ok);
        for (int channel = 0; channel < 3; ++channel) {
            for (float bad : {kFloatNaN, kFloatInf}) {
                float r = 111.0f;
                float g = 222.0f;
                float b = 333.0f;
                if (channel == 0) {
                    r = bad;
                } else if (channel == 1) {
                    g = bad;
                } else {
                    b = bad;
                }
                const float before_r = r;
                const float before_g = g;
                const float before_b = b;
                CHECK(applyWorkingSpaceStep2(plan, r, g, b) ==
                      DcpApplyStatus::InvalidInput);
                CHECK(std::memcmp(&r, &before_r, sizeof(float)) == 0);
                CHECK(std::memcmp(&g, &before_g, sizeof(float)) == 0);
                CHECK(std::memcmp(&b, &before_b, sizeof(float)) == 0);
            }
        }
        // Finite overflow through tone: max0 feeds LIM with 65535 so huge
        // values are clipped, not overflow. Use the fast baseline path with a
        // very large but finite bl_scale? powf overflow is rejected at
        // prepare, so instead check baseline scale 2 with FLT_MAX.
        DcpMetadata md = singleMetadata(kC1);
        md = withBaseline(md, 1.0);
        DcpPrepareInput base_in = pp_in;
        base_in.settings = settings(false, false, false, true);
        DcpPreparedProfile base_plan;
        CHECK(prepareDcpApply(md, base_in, base_plan) == DcpApplyStatus::Ok);
        float r = kFloatMax;
        float g = 1.0f;
        float b = 2.0f;
        CHECK(applyWorkingSpaceStep2(base_plan, r, g, b) ==
              DcpApplyStatus::NonFiniteResult);
        CHECK(r == kFloatMax && g == 1.0f && b == 2.0f);
    }
}

// ===========================================================================
// applyComplete, plan reuse, copies, tile API
// ===========================================================================

void testCompleteReuseAndTile()
{
    DcpMetadata md = fullMetadata();
    DcpPrepareInput in = baseInput(sRgbWorkingSpace()); // non-ProPhoto
    DcpPreparedProfile plan;
    CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
    CHECK(plan.valid() && plan.hueSatMapActive() && plan.lookTableActive() &&
          plan.toneCurveActive() && plan.baselineExposureActive());
    CHECK(plan.baselineScale() == 2.0f);

    // A fixed set of camera RGB pixels exercising negative, HDR-ish and
    // ordinary values. All are finite.
    const float inputs[][3] = {
        {30000.0f, 12000.0f, 8000.0f},   {40000.0f, 20000.0f, 10000.0f},
        {-4000.0f, 1000.0f, 1000.0f},    {0.0f, 0.0f, 0.0f},
        {65535.0f, 65535.0f, 65535.0f},  {70000.0f, -500.0f, 42000.0f},
        {123.5f, 456.25f, 789.125f},     {1000.0f, 30000.0f, 2000.0f},
        {1000.0f, 500.0f, 65000.0f}};
    const std::size_t count = sizeof(inputs) / sizeof(inputs[0]);

    // --- applyComplete == applyCameraRgb then applyWorkingSpaceStep2 -------
    float complete_results[9][3]{};
    for (std::size_t i = 0; i < count; ++i) {
        float cr = inputs[i][0];
        float cg = inputs[i][1];
        float cb = inputs[i][2];
        CHECK(applyComplete(plan, cr, cg, cb) == DcpApplyStatus::Ok);
        CHECK(std::isfinite(cr) && std::isfinite(cg) && std::isfinite(cb));

        float sr = inputs[i][0];
        float sg = inputs[i][1];
        float sb = inputs[i][2];
        CHECK(applyCameraRgb(plan, sr, sg, sb) == DcpApplyStatus::Ok);
        CHECK(applyWorkingSpaceStep2(plan, sr, sg, sb) == DcpApplyStatus::Ok);
        CHECK(cr == sr && cg == sg && cb == sb);
        complete_results[i][0] = cr;
        complete_results[i][1] = cg;
        complete_results[i][2] = cb;
    }

    // --- Prepare once, reuse: repeated calls are deterministic ---------------
    for (int repeat = 0; repeat < 3; ++repeat) {
        for (std::size_t i = 0; i < count; ++i) {
            float r = inputs[i][0];
            float g = inputs[i][1];
            float b = inputs[i][2];
            CHECK(applyComplete(plan, r, g, b) == DcpApplyStatus::Ok);
            CHECK(r == complete_results[i][0] && g == complete_results[i][1] &&
                  b == complete_results[i][2]);
        }
    }

    // A freshly prepared plan and a copy of the plan produce identical values.
    {
        DcpPreparedProfile fresh;
        CHECK(prepareDcpApply(md, in, fresh) == DcpApplyStatus::Ok);
        DcpPreparedProfile copy(plan);
        for (std::size_t i = 0; i < count; ++i) {
            float fr = inputs[i][0];
            float fg = inputs[i][1];
            float fb = inputs[i][2];
            CHECK(applyComplete(fresh, fr, fg, fb) == DcpApplyStatus::Ok);
            CHECK(fr == complete_results[i][0] && fg == complete_results[i][1] &&
                  fb == complete_results[i][2]);
            float cr = inputs[i][0];
            float cg = inputs[i][1];
            float cb = inputs[i][2];
            CHECK(applyComplete(copy, cr, cg, cb) == DcpApplyStatus::Ok);
            CHECK(cr == complete_results[i][0] && cg == complete_results[i][1] &&
                  cb == complete_results[i][2]);
        }
        // Move assignment carries the same prepared state; the moved-from
        // source is reset to the default (not prepared) state and must not
        // silently apply a plan whose tables/LUT were moved away.
        DcpPreparedProfile moved;
        CHECK(prepareDcpApply(md, in, moved) == DcpApplyStatus::Ok);
        moved = std::move(fresh);
        CHECK(moved.valid());
        CHECK(moved.hueSatMapActive() && moved.lookTableActive() &&
              moved.toneCurveActive() && moved.baselineExposureActive());
        CHECK(moved.needStep2());
        CHECK(moved.baselineScale() == 2.0f);
        CHECK(moved.workingSpaceIsProPhoto() == plan.workingSpaceIsProPhoto());
        float mr = inputs[0][0];
        float mg = inputs[0][1];
        float mb = inputs[0][2];
        CHECK(applyComplete(moved, mr, mg, mb) == DcpApplyStatus::Ok);
        CHECK(mr == complete_results[0][0] && mg == complete_results[0][1] &&
              mb == complete_results[0][2]);
        checkMovedFromReset(fresh, __LINE__);

        // Self-move assignment is a no-op: the plan stays valid and works.
        DcpPreparedProfile& self = moved;
        moved = std::move(self);
        CHECK(moved.valid() && moved.hueSatMapActive() &&
              moved.lookTableActive() && moved.toneCurveActive() &&
              moved.baselineExposureActive());
        mr = inputs[0][0];
        mg = inputs[0][1];
        mb = inputs[0][2];
        CHECK(applyComplete(moved, mr, mg, mb) == DcpApplyStatus::Ok);
        CHECK(mr == complete_results[0][0] && mg == complete_results[0][1] &&
              mb == complete_results[0][2]);

        // Move construction: target gets the prepared state, source resets.
        DcpPreparedProfile move_source;
        CHECK(prepareDcpApply(md, in, move_source) == DcpApplyStatus::Ok);
        DcpPreparedProfile move_target(std::move(move_source));
        CHECK(move_target.valid() && move_target.hueSatMapActive() &&
              move_target.lookTableActive() && move_target.toneCurveActive() &&
              move_target.baselineExposureActive());
        CHECK(move_target.baselineScale() == 2.0f);
        for (std::size_t i = 0; i < count; ++i) {
            float tr = inputs[i][0];
            float tg = inputs[i][1];
            float tb = inputs[i][2];
            CHECK(applyComplete(move_target, tr, tg, tb) == DcpApplyStatus::Ok);
            CHECK(tr == complete_results[i][0] && tg == complete_results[i][1] &&
                  tb == complete_results[i][2]);
        }
        checkMovedFromReset(move_source, __LINE__);
    }

    // --- Tile API: contiguous stride=0 and padded stride ---------------------
    for (std::size_t stride_choice : {std::size_t(0), std::size_t(5)}) {
        const std::size_t width = 3;
        const std::size_t height = 3;
        const std::size_t stride = stride_choice == 0 ? width : stride_choice;
        const std::size_t padding = stride - width;
        const float sentinel = -7777.25f;
        std::vector<float> r(height * stride, sentinel);
        std::vector<float> g(height * stride, sentinel);
        std::vector<float> b(height * stride, sentinel);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * 3 + x;
                r[y * stride + x] = inputs[i][0];
                g[y * stride + x] = inputs[i][1];
                b[y * stride + x] = inputs[i][2];
            }
        }

        DcpTile tile;
        tile.r = r.data();
        tile.g = g.data();
        tile.b = b.data();
        tile.width = width;
        tile.height = height;
        tile.stride = stride_choice;

        CHECK(applyCameraRgbTile(plan, tile) == DcpApplyStatus::Ok);
        // Verify against per-pixel applyCameraRgb on the original inputs.
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * 3 + x;
                float pr = inputs[i][0];
                float pg = inputs[i][1];
                float pb = inputs[i][2];
                CHECK(applyCameraRgb(plan, pr, pg, pb) == DcpApplyStatus::Ok);
                CHECK(r[y * stride + x] == pr);
                CHECK(g[y * stride + x] == pg);
                CHECK(b[y * stride + x] == pb);
            }
        }
        // Padding untouched.
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t p = width; p < stride; ++p) {
                CHECK(r[y * stride + p] == sentinel);
                CHECK(g[y * stride + p] == sentinel);
                CHECK(b[y * stride + p] == sentinel);
            }
        }
        CHECK(padding == stride - width);

        // Step2 on the same tile after apply, then compare with applyComplete.
        CHECK(applyWorkingSpaceStep2Tile(plan, tile) == DcpApplyStatus::Ok);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * 3 + x;
                CHECK(r[y * stride + x] == complete_results[i][0]);
                CHECK(g[y * stride + x] == complete_results[i][1]);
                CHECK(b[y * stride + x] == complete_results[i][2]);
            }
        }
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t p = width; p < stride; ++p) {
                CHECK(r[y * stride + p] == sentinel);
                CHECK(g[y * stride + p] == sentinel);
                CHECK(b[y * stride + p] == sentinel);
            }
        }

        // Complete tile from the original inputs.
        std::vector<float> cr(height * stride, sentinel);
        std::vector<float> cg(height * stride, sentinel);
        std::vector<float> cb(height * stride, sentinel);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * 3 + x;
                cr[y * stride + x] = inputs[i][0];
                cg[y * stride + x] = inputs[i][1];
                cb[y * stride + x] = inputs[i][2];
            }
        }
        DcpTile complete_tile;
        complete_tile.r = cr.data();
        complete_tile.g = cg.data();
        complete_tile.b = cb.data();
        complete_tile.width = width;
        complete_tile.height = height;
        complete_tile.stride = stride_choice;
        CHECK(applyCompleteTile(plan, complete_tile) == DcpApplyStatus::Ok);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * 3 + x;
                CHECK(cr[y * stride + x] == complete_results[i][0]);
                CHECK(cg[y * stride + x] == complete_results[i][1]);
                CHECK(cb[y * stride + x] == complete_results[i][2]);
            }
        }
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t p = width; p < stride; ++p) {
                CHECK(cr[y * stride + p] == sentinel);
                CHECK(cg[y * stride + p] == sentinel);
                CHECK(cb[y * stride + p] == sentinel);
            }
        }
    }

    // --- Zero-size tiles are Ok no-ops (even with null pointers) -------------
    {
        DcpTile zero;
        zero.width = 0;
        zero.height = 5;
        CHECK(applyCameraRgbTile(plan, zero) == DcpApplyStatus::Ok);
        zero.width = 5;
        zero.height = 0;
        CHECK(applyWorkingSpaceStep2Tile(plan, zero) == DcpApplyStatus::Ok);
        CHECK(applyCompleteTile(plan, zero) == DcpApplyStatus::Ok);
    }

    // --- Invalid tile layouts: InvalidArgument and no writes -----------------
    {
        float r[4] = {1.0f, 2.0f, 3.0f, 4.0f};
        float g[4] = {10.0f, 20.0f, 30.0f, 40.0f};
        float b[4] = {100.0f, 200.0f, 300.0f, 400.0f};
        DcpTile tile;
        tile.r = r;
        tile.g = g;
        tile.b = b;
        tile.width = 2;
        tile.height = 2;
        tile.stride = 0; // == width, valid

        DcpTile bad = tile;
        bad.g = nullptr;
        CHECK(applyCameraRgbTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(applyWorkingSpaceStep2Tile(plan, bad) ==
              DcpApplyStatus::InvalidArgument);
        CHECK(applyCompleteTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f && r[3] == 4.0f);

        bad = tile;
        bad.stride = 1; // < width
        CHECK(applyCameraRgbTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f);

        bad = tile;
        bad.width = 2;
        bad.height = static_cast<std::size_t>(-1);
        bad.stride = static_cast<std::size_t>(-1) / 2 + 3;
        CHECK(applyCameraRgbTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f);

        // Documented conservative layout rule (F3): the whole height*stride
        // span must be representable in size_t. width=1, height=2,
        // stride=SIZE_MAX/2+1 (2^63 on 64-bit) has a representable last row
        // end (stride+1) but overflows height*stride, so it is rejected with
        // InvalidArgument before any pointer is dereferenced.
        bad = tile;
        bad.width = 1;
        bad.height = 2;
        bad.stride = std::numeric_limits<std::size_t>::max() / 2 + 1;
        CHECK(applyCameraRgbTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(applyWorkingSpaceStep2Tile(plan, bad) ==
              DcpApplyStatus::InvalidArgument);
        CHECK(applyCompleteTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f);
        // Same stride with three rows: height*stride overflows as well.
        bad.height = 3;
        CHECK(applyCameraRgbTile(plan, bad) == DcpApplyStatus::InvalidArgument);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f);

        // Default plan => NotPrepared before layout checks, no writes.
        DcpPreparedProfile invalid_plan;
        CHECK(applyCameraRgbTile(invalid_plan, tile) ==
              DcpApplyStatus::NotPrepared);
        CHECK(r[0] == 1.0f && g[0] == 10.0f && b[0] == 100.0f);
    }

    // --- Any non-finite sample rejects the whole tile without partial writes -
    {
        const std::size_t width = 3;
        const std::size_t height = 2;
        const std::size_t stride = 4;
        const float sentinel = -9999.5f;
        std::vector<float> r(height * stride, sentinel);
        std::vector<float> g(height * stride, sentinel);
        std::vector<float> b(height * stride, sentinel);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const std::size_t i = y * stride + x;
                r[i] = 1000.0f * static_cast<float>(i + 1);
                g[i] = 2000.0f;
                b[i] = 3000.0f;
            }
        }
        // Put NaN in the last valid sample of the last row.
        r[1 * stride + 2] = kFloatNaN;
        const std::vector<float> r_before = r;
        const std::vector<float> g_before = g;
        const std::vector<float> b_before = b;
        DcpTile tile;
        tile.r = r.data();
        tile.g = g.data();
        tile.b = b.data();
        tile.width = width;
        tile.height = height;
        tile.stride = stride;
        CHECK(applyCameraRgbTile(plan, tile) == DcpApplyStatus::InvalidInput);
        CHECK(sameFloatBits(r, r_before) && sameFloatBits(g, g_before) &&
              sameFloatBits(b, b_before));
        CHECK(applyWorkingSpaceStep2Tile(plan, tile) ==
              DcpApplyStatus::InvalidInput);
        CHECK(sameFloatBits(r, r_before) && sameFloatBits(g, g_before) &&
              sameFloatBits(b, b_before));
        CHECK(applyCompleteTile(plan, tile) == DcpApplyStatus::InvalidInput);
        CHECK(sameFloatBits(r, r_before) && sameFloatBits(g, g_before) &&
              sameFloatBits(b, b_before));
    }

    // --- Tile finite overflow -> NonFiniteResult (discard output) ------------
    {
        Matrix small = {{{0.25, 0.0, 0.0}, {0.0, 0.25, 0.0}, {0.0, 0.0, 0.25}}};
        DcpPrepareInput huge_in =
            baseInput(workingSpaceFromMatrix(small, false));
        huge_in.settings = settings(false, false, false, false);
        DcpPreparedProfile huge_plan;
        CHECK(prepareDcpApply(singleMetadata(kC1), huge_in, huge_plan) ==
              DcpApplyStatus::Ok);
        float r[2] = {1.0f, kFloatMax};
        float g[2] = {1.0f, kFloatMax};
        float b[2] = {1.0f, kFloatMax};
        DcpTile tile;
        tile.r = r;
        tile.g = g;
        tile.b = b;
        tile.width = 2;
        tile.height = 1;
        tile.stride = 0;
        CHECK(applyCameraRgbTile(huge_plan, tile) ==
              DcpApplyStatus::NonFiniteResult);
    }

    // --- Camera-only (HueSat) profile: step2 needStep2=false is a no-op ------
    {
        DcpMetadata hue_only = singleMetadata(kC1);
        hue_only = withHueSat(
            hue_only, constantHueSat(6, 2, 1, hs(0.0f, 0.5f, 1.0f)));
        DcpPrepareInput hue_in = baseInput(proPhotoWorkingSpace());
        DcpPreparedProfile hue_plan;
        CHECK(prepareDcpApply(hue_only, hue_in, hue_plan) == DcpApplyStatus::Ok);
        CHECK(hue_plan.hueSatMapActive());
        CHECK(!hue_plan.needStep2());
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyWorkingSpaceStep2(hue_plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK(r == 30000.0f && g == 12000.0f && b == 8000.0f);
        float cr = 30000.0f;
        float cg = 12000.0f;
        float cb = 8000.0f;
        CHECK(applyComplete(hue_plan, cr, cg, cb) == DcpApplyStatus::Ok);
        CHECK(applyCameraRgb(hue_plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK(cr == r && cg == g && cb == b);
    }
}

// ===========================================================================
// Forward matrix / preferred illuminant / HueSat temperature selection
// ===========================================================================

void testForwardMatrixAndPreferred()
{
    // Dual-illuminant profile with both colour and forward matrices and
    // two HueSat tables (constant tables for predictable pixel results).
    DcpMetadata md = dualMetadata(kC1, kC2);
    md = withForward(md, kF1, kF2);
    md = withHueSat(md, constantHueSat(6, 2, 1, hs(0.0f, 0.5f, 1.0f)));
    md.hue_sat_map->data2 =
        std::vector<HsbModify>(12, hs(30.0f, 0.75f, 2.0f));

    const DcpPrepareInput base_pp = baseInput(proPhotoWorkingSpace());

    // --- Forward-matrix selection follows the requested look switch even
    //     when no LookTable exists (ART apply semantics) --------------------
    {
        // Remove HueSat and LookTable: only colour/forward matrices remain.
        DcpMetadata mats_only = md;
        mats_only.hue_sat_map.reset();
        DcpPrepareInput in = base_pp;
        in.preferred_illuminant = 1;
        in.settings = settings(false, true, false, false); // look requested
        DcpPreparedProfile with_look_flag;
        CHECK(prepareDcpApply(mats_only, in, with_look_flag) ==
              DcpApplyStatus::Ok);
        CHECK(!with_look_flag.hasLookTable());
        CHECK(!with_look_flag.lookTableActive());
        CHECK(!with_look_flag.hueSatMapActive());
        DcpXyzCamResult fwd_cam{};
        CHECK(makeXyzCam(mats_only, in.white_balance, in.pre_mul,
                         in.cam_wb_matrix, 1, true, fwd_cam) ==
              DcpColorStatus::Ok);
        CHECK(with_look_flag.cameraToXyz() == fwd_cam.camera_to_xyz);

        in.settings = settings(false, false, false, false); // look off
        DcpPreparedProfile no_look_flag;
        CHECK(prepareDcpApply(mats_only, in, no_look_flag) ==
              DcpApplyStatus::Ok);
        DcpXyzCamResult nofwd_cam{};
        CHECK(makeXyzCam(mats_only, in.white_balance, in.pre_mul,
                         in.cam_wb_matrix, 1, false, nofwd_cam) ==
              DcpColorStatus::Ok);
        CHECK(no_look_flag.cameraToXyz() == nofwd_cam.camera_to_xyz);
        // ForwardMatrix path must differ from the ColorMatrix/Bradford path.
        CHECK(with_look_flag.cameraToXyz() != no_look_flag.cameraToXyz());
    }

    // --- Fast path (hue off, look off) never uses forward matrices ----------
    for (int preferred : {1, 2}) {
        DcpPrepareInput in = base_pp;
        in.preferred_illuminant = preferred;
        in.settings = settings(false, false, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        DcpXyzCamResult cam{};
        CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                         preferred, false, cam) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() == cam.camera_to_xyz);
        CHECK(plan.whiteXy() == cam.white_xy);
        // Forward matrices exist and differ, yet they must not be used here.
        DcpXyzCamResult cam_fwd{};
        CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                         preferred, true, cam_fwd) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() != cam_fwd.camera_to_xyz);
        // Forward pixels would differ too: the fast path uses cam (no fwd).
        const Triple pixel = {30000.0, 12000.0, 8000.0};
        const Triple expected =
            ref::mul(ref::multiply(ref::asMatrix(prophoto_xyz), cam.camera_to_xyz),
                     pixel);
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("fast path preferred", r, g, b, expected, 5e-5);
    }

    // Preferred 1 and 2 pick different matrices; results must differ.
    {
        DcpPrepareInput in1 = base_pp;
        in1.preferred_illuminant = 1;
        in1.settings = settings(false, false, false, false);
        DcpPreparedProfile p1;
        DcpPrepareInput in2 = in1;
        in2.preferred_illuminant = 2;
        DcpPreparedProfile p2;
        CHECK(prepareDcpApply(md, in1, p1) == DcpApplyStatus::Ok);
        CHECK(prepareDcpApply(md, in2, p2) == DcpApplyStatus::Ok);
        CHECK(p1.cameraToXyz() != p2.cameraToXyz());
    }

    // --- Slow path (HueSat requested & active) uses forward matrices --------
    for (int preferred : {1, 2}) {
        DcpPrepareInput in = base_pp;
        in.preferred_illuminant = preferred;
        in.settings = settings(true, false, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        CHECK(plan.hueSatMapActive());
        DcpXyzCamResult cam{};
        CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                         preferred, true, cam) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() == cam.camera_to_xyz);
        DcpXyzCamResult cam_nofwd{};
        CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                         preferred, false, cam_nofwd) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() != cam_nofwd.camera_to_xyz);

        // Pixel expectation: preferred == 2 uses data2 table via
        // makeHueSatMap; preferred == 1 uses data1.
        DcpTableInfo info{};
        CHECK(makeHueSatTableInfo(*md.hue_sat_map, info) == DcpTablesStatus::Ok);
        const std::vector<HsbModify> base =
            makeHueSatMap(md, in.white_balance.temperature, preferred);
        CHECK(base[0].sat_scale == (preferred == 1 ? 0.5f : 0.75f));
        CHECK(base[0].hue_shift == (preferred == 1 ? 0.0f : 30.0f));
        CHECK(base[0].val_scale == (preferred == 1 ? 1.0f : 2.0f));
        const Triple camera = {30000.0, 12000.0, 8000.0};
        const Triple expected =
            ref::applyHueSatRef(cam, camera, ref::asMatrix(prophoto_xyz),
                                kProphotoXyzFlat, kXyzProphotoFlat, info, base);
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("slow path preferred", r, g, b, expected, 5e-5);
    }

    // Preferred 1 vs 2 outputs differ for the same camera pixel.
    {
        DcpPrepareInput in = base_pp;
        in.settings = settings(true, false, false, false);
        in.preferred_illuminant = 1;
        DcpPreparedProfile p1;
        CHECK(prepareDcpApply(md, in, p1) == DcpApplyStatus::Ok);
        in.preferred_illuminant = 2;
        DcpPreparedProfile p2;
        CHECK(prepareDcpApply(md, in, p2) == DcpApplyStatus::Ok);
        float r1 = 30000.0f;
        float g1 = 12000.0f;
        float b1 = 8000.0f;
        float r2 = 30000.0f;
        float g2 = 12000.0f;
        float b2 = 8000.0f;
        CHECK(applyCameraRgb(p1, r1, g1, b1) == DcpApplyStatus::Ok);
        CHECK(applyCameraRgb(p2, r2, g2, b2) == DcpApplyStatus::Ok);
        CHECK(std::fabs(static_cast<double>(r1) - r2) +
                  std::fabs(static_cast<double>(g1) - g2) +
                  std::fabs(static_cast<double>(b1) - b2) >
              1.0);
    }

    // --- preferred 0 / other values = automatic temperature interpolation ---
    for (int preferred : {0, 3, 42, -1}) {
        DcpPrepareInput in = base_pp;
        in.preferred_illuminant = preferred;
        in.settings = settings(true, false, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(md, in, plan) == DcpApplyStatus::Ok);
        DcpXyzCamResult cam{};
        CHECK(makeXyzCam(md, in.white_balance, in.pre_mul, in.cam_wb_matrix,
                         preferred, true, cam) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() == cam.camera_to_xyz);
        DcpTableInfo info{};
        CHECK(makeHueSatTableInfo(*md.hue_sat_map, info) == DcpTablesStatus::Ok);
        const std::vector<HsbModify> base =
            makeHueSatMap(md, in.white_balance.temperature, preferred);
        // 4000 K lies strictly between 2850 K and 6500 K: the automatic
        // reciprocal-temperature mix must be strictly between both tables.
        CHECK(base[0].hue_shift > 0.0f && base[0].hue_shift < 30.0f);
        CHECK(base[0].sat_scale > 0.5f && base[0].sat_scale < 0.75f);
        CHECK(base[0].val_scale > 1.0f && base[0].val_scale < 2.0f);
        const Triple camera = {30000.0, 12000.0, 8000.0};
        const Triple expected =
            ref::applyHueSatRef(cam, camera, ref::asMatrix(prophoto_xyz),
                                kProphotoXyzFlat, kXyzProphotoFlat, info, base);
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("auto temperature", r, g, b, expected, 5e-5);
        // Auto interpolation must differ from both fixed endpoints.
        DcpPrepareInput endpoint = base_pp;
        endpoint.settings = settings(true, false, false, false);
        endpoint.preferred_illuminant = 1;
        DcpPreparedProfile fixed1;
        CHECK(prepareDcpApply(md, endpoint, fixed1) == DcpApplyStatus::Ok);
        float fr = 30000.0f;
        float fg = 12000.0f;
        float fb = 8000.0f;
        CHECK(applyCameraRgb(fixed1, fr, fg, fb) == DcpApplyStatus::Ok);
        CHECK(std::fabs(static_cast<double>(fr) - r) +
                  std::fabs(static_cast<double>(fg) - g) +
                  std::fabs(static_cast<double>(fb) - b) >
              1.0);
    }

    // Auto endpoints: wb <= 2850 K selects data1 + first matrices (same as
    // preferred 1); wb >= 6500 K selects data2 + second matrices (preferred 2).
    {
        DcpPrepareInput in = base_pp;
        in.settings = settings(true, false, false, false);
        in.white_balance = wb(2000.0);
        in.preferred_illuminant = 0;
        DcpPreparedProfile auto_lo;
        CHECK(prepareDcpApply(md, in, auto_lo) == DcpApplyStatus::Ok);
        in.preferred_illuminant = 1;
        DcpPreparedProfile fixed_lo;
        CHECK(prepareDcpApply(md, in, fixed_lo) == DcpApplyStatus::Ok);
        CHECK(auto_lo.cameraToXyz() == fixed_lo.cameraToXyz());
        float ar = 30000.0f;
        float ag = 12000.0f;
        float ab = 8000.0f;
        float fr = 30000.0f;
        float fg = 12000.0f;
        float fb = 8000.0f;
        CHECK(applyCameraRgb(auto_lo, ar, ag, ab) == DcpApplyStatus::Ok);
        CHECK(applyCameraRgb(fixed_lo, fr, fg, fb) == DcpApplyStatus::Ok);
        CHECK(ar == fr && ag == fg && ab == fb);

        in.white_balance = wb(9000.0);
        in.preferred_illuminant = 0;
        DcpPreparedProfile auto_hi;
        CHECK(prepareDcpApply(md, in, auto_hi) == DcpApplyStatus::Ok);
        in.preferred_illuminant = 2;
        DcpPreparedProfile fixed_hi;
        CHECK(prepareDcpApply(md, in, fixed_hi) == DcpApplyStatus::Ok);
        CHECK(auto_hi.cameraToXyz() == fixed_hi.cameraToXyz());
        ar = 30000.0f;
        ag = 12000.0f;
        ab = 8000.0f;
        fr = 30000.0f;
        fg = 12000.0f;
        fb = 8000.0f;
        CHECK(applyCameraRgb(auto_hi, ar, ag, ab) == DcpApplyStatus::Ok);
        CHECK(applyCameraRgb(fixed_hi, fr, fg, fb) == DcpApplyStatus::Ok);
        CHECK(ar == fr && ag == fg && ab == fb);
        // The two temperature endpoints give different matrix + table pairs.
        CHECK(auto_lo.cameraToXyz() != auto_hi.cameraToXyz());
        CHECK(!(ar == 30000.0f && ag == 12000.0f && ab == 8000.0f));
    }

    // Second illuminant sentinel 0xFFFF: data2 / ColorMatrix2 are ignored.
    // preferred 2 falls back to data1 for the HueSat table (makeHueSatMap),
    // while ForwardMatrix2 (which ART activates from tag presence alone) is
    // still the forward matrix chosen by makeXyzCam.
    {
        DcpMetadata sentinel = md;
        sentinel.calibration_illuminant_2 = std::uint16_t(0xFFFF);
        sentinel.temperature_2 = 0.0;
        DcpPrepareInput in = base_pp;
        in.preferred_illuminant = 2;
        in.settings = settings(true, false, false, false);
        DcpPreparedProfile plan;
        CHECK(prepareDcpApply(sentinel, in, plan) == DcpApplyStatus::Ok);
        DcpXyzCamResult cam{};
        CHECK(makeXyzCam(sentinel, in.white_balance, in.pre_mul,
                         in.cam_wb_matrix, 2, true, cam) == DcpColorStatus::Ok);
        CHECK(plan.cameraToXyz() == cam.camera_to_xyz);
        // Without an active second colour matrix, preferred 2 must keep
        // ColorMatrix1 in the forward formula; the result differs from the
        // dual-illuminant profile's preferred-2 camera matrix.
        DcpPrepareInput in_dual = in;
        DcpPreparedProfile dual_plan;
        CHECK(prepareDcpApply(md, in_dual, dual_plan) == DcpApplyStatus::Ok);
        CHECK(plan.cameraToXyz() != dual_plan.cameraToXyz());

        DcpTableInfo info{};
        CHECK(makeHueSatTableInfo(*sentinel.hue_sat_map, info) ==
              DcpTablesStatus::Ok);
        const std::vector<HsbModify> base =
            makeHueSatMap(sentinel, in.white_balance.temperature, 2);
        CHECK(base[0].sat_scale == 0.5f);
        CHECK(base[0].hue_shift == 0.0f);
        const Triple camera = {30000.0, 12000.0, 8000.0};
        const Triple expected =
            ref::applyHueSatRef(cam, camera, ref::asMatrix(prophoto_xyz),
                                kProphotoXyzFlat, kXyzProphotoFlat, info, base);
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyCameraRgb(plan, r, g, b) == DcpApplyStatus::Ok);
        CHECK_TRIPLE("sentinel preferred 2 fallback", r, g, b, expected, 5e-5);
    }
}

// ===========================================================================
// Preparation errors: explicit statuses and out unchanged
// ===========================================================================

void testPrepareErrors()
{
    DcpPreparedProfile good;
    const DcpPrepareInput good_in = baseInput(proPhotoWorkingSpace());
    CHECK(prepareDcpApply(fullMetadata(), good_in, good) == DcpApplyStatus::Ok);
    CHECK(good.valid());
    CHECK(good.needStep2());

    // --- ColorMatrix1 ------------------------------------------------------
    {
        DcpMetadata md; // default-initialised: all-zero matrix
        CHECK_PREPARE_ERROR("empty metadata", md, good_in,
                            DcpApplyStatus::NoColorMatrix, good);
        md = singleMetadata(kC1);
        md.color_matrix_1 = DcpMatrix3{};
        CHECK_PREPARE_ERROR("zero ColorMatrix1", md, good_in,
                            DcpApplyStatus::NoColorMatrix, good);
        md = singleMetadata(kC1);
        md.color_matrix_1.values[4] = kNaN;
        CHECK_PREPARE_ERROR("NaN ColorMatrix1", md, good_in,
                            DcpApplyStatus::InvalidInput, good);
        md = singleMetadata(kC1);
        md.color_matrix_1.values[0] = kInf;
        CHECK_PREPARE_ERROR("Inf ColorMatrix1", md, good_in,
                            DcpApplyStatus::InvalidInput, good);
        const Matrix singular = {{{1.0, 2.0, 3.0},
                                  {1.0, 2.0, 3.0},
                                  {4.0, 5.0, 6.0}}};
        md = singleMetadata(singular);
        CHECK_PREPARE_ERROR("singular ColorMatrix1", md, good_in,
                            DcpApplyStatus::SingularMatrix, good);
    }

    // --- White balance, pre_mul, cam_wb_matrix -----------------------------
    {
        DcpPrepareInput in = good_in;
        in.white_balance.temperature = kNaN;
        CHECK_PREPARE_ERROR("NaN WB temperature", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.white_balance.temperature = -kInf;
        CHECK_PREPARE_ERROR("-Inf WB temperature", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.white_balance.multipliers = {kWbMultipliers[0], kInf,
                                        kWbMultipliers[2]};
        CHECK_PREPARE_ERROR("Inf WB multiplier", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.white_balance.multipliers = {kNaN, 1.0, 1.0};
        CHECK_PREPARE_ERROR("NaN WB multiplier", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.pre_mul = {1.0, 0.0, 1.0};
        CHECK_PREPARE_ERROR("zero pre_mul entry", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.pre_mul = {1.0, kInf, 1.0};
        CHECK_PREPARE_ERROR("Inf pre_mul entry", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.cam_wb_matrix = Matrix{};
        CHECK_PREPARE_ERROR("zero cam_wb_matrix", singleMetadata(kC1), in,
                            DcpApplyStatus::SingularMatrix, good);
        in = good_in;
        in.cam_wb_matrix[1] = in.cam_wb_matrix[0];
        CHECK_PREPARE_ERROR("singular cam_wb_matrix", singleMetadata(kC1), in,
                            DcpApplyStatus::SingularMatrix, good);
        in = good_in;
        in.cam_wb_matrix[0][0] = kNaN;
        CHECK_PREPARE_ERROR("NaN cam_wb_matrix", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
    }

    // --- Working-space matrices --------------------------------------------
    {
        const Matrix singular = {{{1.0, 2.0, 3.0},
                                  {1.0, 2.0, 3.0},
                                  {4.0, 5.0, 6.0}}};
        DcpPrepareInput in = good_in;
        in.working_space.matrix[1][1] = kNaN;
        CHECK_PREPARE_ERROR("NaN working-space matrix", singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.working_space.inverse_matrix[0][2] = kInf;
        CHECK_PREPARE_ERROR("Inf working-space inverse",
                            singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
        in = good_in;
        in.working_space.matrix = Matrix{};
        CHECK_PREPARE_ERROR("zero working-space matrix", singleMetadata(kC1),
                            in, DcpApplyStatus::SingularMatrix, good);
        in = good_in;
        in.working_space.matrix = singular;
        CHECK_PREPARE_ERROR("singular working-space matrix",
                            singleMetadata(kC1), in,
                            DcpApplyStatus::SingularMatrix, good);
        in = good_in;
        in.working_space.inverse_matrix = singular;
        CHECK_PREPARE_ERROR("singular working-space inverse",
                            singleMetadata(kC1), in,
                            DcpApplyStatus::SingularMatrix, good);
        in = good_in;
        in.working_space = DcpWorkingSpace{}; // zero-initialised default
        CHECK_PREPARE_ERROR("default working space", singleMetadata(kC1), in,
                            DcpApplyStatus::SingularMatrix, good);
        // Finite double entry that overflows when converted to ART's float
        // working matrix -> InvalidInput.
        in = good_in;
        Matrix huge = kIdentity;
        huge[0][0] = 1.0e300;
        in.working_space.matrix = huge;
        in.working_space.inverse_matrix = kIdentity;
        CHECK_PREPARE_ERROR("working-space matrix float overflow",
                            singleMetadata(kC1), in,
                            DcpApplyStatus::InvalidInput, good);
    }

    // --- HueSatMap ---------------------------------------------------------
    {
        const HsbModify entry = hs(0.0f, 0.5f, 1.0f);
        DcpMetadata md = singleMetadata(kC1);
        md = withHueSat(md, hueSatMap(0, 2, 1, std::vector<HsbModify>(2, entry)));
        CHECK_PREPARE_ERROR("HueSat dims h=0", md, good_in,
                            DcpApplyStatus::InvalidTableDimensions, good);
        md = singleMetadata(kC1);
        md = withHueSat(md, hueSatMap(6, 1, 1, std::vector<HsbModify>(6, entry)));
        CHECK_PREPARE_ERROR("HueSat dims sat=1", md, good_in,
                            DcpApplyStatus::InvalidTableDimensions, good);
        md = singleMetadata(kC1);
        md = withHueSat(md, hueSatMap(6, 2, 1, std::vector<HsbModify>(11, entry)));
        CHECK_PREPARE_ERROR("HueSat size mismatch", md, good_in,
                            DcpApplyStatus::TableSizeMismatch, good);
        md = singleMetadata(kC1);
        md = withHueSat(md, constantHueSat(6, 2, 1, entry));
        md.hue_sat_map->data1[7].sat_scale = kFloatNaN;
        CHECK_PREPARE_ERROR("HueSat NaN entry", md, good_in,
                            DcpApplyStatus::InvalidTableData, good);
        md = singleMetadata(kC1);
        md = withHueSat(md, constantHueSat(6, 2, 1, entry));
        md.hue_sat_map->data1[2].hue_shift = kFloatInf;
        CHECK_PREPARE_ERROR("HueSat Inf entry", md, good_in,
                            DcpApplyStatus::InvalidTableData, good);

        // Ignored when the HueSat switch is off.
        DcpMetadata malformed_full = fullMetadata();
        malformed_full.hue_sat_map =
            hueSatMap(6, 2, 1, std::vector<HsbModify>(11, entry));
        DcpPrepareInput off = good_in;
        off.settings = settings(false, true, true, true);
        DcpPreparedProfile ignored;
        CHECK(prepareDcpApply(malformed_full, off, ignored) ==
              DcpApplyStatus::Ok);
        CHECK(ignored.valid());
        CHECK(ignored.hasHueSatMap());
        CHECK(!ignored.hueSatMapActive());

        // data2 with NaN is only used when it participates in the base table:
        // automatic interpolation at 4000 K (and preferred 2) fail,
        // preferred 1 / a sentinel second illuminant ignore data2.
        DcpMetadata dual = dualMetadata(kC1, kC2);
        dual = withHueSat(dual, constantHueSat(6, 2, 1, entry));
        dual.hue_sat_map->data2 =
            std::vector<HsbModify>(12, hs(30.0f, 0.75f, 2.0f));
        dual.hue_sat_map->data2->at(0).sat_scale = kFloatNaN;
        DcpPrepareInput hue_only = good_in;
        hue_only.settings = settings(true, false, false, false);
        CHECK_PREPARE_ERROR("HueSat data2 NaN auto", dual, hue_only,
                            DcpApplyStatus::InvalidTableData, good);
        hue_only.preferred_illuminant = 2;
        CHECK_PREPARE_ERROR("HueSat data2 NaN preferred 2", dual, hue_only,
                            DcpApplyStatus::InvalidTableData, good);
        hue_only.preferred_illuminant = 1;
        {
            DcpPreparedProfile p1;
            CHECK(prepareDcpApply(dual, hue_only, p1) == DcpApplyStatus::Ok);
            CHECK(p1.hueSatMapActive());
        }
        DcpMetadata dual_sentinel = dual;
        dual_sentinel.calibration_illuminant_2 = std::uint16_t(0xFFFF);
        dual_sentinel.temperature_2 = 0.0;
        hue_only.preferred_illuminant = 2;
        {
            DcpPreparedProfile p2;
            CHECK(prepareDcpApply(dual_sentinel, hue_only, p2) ==
                  DcpApplyStatus::Ok);
            CHECK(p2.hueSatMapActive());
        }
    }

    // --- LookTable ---------------------------------------------------------
    {
        const HsbModify entry = hs(0.0f, 1.0f, 1.0f);
        DcpMetadata md = singleMetadata(kC1);
        DcpLookTable table = lookTable(0, 2, 1, std::vector<HsbModify>(2, entry));
        md.look_table = table;
        CHECK_PREPARE_ERROR("LookTable dims h=0", md, good_in,
                            DcpApplyStatus::InvalidTableDimensions, good);
        md = singleMetadata(kC1);
        table = lookTable(6, 1, 1, std::vector<HsbModify>(6, entry));
        md.look_table = table;
        CHECK_PREPARE_ERROR("LookTable dims sat=1", md, good_in,
                            DcpApplyStatus::InvalidTableDimensions, good);
        md = singleMetadata(kC1);
        table = lookTable(6, 2, 1, std::vector<HsbModify>(11, entry));
        md.look_table = table;
        CHECK_PREPARE_ERROR("LookTable size mismatch", md, good_in,
                            DcpApplyStatus::TableSizeMismatch, good);
        md = singleMetadata(kC1);
        md.look_table = constantLook(6, 2, 1, hs(30.0f, 0.5f, 1.5f));
        md.look_table->data[4].val_scale = kFloatNaN;
        CHECK_PREPARE_ERROR("LookTable NaN entry", md, good_in,
                            DcpApplyStatus::InvalidTableData, good);
        md = singleMetadata(kC1);
        md.look_table = constantLook(6, 2, 1, hs(30.0f, 0.5f, 1.5f));
        md.look_table->data[4].hue_shift = kFloatInf;
        CHECK_PREPARE_ERROR("LookTable Inf entry", md, good_in,
                            DcpApplyStatus::InvalidTableData, good);

        // Ignored when the LookTable switch is off (even inside a full
        // profile with valid HueSat/tone/baseline).
        DcpMetadata malformed_full = fullMetadata();
        malformed_full.look_table =
            lookTable(6, 2, 1, std::vector<HsbModify>(11, entry));
        DcpPrepareInput off = good_in;
        off.settings = settings(true, false, true, true);
        DcpPreparedProfile ignored;
        CHECK(prepareDcpApply(malformed_full, off, ignored) ==
              DcpApplyStatus::Ok);
        CHECK(ignored.valid());
        CHECK(ignored.hasLookTable());
        CHECK(!ignored.lookTableActive());
    }

    // --- Tone curve --------------------------------------------------------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withTone(md, makeToneCurve({{0.0, 0.0}, {1.0, 0.2}, {0.5, 0.7}}));
        CHECK_PREPARE_ERROR("tone x not increasing", md, good_in,
                            DcpApplyStatus::InvalidToneCurve, good);
        md = singleMetadata(kC1);
        md = withTone(md, makeToneCurve({{0.0, 0.0}, {1.0, 0.2}}));
        md.tone_curve->points[1].y = kNaN;
        CHECK_PREPARE_ERROR("tone NaN y", md, good_in,
                            DcpApplyStatus::InvalidToneCurve, good);
        md = singleMetadata(kC1);
        md = withTone(md, makeToneCurve({{0.0, 0.0}, {1.0, 0.2}}));
        md.tone_curve->points[1].y = 1.2;
        CHECK_PREPARE_ERROR("tone y > 1", md, good_in,
                            DcpApplyStatus::InvalidToneCurve, good);
        md = singleMetadata(kC1);
        md = withTone(md, makeToneCurve({{0.0, 0.5}}));
        CHECK_PREPARE_ERROR("tone single point", md, good_in,
                            DcpApplyStatus::InvalidToneCurve, good);
        md = singleMetadata(kC1);
        md = withTone(md, makeToneCurve({{0.25, 0.0}, {0.25, 0.5}, {1.0, 1.0}}));
        CHECK_PREPARE_ERROR("tone duplicate x", md, good_in,
                            DcpApplyStatus::InvalidToneCurve, good);

        // Ignored when the tone switch is off.
        DcpMetadata malformed_full = fullMetadata();
        malformed_full.tone_curve =
            makeToneCurve({{0.0, 0.0}, {1.0, 0.2}, {0.5, 0.7}});
        DcpPrepareInput off = good_in;
        off.settings = settings(true, true, false, true);
        DcpPreparedProfile ignored;
        CHECK(prepareDcpApply(malformed_full, off, ignored) ==
              DcpApplyStatus::Ok);
        CHECK(ignored.valid());
        CHECK(ignored.hasToneCurve());
        CHECK(!ignored.toneCurveActive());

        // ART identity shortcut: all points x == y (even out of range) make
        // curve_is_linear true, so no validation/LUT build happens.
        DcpMetadata linear = singleMetadata(kC1);
        linear = withTone(linear, makeToneCurve({{0.0, 0.0}, {1.5, 1.5}}));
        DcpPreparedProfile p;
        CHECK(prepareDcpApply(linear, good_in, p) == DcpApplyStatus::Ok);
        CHECK(!p.hasToneCurve());
        CHECK(!p.toneCurveActive());
    }

    // --- Baseline exposure offset ------------------------------------------
    {
        DcpMetadata md = singleMetadata(kC1);
        md = withBaseline(md, kNaN);
        CHECK_PREPARE_ERROR("NaN baseline offset", md, good_in,
                            DcpApplyStatus::InvalidInput, good);
        md = singleMetadata(kC1);
        md = withBaseline(md, kInf);
        CHECK_PREPARE_ERROR("Inf baseline offset", md, good_in,
                            DcpApplyStatus::InvalidInput, good);
        md = singleMetadata(kC1);
        md = withBaseline(md, 1.0e10);
        CHECK_PREPARE_ERROR("baseline 2^offset float overflow", md, good_in,
                            DcpApplyStatus::InvalidInput, good);

        // Ignored when the baseline switch is off.
        DcpPrepareInput off = good_in;
        off.settings = settings(true, true, true, false);
        DcpMetadata nan_offset = withBaseline(singleMetadata(kC1), kNaN);
        DcpPreparedProfile ignored;
        CHECK(prepareDcpApply(nan_offset, off, ignored) == DcpApplyStatus::Ok);
        CHECK(ignored.valid());
        CHECK(ignored.hasBaselineExposureOffset());
        CHECK(!ignored.baselineExposureActive());
        CHECK(ignored.baselineScale() == 1.0f);

        // Very negative finite offset: 2^offset underflows to finite 0.0f,
        // which ART accepts (powf returns 0.0f, not Inf/NaN).
        DcpMetadata underflow = withBaseline(singleMetadata(kC1), -1000.0);
        DcpPreparedProfile under;
        CHECK(prepareDcpApply(underflow, good_in, under) == DcpApplyStatus::Ok);
        CHECK(under.baselineExposureActive());
        CHECK(under.baselineScale() == 0.0f);
        CHECK(under.needStep2());
    }

    // --- Illuminant interpolation errors ------------------------------------
    {
        DcpMetadata dual_bad = dualMetadata(kC1, kC2);
        dual_bad.temperature_2 = kNaN;
        CHECK_PREPARE_ERROR("NaN temperature_2 with dual matrices", dual_bad,
                            good_in, DcpApplyStatus::InvalidInterpolation, good);
        // preferred 1 drops the second matrix before interpolation, exactly
        // as makeXyzCam does, so the same metadata prepares fine.
        DcpPrepareInput pref1 = good_in;
        pref1.preferred_illuminant = 1;
        DcpPreparedProfile plan_pref1;
        CHECK(prepareDcpApply(dual_bad, pref1, plan_pref1) ==
              DcpApplyStatus::Ok);
        CHECK(plan_pref1.valid());
        DcpMetadata dual_neg = dualMetadata(kC1, kC2);
        dual_neg.temperature_1 = -5.0;
        CHECK_PREPARE_ERROR("negative temperature_1 with dual matrices",
                            dual_neg, good_in,
                            DcpApplyStatus::InvalidInterpolation, good);
        DcpMetadata dual_nan_c2 = dualMetadata(kC1, kC2);
        dual_nan_c2.color_matrix_2->values[3] = kInf;
        CHECK_PREPARE_ERROR("Inf ColorMatrix2 in dual mix", dual_nan_c2,
                            good_in, DcpApplyStatus::InvalidInput, good);
    }

    // --- Failed prepare into a fresh plan leaves it invalid ------------------
    {
        DcpPreparedProfile fresh;
        DcpMetadata empty;
        CHECK_PREPARE_ERROR("fresh plan error", empty, good_in,
                            DcpApplyStatus::NoColorMatrix, fresh);
        CHECK(!fresh.valid());
        CHECK(!fresh.needStep2());
        float r = 11.0f;
        float g = 22.0f;
        float b = 33.0f;
        CHECK(applyComplete(fresh, r, g, b) == DcpApplyStatus::NotPrepared);
        CHECK(r == 11.0f && g == 22.0f && b == 33.0f);
    }

    // The already-valid `good` plan still works after all failed attempts.
    {
        float r = 30000.0f;
        float g = 12000.0f;
        float b = 8000.0f;
        CHECK(applyComplete(good, r, g, b) == DcpApplyStatus::Ok);
        CHECK(std::isfinite(r) && std::isfinite(g) && std::isfinite(b));
        CHECK(good.valid());
        CHECK(good.hueSatMapActive());
    }
}

// ===========================================================================
// Optional real-world DCP preparation sanity (not part of default CTest)
// ===========================================================================

int scanRealDcpDirectory(const std::filesystem::path& dir)
{
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(dir, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            ec.clear();
            continue;
        }
        std::string extension = it->path().extension().string();
        for (char& c : extension) {
            c = static_cast<char>(
                std::tolower(static_cast<unsigned char>(c)));
        }
        if (extension == ".dcp") {
            files.push_back(it->path());
        }
    }
    if (ec) {
        std::fprintf(stderr, "dcp_apply_smoke: cannot scan %s: %s\n",
                     dir.string().c_str(), ec.message().c_str());
        return 1;
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        std::fprintf(stderr,
                     "dcp_apply_smoke: no .dcp files found under %s\n",
                     dir.string().c_str());
        return 1;
    }

    int parsed_ok = 0;
    int prepared_ok = 0;
    int apply_ok = 0;
    for (const std::filesystem::path& path : files) {
        std::ifstream stream(path, std::ios::binary);
        if (!stream) {
            std::fprintf(stderr, "dcp_apply_smoke: cannot open %s\n",
                         path.string().c_str());
            continue;
        }
        std::vector<std::uint8_t> bytes(
            (std::istreambuf_iterator<char>(stream)),
            std::istreambuf_iterator<char>());
        const DcpParseResult parsed =
            parseDcpMetadata(bytes.data(), bytes.size());
        ++g_checks;
        if (!parsed.ok()) {
            ++g_failures;
            std::fprintf(stderr, "dcp_apply_smoke: parse %s failed: %s\n",
                         path.filename().string().c_str(),
                         parsed.error.c_str());
            continue;
        }
        ++parsed_ok;
        DcpPrepareInput in;
        in.white_balance.temperature = 10000.0;
        in.white_balance.multipliers = {1.0, 1.0, 1.0};
        in.pre_mul = {1.0, 1.0, 1.0};
        in.cam_wb_matrix = kIdentity;
        in.preferred_illuminant = 0;
        in.working_space = proPhotoWorkingSpace();
        DcpPreparedProfile plan;
        const DcpApplyStatus status =
            prepareDcpApply(parsed.metadata, in, plan);
        ++g_checks;
        if (status != DcpApplyStatus::Ok || !plan.valid()) {
            ++g_failures;
            std::fprintf(stderr,
                         "dcp_apply_smoke: prepare %s failed: %s\n",
                         path.filename().string().c_str(),
                         dcpApplyStatusMessage(status));
            continue;
        }
        ++prepared_ok;
        const float probes[][3] = {{0.0f, 0.0f, 0.0f},
                                   {65535.0f, 65535.0f, 65535.0f},
                                   {40000.0f, 20000.0f, 10000.0f},
                                   {1000.0f, 30000.0f, 2000.0f},
                                   {500.0f, 500.0f, 500.0f}};
        bool ok = true;
        for (const auto& probe : probes) {
            float r = probe[0];
            float g = probe[1];
            float b = probe[2];
            const DcpApplyStatus apply_status = applyComplete(plan, r, g, b);
            if (apply_status != DcpApplyStatus::Ok || !std::isfinite(r) ||
                !std::isfinite(g) || !std::isfinite(b)) {
                ok = false;
                std::fprintf(stderr,
                             "dcp_apply_smoke: apply %s probe failed: %s\n",
                             path.filename().string().c_str(),
                             dcpApplyStatusMessage(apply_status));
                break;
            }
        }
        ++g_checks;
        if (ok) {
            ++apply_ok;
        } else {
            ++g_failures;
        }
    }
    std::printf(
        "dcp_apply_smoke real DCP sanity: %zu files, %d parsed, %d prepared, "
        "%d applied\n",
        files.size(), parsed_ok, prepared_ok, apply_ok);
    return (parsed_ok == static_cast<int>(files.size()) &&
            prepared_ok == static_cast<int>(files.size()) &&
            apply_ok == static_cast<int>(files.size()))
               ? 0
               : 1;
}

} // namespace

int main(int argc, char** argv)
{
    testWorkingSpaceHelpers();
    testStatusMessages();
    testPrepareBasicsAndSwitches();
    testApplyCameraRgb();
    testApplyStep2BaselineAndClip();
    testCompleteReuseAndTile();
    testForwardMatrixAndPreferred();
    testPrepareErrors();

    // Optional real-DCP sanity scan (argv[1] or CAPTRAW_DCP_PROFILES_DIR);
    // never part of the default CTest invocation and never committed data.
    std::string directory;
    if (argc > 1 && argv[1] != nullptr && argv[1][0] != '\0') {
        directory = argv[1];
    } else {
        const char* env = nullptr;
#if defined(_MSC_VER)
        char* env_value = nullptr;
        std::size_t env_length = 0;
        if (_dupenv_s(&env_value, &env_length,
                      "CAPTRAW_DCP_PROFILES_DIR") == 0 &&
            env_value != nullptr) {
            if (env_value[0] != '\0') {
                directory = env_value;
            }
            std::free(env_value);
        }
        (void)env;
#else
        env = std::getenv("CAPTRAW_DCP_PROFILES_DIR");
        if (env != nullptr && env[0] != '\0') {
            directory = env;
        }
#endif
    }
    bool scan_failed = false;
    if (!directory.empty()) {
        const int scan_status = scanRealDcpDirectory(directory);
        if (scan_status != 0) {
            scan_failed = true;
        }
    }
    std::printf("dcp_apply_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return (g_failures == 0 && !scan_failed) ? 0 : 1;
}

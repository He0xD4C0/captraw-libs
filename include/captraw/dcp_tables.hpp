// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2011 Jan Rinze Peterzon <janrinze@gmail.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (c) 2015 Anders Torger (dcamprof hue interpolation, via ART)
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/dcp.cc (hue_interpolate,
// DCPProfile::makeHueSatMap, DCPProfile::hsdApply, DCPProfile::step2ApplyTile
// and the HsdTableInfo setup in the DCPProfile constructor),
// src/engine/color.h (Color::rgb2hsvdcp, Color::hsv2rgbdcp, gamma2/igamma2),
// src/engine/color.cc (gammatab_srgb1/igammatab_srgb1 initialisation),
// src/engine/curves.h (ToneCurve, AdobeToneCurve::Apply/RGBTone, setLutVal),
// src/engine/curves.cc (ToneCurve::Set), src/engine/diagonalcurves.cc
// (DiagonalCurve spline/linear/identity evaluation),
// src/engine/LUT.h (float-index LUT interpolation/clip behaviour),
// src/engine/rt_math.h (LIM) and src/utils/curvetypes.h (DCT_Spline) at
// commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
//
// Summary of the rewrite: this is a CPU-only slice of ART's DCP HueSatMap,
// LookTable, Adobe tone curve and baseline exposure application. It is split
// into pure functions over the existing CaptRAW DcpMetadata PODs. ART's
// DCPProfile object, ColorTemp, Imagefloat, ICCStore, prophoto/working-space
// matrices, ART settings, OpenMP and all global LUT state are removed. Tone
// curve evaluation builds the same 65536-entry float LUT as ART's
// ToneCurve::Set from a natural cubic spline (or linear two-point curve) and
// applies ART's hue-preserving AdobeToneCurve RGB algorithm. The sRGB
// encode/decode tables are evaluated on demand with the same double formulas
// and float storage as ART's Color::gammatab_srgb1/igammatab_srgb1. The
// original RawTherapee/ART copyright notices and GPL text follow.

/*
 *  This file is part of RawTherapee.
 *
 *  RawTherapee is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  RawTherapee is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with RawTherapee.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef CAPTRAW_DCP_TABLES_HPP
#define CAPTRAW_DCP_TABLES_HPP

#include "captraw/dcp_metadata.hpp"

#include <cstdint>
#include <vector>

namespace captraw {
namespace dcp {

// ---------------------------------------------------------------------------
// Scales and units used by every function in this header
// ---------------------------------------------------------------------------
// RGB inputs/outputs are floats on the 0..65535 scale used by ART's DCP
// pipeline (DCPProfile::apply / step2ApplyTile): 0 is black, 65535 is white.
// They are NOT normalised 0..1 values. They are expected to already be in the
// RGB space the DCP tables describe (camera RGB after ART's camera-to-ProPhoto
// matrix); this slice does not perform any camera/XYZ/ProPhoto/working-space
// or ICC matrix conversion.
//
// HSV values follow ART's DCP convention: h is hue in turns on 0..6
// (1 = 60 degrees, one full circle = 6), s and v are in 0..1. Table hue_shift
// entries stay in degrees (as stored in the DCP); hueInterpolate() and
// makeHueSatMap() work on those degrees, while applyHsdTable() converts the
// interpolated shift with * 6 / 360 before adding it to h.
//
// White-balance temperature arguments are Kelvin doubles in the same unit as
// ART's ColorTemp::getTemp(); only the numeric temperature is used.
// ---------------------------------------------------------------------------

// Result of table preparation or application. Any value other than Ok means
// the malformed table/curve was rejected and (for the apply functions) the
// caller's RGB pixel was left unchanged.
enum class DcpTablesStatus {
    Ok = 0,
    InvalidDimensions, // hue < 1, sat < 2, val < 1 or integer/size overflow
    DataSizeMismatch,  // data count != hue * sat * val (or base table size)
    InvalidToneCurve,  // malformed non-identity curve (see AdobeToneCurve::build)
};

// Returns a static, non-null, human-readable description for every status.
const char* dcpTablesStatusMessage(DcpTablesStatus status) noexcept;

// ---------------------------------------------------------------------------
// DCP HSV conversions (adapted from Color::rgb2hsvdcp / hsv2rgbdcp)
// ---------------------------------------------------------------------------

// Converts DCP-scale RGB (0..65535) to HSV (h in 0..6, s/v in 0..1).
//
// Returns false, without modifying h, s or v, when min(r, g, b) < 0: ART's
// rgb2hsvdcp skips the LUT for negative RGB values this way, and the apply
// functions below likewise leave such a pixel unchanged by the HSV stage.
// A non-positive max never divides by zero: when |max - min| < 0.00001 the
// result is h = 0, s = 0 with v = max / 65535 (black gives v = 0). For
// non-negative finite inputs the other divisions are by del_Max or var_Max,
// which are both strictly positive in that branch. Hue from the formula wraps
// once with +6 / -6; the threshold and comparison directions match ART.
bool rgbToHsvDcp(float r, float g, float b, float& h, float& s, float& v) noexcept;

// Converts DCP HSV (h in 0..6, s/v in 0..1) back to DCP-scale RGB in place.
//
// This is ART's division-saving hsv2rgbdcp: sector = trunc(h), hue sector
// 1..5 picks a permuted (q, v, p)/(p, q, v)/... tuple and every other sector
// uses ART's default red branch. Like ART it does not clamp s or v; for the
// documented domain the output lies in 0..65535.
//
// Robustness beyond ART's contract: a non-finite h produces r = g = b = 0
// (ART's float-to-int conversion would be undefined); a finite h outside the
// range where trunc(h) is representable as int is reduced modulo 6 before the
// sector is taken (ART would be undefined there). For every h in
// [-2147483520, 2147483520] the sector/fraction arithmetic is exactly ART's,
// including the default branch for negative or >= 6 sectors. s and v are used
// as-is, so a NaN in either propagates through IEEE arithmetic.
void hsvToRgbDcp(float h, float s, float v, float& r, float& g, float& b) noexcept;

// ---------------------------------------------------------------------------
// Hue interpolation (dagmprof / ART hue_interpolate)
// ---------------------------------------------------------------------------

// Interpolates two table hue values given original weights (normally
// weight0 + weight1 = 1) on a circle of 360 degrees. Inputs are reduced with
// fmod(., 360) and the wider-than-180-degree pair is handled through ART's
// wrap branch. This is a literal float port of ART's hue_interpolate (the
// "avoid hue shift discontinuity" helper adapted from dcamprof), including
// its d > 180 branch formula; do not substitute ordinary linear interpolation.
float hueInterpolate(float weight0, float hue0, float weight1, float hue1) noexcept;

// ---------------------------------------------------------------------------
// Precomputed table geometry (DCPProfile::HsdTableInfo equivalent)
// ---------------------------------------------------------------------------

// Mirrors ART's DCPProfile::HsdTableInfo for one HueSatMap or LookTable.
// pc holds the precomputed values used by applyHsdTable; hue_step, val_step
// and array_count repeat the same values at the top level for callers.
//
// For dims h x s x v (ART int fields):
//   h_scale = h < 2 ? 0 : h / 6        (hue turns in 0..6 -> hue grid index)
//   s_scale = s - 1, v_scale = v - 1
//   max_hue_index0 = h - 1, max_sat_index0 = s - 2, max_val_index0 = v - 2
//   hue_step = s, val_step = h * s, array_count = h * s * v
// srgb_gamma is copied from DcpHueSatMap::srgb_gamma / DcpLookTable::srgb_gamma
// (true only when the encoding tag exists and is non-zero).
//
// Note: ART's fixed commit stores the raw DCP HueSatMap data floats directly
// in deltas_1/deltas_2/look_table and uses them as table_base in hsdApply. It
// does not add a hue-index base or a 1.0 scale to the raw table entries;
// hsdApply adds the interpolated hue_shift to h and multiplies s and v by the
// interpolated scales. applyHsdTable reproduces exactly that.
struct DcpTableInfo {
    int hue_divisions = 0;
    int sat_divisions = 0;
    int val_divisions = 0;
    int hue_step = 0;
    int val_step = 0;
    std::uint32_t array_count = 0;
    bool srgb_gamma = false;
    struct {
        float h_scale = 0.0f;
        float s_scale = 0.0f;
        float v_scale = 0.0f;
        int max_hue_index0 = 0;
        int max_sat_index0 = 0;
        int max_val_index0 = 0;
        int hue_step = 0;
        int val_step = 0;
    } pc;
};

// Builds the table geometry for a parsed HueSatMap. Returns Ok or:
//   InvalidDimensions - hue < 1, sat < 2, val < 1, a dimension does not fit
//                       an int, or hue * sat * val overflows int/size limits
//   DataSizeMismatch  - data1.size() != hue * sat * val
// out is only written when Ok is returned.
DcpTablesStatus makeHueSatTableInfo(const DcpHueSatMap& map, DcpTableInfo& out) noexcept;

// Same for a LookTable (uses data.size()). out is only written when Ok.
DcpTablesStatus makeLookTableInfo(const DcpLookTable& table, DcpTableInfo& out) noexcept;

// ---------------------------------------------------------------------------
// HSD table application (ART DCPProfile::hsdApply)
// ---------------------------------------------------------------------------

// Applies a HueSatMap base table or LookTable to h/s/v in place.
//
// Two paths are reproduced from ART:
//   * val_divisions < 2 ("2.5D"): bilinear interpolation over the hue and
//     saturation grid of the first value layer, hue_zero->hue_last wrapped.
//   * val_divisions >= 2 (3D): trilinear interpolation over hue, saturation
//     and value; when srgb_gamma is true, v is encoded with the sRGB table
//     before scaling and decoded with the inverse table afterwards.
//     When srgb_gamma is true on a 2.5D table, ART skips the forward encode
//     in that branch and still decodes v * val_scale at the end; this function
//     does the same (2.5D tables in the bundled profiles carry no encoding).
//
// Hue interpolation follows hueInterpolate, the final hue shift is converted
// to internal turns (* 6 / 360) and added to h. s is multiplied by the
// interpolated sat_scale and v by val_scale without clipping. max_*_index0
// clamping, last-hue-row wrap and all interpolation orders match ART.
//
// Returns false without modifying h, s or v when:
//   * info is not internally consistent with its dimensions or
//     table.size() != info.array_count, or
//   * h, s or v is not finite (defensive; ART performs undefined float-to-int
//     conversions on such inputs).
// Otherwise returns true. Out-of-range finite hue/saturation/value inputs are
// folded into the valid index range the same way ART clamps its indices;
// saturation/value fractions may therefore extrapolate beyond 1.
bool applyHsdTable(const DcpTableInfo& info, const std::vector<HsbModify>& table,
                   float& h, float& s, float& v) noexcept;

// ---------------------------------------------------------------------------
// HueSatMap base-table construction (ART DCPProfile::makeHueSatMap)
// ---------------------------------------------------------------------------

// Returns the HueSatMap base table for the given white balance and preferred
// illuminant, following ART's makeHueSatMap on the metadata parsed by
// parseDcpMetadata:
//   * no HueSatMap or empty data1                -> empty vector
//   * no usable data2 (tag absent/empty, different
//     size, or no effective second illuminant:
//     CalibrationIlluminant2 absent or raw 0xFFFF,
//     ART's signed-short -1 sentinel)             -> data1
//   * preferred_illuminant == 1 -> data1; == 2 -> data2
//     (any other value, including 0, takes the temperature path; ART only
//     special-cases 1 and 2)
//   * temperature_1 <= 0, temperature_2 <= 0 or equal -> data1
//   * non-finite white_balance_temperature -> data1 (CaptRAW defensive rule;
//     ART has no such check: NaN passes through its endpoint comparisons and
//     poisons mix/interpolation, whereas +Inf / -Inf satisfy the t1/t2
//     endpoint compares and select data1 or data2 according to the reverse
//     flag. This implementation folds NaN and both infinities to data1.)
//   * otherwise reciprocal-temperature interpolation between data1 and data2:
//     temperatures are ordered (reverse when temperature_1 > temperature_2),
//     mix = (1/T - 1/t2) / (1/t1 - 1/t2) clamped to [0, 1] by the cold/hot
//     tests, then un-reversed; mix >= 1 -> data1, mix <= 0 -> data2, else
//     hue_shift = hueInterpolate(mix, d1, 1 - mix, d2) and scales are linear
//     blends in float.
// The returned vector is a copy (or freshly interpolated table) sized like
// data1. This function does not validate that data sizes match dims; the apply
// functions do that via makeHueSatTableInfo.
std::vector<HsbModify> makeHueSatMap(const DcpMetadata& metadata,
                                     double white_balance_temperature,
                                     int preferred_illuminant);

// ---------------------------------------------------------------------------
// Adobe tone curve (ART AdobeToneCurve + DiagonalCurve spline + ToneCurve LUT)
// ---------------------------------------------------------------------------

// Builds the 65536-entry float LUT exactly as ART's DCPProfile constructor +
// ToneCurve::Set do for a DCP ProfileToneCurve:
//   * EXACT all-x==y identity shortcut, checked before any other validation:
//     if every point satisfies x == y exactly, ART's curve_is_linear stays
//     true and its constructor leaves has_tone_curve = false. build() returns
//     Ok, clears any previous LUT (ready() == false) and apply() is a no-op.
//     This shortcut runs before point-count, finiteness, [0,1] range and
//     strict-x checks, so an all-x==y curve whose points are out of range,
//     non-finite (e.g. (+inf,+inf)), duplicated in x or fewer than two is
//     also accepted and simply left without a LUT. The metadata's
//     is_identity flag is not trusted; only the points decide. (parseDcpMetadata
//     rejects such points, so this only concerns manually built DcpToneCurve.)
//   * only for curves with at least one point where x != y are the points
//     validated: fewer than two points, any non-finite coordinate, any
//     coordinate outside [0, 1], or x not strictly increasing is rejected
//     with InvalidToneCurve; the LUT is left empty (ready() == false).
//   * validated N == 2 builds a linear curve, validated N > 2 builds a natural
//     cubic spline through the points (the DCT_Spline DiagonalCurve path) and
//     LUT[i] = float(getVal(float(i) / 65535.f)) * 65535.f for i = 0..65535.
//     ART's DiagonalCurve near-identity shortcut (all |x - y| < 0.000009
//     with endpoints (0,0)/(1,1)) makes getVal(t) == t; that case is
//     reproduced too.
//   * CaptRAW numerical guard: a structurally valid non-identity curve whose
//     natural-spline coefficients (ypp) overflow to Inf/NaN because of
//     extremely close x spacing or extreme gaps, or whose sampled 65536-entry
//     float LUT would contain any non-finite value, is rejected with
//     InvalidToneCurve. The LUT stays empty (ready() == false); no partial or
//     NaN/Inf table is retained and a previously built LUT is cleared. Normal
//     spline curves are unaffected, and a successfully built LUT contains
//     only finite floats (apply() does not introduce NaN from it).
//   * no Adobe Camera Raw default curve is injected here: callers pass only
//     the tag-50940 data captured by DcpMetadata.
class AdobeToneCurve {
public:
    AdobeToneCurve();
    ~AdobeToneCurve();
    AdobeToneCurve(const AdobeToneCurve&);
    AdobeToneCurve& operator=(const AdobeToneCurve&);
    AdobeToneCurve(AdobeToneCurve&&) noexcept;
    AdobeToneCurve& operator=(AdobeToneCurve&&) noexcept;

    // Builds/replaces the LUT. Returns Ok when the curve was accepted: an
    // exact all-x==y curve is always accepted without validation and simply
    // leaves the object not ready (no LUT); a curve with any x != y is
    // accepted only if it passes structure checks and produces a finite
    // spline coefficient array and a finite 65536-entry float LUT; otherwise
    // InvalidToneCurve is returned and ready() stays false (the old LUT is
    // cleared). May throw std::bad_alloc.
    DcpTablesStatus build(const DcpToneCurve& curve);

    // True when a non-identity curve LUT is ready and apply() does work.
    bool ready() const noexcept { return !lut_.empty(); }

    // ART AdobeToneCurve::Apply on RGB in the 0..65535 scale, in place.
    // Inputs are first clamped to [0, whitept] with whitept = 65535 (the
    // default whitecoeff = 1): negative and NaN channels become 0 via ART's
    // LIM comparison order, values above 65535 become 65535. The channel
    // ordering then selects ART's seven cases: the largest and smallest
    // channels are mapped through the curve LUT (float-index interpolation,
    // clamped below at 0 and above at 65534 -> LUT[65535]) and the middle
    // channel is adjusted to preserve hue ratios: g' = b' + (r' - b') *
    // (g_old - b_old) / (r_old - b_old). Equal-channel cases follow ART.
    // No-op when ready() is false.
    void apply(float& r, float& g, float& b) const noexcept;

private:
    void setLutValue(float& value) const noexcept;
    std::vector<float> lut_;
};

// ---------------------------------------------------------------------------
// Apply functions (ART DCPProfile::apply HueSatMap stage + step2ApplyTile)
// ---------------------------------------------------------------------------

// Applies only the HueSatMap stage, mirroring the HueSatMap portion of ART's
// DCPProfile::apply without any matrix/ICC conversion:
//   RGB (0..65535, already in the DCP RGB space) -> rgbToHsvDcp; if the RGB
//   has a negative minimum the pixel is left unchanged (ART skips the LUT);
//   hsdApply with the base table from makeHueSatMap(); wrap h once with
//   +6 / -6; hsvToRgbDcp; write back.
// Returns Ok without modifying r/g/b when there is no HueSatMap, when data1 is
// empty, or when the base table would be empty. Returns InvalidDimensions or
// DataSizeMismatch without modifying r/g/b when the metadata table is
// malformed. May throw std::bad_alloc while building the base table.
DcpTablesStatus applyHueSatMap(const DcpMetadata& metadata,
                              double white_balance_temperature,
                              int preferred_illuminant, float& r, float& g,
                              float& b);

// Options for applyDcpTables(). Defaults match an ART step2ApplyTile call
// with use_tone_curve = apply_look_table = apply_baseline_exposure = true.
// Tables/curves that are absent (or identity, or empty) are simply inactive,
// exactly like ART's setStep2ApplyState/getHasToneCurve handling.
struct DcpApplyOptions {
    bool apply_baseline_exposure = true;
    bool apply_look_table = true;
    bool apply_tone_curve = true;
    // HueSatMap is opt-in here. When true and metadata.hue_sat_map is present
    // with non-empty data1, the HueSatMap stage is applied first.
    bool apply_hue_sat_map = false;
    // Optional caller-computed "final base table" for that stage (for example
    // a table returned by makeHueSatMap() or an explicitly selected data1 or
    // data2). When null, applyDcpTables computes it with makeHueSatMap() from
    // white_balance_temperature and preferred_illuminant. When non-null, the
    // table must contain exactly hue * sat * val entries and the temperature/
    // preferred arguments are not used for the map (ART's preferred-explicit
    // data1/data2 selection can be supplied this way).
    const std::vector<HsbModify>* hue_sat_base_table = nullptr;
};

// Pure CPU equivalent of ART's DCPProfile::apply HueSatMap section (optional,
// with a caller-provided or computed base table) followed by ART's
// step2ApplyTile with already_pro_photo = true and identity pro_photo/work
// matrices:
//   1. optional HueSatMap stage (when options.apply_hue_sat_map is true and a
//      map exists), exactly as applyHueSatMap() above;
//   2. exp_scale = powf(2.f, (float)baseline_exposure_offset) when
//      options.apply_baseline_exposure and the offset tag exists, else 1;
//   3. if neither LookTable nor Adobe tone curve is active: if exp_scale != 1
//      multiply r, g, b by exp_scale without clipping and return (ART's fast
//      path; no negative clamp, HDR values stay > 65535);
//   4. otherwise multiply by exp_scale, clamp each channel below at 0
//      (max(channel, 0) as in ART), then:
//        - LookTable if active: FCLIP each channel to 0..65535.5, HSV round
//          trip with hsdApply on metadata.look_table, CLIP01 s and v, wrap h
//          once, hsvToRgbDcp;
//        - Adobe tone curve if active (same LUT/algorithm as AdobeToneCurve);
//      and write the result back.
//
// Active flags: look table = requested && present && data non-empty; tone
// curve = requested && present && at least one point has x != y. A curve
// whose points are all exactly x == y (even with otherwise invalid points) is
// never built and is skipped as inactive. Invalid requested non-identity
// tables/curves are rejected before any pixel mutation with
// InvalidDimensions, DataSizeMismatch or InvalidToneCurve; r/g/b are unchanged
// in that case. Missing/identity tables are Ok no-ops. Negative RGB pixels
// reach the LookTable/tone path only after ART's max(channel, 0) clamp; the
// HueSatMap stage alone leaves negative pixels untouched.
//
// Performance (per-pixel convenience, not a batch entry point): every call
// with an active tone curve re-runs AdobeToneCurve::build (65536 samples plus
// point/spline/LUT allocations), and enabling apply_hue_sat_map without
// hue_sat_base_table re-runs makeHueSatMap on every call. ART instead builds
// tone_curve/deltas once per profile and then processes a whole tile. For
// batch pixels, cache an AdobeToneCurve built once and a base table from
// makeHueSatMap() (passed through hue_sat_base_table), or use a prepared
// profile API; do not treat applyDcpTables as a batched step2ApplyTile.
//
// NOT included: camera/XYZ/ProPhoto/working-space matrix conversion, ICC
// profiles or ICCStore, camera white-balance pre-multipliers, DNG IFD
// extraction, Adobe Camera Raw default curve injection, OpenMP/threads, and
// any claim of pixel equality with a full ART render.
// Allocation/exception guarantee: building an active tone curve LUT (also its
// temporary point/spline vectors) or computing a HueSatMap base table may
// throw std::bad_alloc. All such allocation and validation happens before
// r/g/b are written, so if an exception escapes the caller's r/g/b remain
// unchanged (strong guarantee).
DcpTablesStatus applyDcpTables(const DcpMetadata& metadata,
                              double white_balance_temperature,
                              int preferred_illuminant,
                              const DcpApplyOptions& options, float& r,
                              float& g, float& b);

} // namespace dcp
} // namespace captraw

#endif // CAPTRAW_DCP_TABLES_HPP

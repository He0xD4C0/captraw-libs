// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   - src/engine/dcp.cc: DCPProfile::apply, DCPProfile::setStep2ApplyState,
//     DCPProfile::step2ApplyTile, DCPProfile::ApplyState::Data, and the
//     per-profile prepared state built by the DCPProfile constructor
//     (deltas_1/2, look_table, look_info/delta_info, AdobeToneCurve,
//     baseline_exposure_offset and the has_* flags).
//   - src/engine/dcp.h: ApplyState and the DCPProfile data members whose
//     defaults define ART's step2 behaviour.
//   - src/engine/iccstore.cc: ICCStore::workingSpaceMatrix()/
//     workingSpaceInverseMatrix(), the wprofiles/iwprofiles/wpnames tables and
//     loadWorkingSpaces(), which define the direction/semantics of the two
//     working-space matrices reproduced below.
//   - src/engine/iccmatrices.h: sRGB_xyz (used by sRgbWorkingSpace());
//     xyz_sRGB, prophoto_xyz and xyz_prophoto are included via dcp_color.hpp.
//
// Summary of the rewrite: this is a pure C++17 prepared-profile + pixel
// application slice of ART's DCPProfile over the existing CaptRAW
// DcpMetadata/DcpColor/DcpTables modules. prepareDcpApply() performs the
// per-profile work once (makeXyzCam, makeHueSatMap base table, table geometry,
// 65536-entry AdobeToneCurve LUT, baseline exposure scale, working<->ProPhoto
// matrices) and stores it in a DcpPreparedProfile. The pixel functions mirror
// ART's DCPProfile::apply (camera RGB -> working-space RGB, with the optional
// HueSatMap in ProPhoto) and DCPProfile::setStep2ApplyState +
// step2ApplyTile (working-space RGB: baseline exposure, LookTable, tone curve,
// working<->ProPhoto round trip), split into the same two stages. ART's
// ICCStore, ICC profiles, ColorTemp dependency, Imagefloat, settings/logging,
// OpenMP, DCPStore and all globals are removed; the working-space matrices and
// white-balance values are explicit caller inputs. Non-finite inputs, singular
// matrices and malformed tables/curves are reported with DcpApplyStatus
// before any output is written. No ART rendering/pixel oracle is implied.
//
// The original RawTherapee/ART copyright notice and GPL text follow.

/*
 *  This file is part of RawTherapee.
 *
 *  Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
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

#ifndef CAPTRAW_DCP_APPLY_HPP
#define CAPTRAW_DCP_APPLY_HPP

#include "captraw/dcp_color.hpp"
#include "captraw/dcp_metadata.hpp"
#include "captraw/dcp_tables.hpp"

#include <array>
#include <cstddef>

namespace captraw {
namespace dcp {

// ===========================================================================
// Pipeline overview: stages, spaces and scales
// ===========================================================================
// ART applies a DCP in two separate stages (see RawImageSource: apply() runs
// during raw colour conversion, step2ApplyTile() later on the working-space
// image). This header keeps that split, so a caller cannot accidentally
// convert twice or skip a stage without noticing:
//
//   camera RGB --[applyCameraRgb]--> working-space RGB
//   working-space RGB --[applyWorkingSpaceStep2]--> working-space RGB
//   camera RGB --[applyComplete]--> working-space RGB (calls both, in order)
//
// * RGB values are floats on ART's DCP scale: 0 is black and 65535 is white.
//   They are NOT normalised 0..1 values, and this API must not be described as
//   accepting arbitrary HDR 0..1 data. "camera RGB" is the linear camera-space
//   signal ART feeds to DCPProfile::apply (already multiplied by the raw
//   white balance / pre_mul handling of the raw loader); "working-space RGB"
//   is the linear RGB space selected by the caller's working-space matrices.
//
// * applyCameraRgb() is ART DCPProfile::apply:
//     - makeXyzCam(..., use_fwd_matrix = hue_sat_active || requested look
//       switch) gives xyz_cam (camera RGB -> XYZ D50).
//     - Fast path (no active HueSatMap): out = (workingSpaceInverse * xyz_cam)
//       * camera. No ProPhoto conversion and no clipping.
//     - HueSatMap path: camera -> ProPhoto via prophoto_xyz * xyz_cam; for
//       every pixel whose ProPhoto RGB has a non-negative minimum
//       (Color::rgb2hsvdcp returns true) apply the prepared HueSat base table
//       to HSV, wrap h once with +/-6 and convert back to RGB; pixels with a
//       negative minimum skip the table; finally ProPhoto -> working via
//       workingSpaceInverse * xyz_prophoto. No clipping is done here.
//   Output: working-space RGB (same 0..65535 scale).
//
// * applyWorkingSpaceStep2() is ART setStep2ApplyState + step2ApplyTile on
//   one working-space pixel (the state itself is what prepareDcpApply built):
//     - bl_scale = powf(2, (float)baseline_exposure_offset) when the baseline
//       switch is on and tag 51109 exists, else 1.
//     - If neither LookTable nor tone curve is active: scale by bl_scale (or
//       return immediately if bl_scale == 1). No clip, no working<->ProPhoto
//       conversion: values stay negative / above 65535 as ART's fast path.
//     - Otherwise: multiply by bl_scale; if the caller said the working space
//       is ProPhoto skip the conversion, else working -> ProPhoto with
//       prophoto_xyz * workingSpaceMatrix; clamp each channel below at 0
//       (max(x, 0)); apply the LookTable (FCLIP to 0..65535.5, RGB->HSV,
//       hsd table, CLIP01 s and v, wrap h once, HSV->RGB) if active; apply the
//       Adobe tone curve (hue-preserving RGBTone with LIM to 0..65535) if
//       active; then ProPhoto -> working with workingSpaceInverse *
//       xyz_prophoto. Output: working-space RGB, 0..65535 scale.
//
// * applyComplete() = applyCameraRgb() followed by applyWorkingSpaceStep2().
//   In a non-ProPhoto working space this contains both ART conversions: the
//   camera->working conversion of apply (through ProPhoto when the HueSatMap
//   is active) and the working->ProPhoto->working round trip inside step2.
//   Do not call applyCameraRgb() or applyWorkingSpaceStep2() again on its
//   output. For an already-ProPhoto working space step2 skips its round trip.
//
// * Clipping vocabulary kept from ART is intentionally different per stage:
//   apply's HueSatMap stage only skips negative pixels; step2's slow path
//   uses max(x, 0) before the LookTable/tone, FCLIP (0..65535.5) before the
//   LookTable HSV conversion, CLIP01 on s/v after the LookTable, the hue wrap
//   once, and the Adobe tone curve's own LIM to [0, 65535] and hue-preserving
//   channel formula. See the ART source and lib/README.md for the full table.

// ===========================================================================
// Working-space matrices (explicit, ART ICCStore semantics)
// ===========================================================================
// ART gets these from ICCStore::getInstance() for the selected working space.
// This module has no ICCStore/ICC parsing; the caller supplies the pair.
// Directions were taken from ART src/engine/iccstore.cc:
//
//   matrix          == ICCStore::workingSpaceMatrix(name)        (wMatrices)
//                   == e.g. xyz_sRGB, xyz_adobe, xyz_prophoto, xyz_rec2020
//                   == maps LINEAR WORKING-SPACE RGB -> XYZ D50:
//                      xyz = matrix * rgb  (rows are X, Y, Z;
//                      the columns are the R/G/B primaries in XYZ D50).
//   inverse_matrix  == ICCStore::workingSpaceInverseMatrix(name) (iwMatrices)
//                   == e.g. sRGB_xyz, adobe_xyz, prophoto_xyz, rec2020_xyz
//                   == maps XYZ D50 -> LINEAR WORKING-SPACE RGB:
//                      rgb = inverse_matrix * xyz.
//
// (The ART identifier names are misleading: xyz_prophoto is the RGB->XYZ
// matrix, prophoto_xyz is the XYZ->RGB matrix. loadWorkingSpaces() stores the
// ICC red/green/blue matrix columns as wMatrices and their inverse as
// iwMatrices, which confirms the directions above.)
//
// The pair must be mutually inverse (for ART's built-in spaces the float
// constants are approximate inverses to ~1e-6). prepareDcpApply() checks that
// both matrices are finite and invertible (dcp::invert3x3 threshold) but does
// NOT check that they are inverses of each other. A zero/uninitialised
// DcpWorkingSpace therefore fails with SingularMatrix.
struct DcpWorkingSpace {
    // Linear working-space RGB -> XYZ D50 (ART workingSpaceMatrix()).
    ColorMatrix3 matrix{};
    // XYZ D50 -> linear working-space RGB (ART workingSpaceInverseMatrix()).
    ColorMatrix3 inverse_matrix{};
    // ART: working_space == "ProPhoto". When true, step2ApplyTile's
    // already_pro_photo flag is true and step2 skips its working<->ProPhoto
    // matrices (input/output of step2 are then treated as ProPhoto RGB).
    // apply() still uses both matrices exactly as ART does.
    bool is_pro_photo = false;
};

// Convenience constants for ART's built-in ProPhoto working space:
//   matrix         = xyz_prophoto (ProPhoto RGB -> XYZ D50),
//   inverse_matrix = prophoto_xyz (XYZ D50 -> ProPhoto RGB),
//   is_pro_photo   = true.
// Same values as ART iccmatrices.h / ICCStore's "ProPhoto" entry.
DcpWorkingSpace proPhotoWorkingSpace() noexcept;

// Convenience constants for ART's built-in "sRGB" working space:
//   matrix         = xyz_sRGB (D50-adapted linear sRGB -> XYZ D50),
//   inverse_matrix = sRGB_xyz (XYZ D50 -> D50-adapted linear sRGB),
//   is_pro_photo   = false.
// Both matrices are ART iccmatrices.h's float constants promoted to double
// (static_cast<double>(3.1338561f) etc.), i.e. exactly the float values that
// ICCStore stores in wMatrices/iwMatrices, not the unrounded decimal literals.
// Not to be confused with ART's D65 sRGB tables (xyz_sRGBd65/sRGBd65_xyz).
DcpWorkingSpace sRgbWorkingSpace() noexcept;

// ===========================================================================
// Status / errors
// ===========================================================================
// prepareDcpApply() returns Ok and commits the plan only on success; every
// other value leaves the output plan untouched. Pixel functions return Ok on
// success and leave the single-pixel output unchanged on any other status.
enum class DcpApplyStatus {
    Ok = 0,
    // metadata.color_matrix_1 is the all-zero default (no usable ColorMatrix1).
    NoColorMatrix,
    // A matrix that must be inverted is singular / nearly singular (dcp
    // invert3x3: non-finite determinant or |det| < 1e-10) or a makeXyzCam
    // normalisation row sum is numerically zero. Covers ColorMatrix1/2,
    // ForwardMatrix1/2, cam_wb_matrix and the explicit working-space matrices.
    SingularMatrix,
    // Non-finite numeric input (white balance, pre_mul, cam_wb_matrix,
    // colour/forward matrices in use, working-space matrices, baseline
    // exposure offset, or a pixel passed to an apply function), a zero
    // pre_mul entry, an unusable neutral normalisation, or non-finite
    // intermediate/final matrix from finite operands.
    InvalidInput,
    // ART's illuminant-temperature interpolation is undefined for these
    // inputs (negative/non-finite active temperatures, failed xy->temperature
    // conversion, non-finite mix); propagated from dcp_color.
    InvalidInterpolation,
    // HueSatMap or LookTable dims are invalid (hue<1, sat<2, val<1, integer
    // or size overflow). Same rule as dcp_tables' InvalidDimensions.
    InvalidTableDimensions,
    // HueSatMap base table or LookTable data count != hue * sat * val.
    TableSizeMismatch,
    // A requested HueSatMap base table or LookTable contains a non-finite
    // entry (hand-built DcpMetadata; parseDcpMetadata already rejects these).
    InvalidTableData,
    // A requested non-identity tone curve is malformed (AdobeToneCurve:build
    // rules: fewer than 2 points, non-finite/out-of-[0,1] coordinates or x not
    // strictly increasing).
    InvalidToneCurve,
    // A pixel computation produced a non-finite channel from finite inputs
    // (float overflow). Single-pixel functions leave the pixel unchanged;
    // tile functions stop and the caller must discard the output tile.
    NonFiniteResult,
    // prepareDcpApply() caught std::bad_alloc; the plan is untouched.
    OutOfMemory,
    // prepareDcpApply() caught an unexpected non-bad_alloc exception (not
    // expected from the current implementation); the plan is untouched.
    InternalError,
    // Pixel/tile function called with a plan that was never prepared
    // successfully (valid() == false, e.g. default-constructed or a failed
    // prepare into a fresh object).
    NotPrepared,
    // Pixel/tile call with a null buffer pointer (non-empty tile) or an
    // invalid tile layout (stride < width or size overflow).
    InvalidArgument,
};

// Returns a static, non-null, human-readable description for every status.
const char* dcpApplyStatusMessage(DcpApplyStatus status) noexcept;

// ===========================================================================
// Preparation inputs
// ===========================================================================
// Per-profile switches, one flag per stage exactly as ART's callers pass
// cmp.applyHueSatMap / cmp.applyLookTable / cmp.toneCurve /
// cmp.applyBaselineExposureOffset to DCPProfile::apply and
// DCPProfile::setStep2ApplyState. Defaults are all true.
struct DcpApplySettings {
    bool apply_hue_sat_map = true;
    bool apply_look_table = true;
    bool apply_tone_curve = true;
    bool apply_baseline_exposure = true;
};

// Everything prepareDcpApply() needs besides the parsed DcpMetadata.
//
// White balance: DcpWhiteBalance carries exactly what ART's DCPProfile::
// apply/makeXyzCam/makeHueSatMap read from captraw::color::ColorTemp:
//   white_balance.temperature  == ColorTemp::getTemp()      (Kelvin)
//   white_balance.multipliers  == ColorTemp::getMultipliers(r, g, b)
// (the sRGB-space white-balance multipliers). Bridge example (kept out of
// this module so that captraw_dcp_apply does not depend on colortemp):
//   captraw::color::ColorTemp ct(temperature, green, equal, "Custom");
//   double mr, mg, mb; ct.getMultipliers(mr, mg, mb);
//   input.white_balance = {ct.getTemp(), {mr, mg, mb}};
// White balance is otherwise opaque numeric input; no ICC/WB is computed here.
//
// preferred_illuminant: ART semantics: 1 selects the first illuminant, 2 the
// second, any other value (including 0) is automatic temperature-based
// selection/interpolation. Same value is passed to makeHueSatMap() and
// makeXyzCam().
struct DcpPrepareInput {
    DcpWhiteBalance white_balance{};
    // ART raw loader's dcraw-style pre-multiplier triple (get_pre_mul(0..2));
    // only used by makeXyzCam's neutral computation (divided out there).
    ColorTriple pre_mul = {1.0, 1.0, 1.0};
    // ART makeXyzCam's cam_wb_matrix argument: camera RGB -> XYZ D50 matrix
    // built by the raw loader before WB multipliers are applied (xyz_sRGB *
    // rgb_cam in ART). Must be finite and invertible.
    ColorMatrix3 cam_wb_matrix = {{{1.0, 0.0, 0.0},
                                   {0.0, 1.0, 0.0},
                                   {0.0, 0.0, 1.0}}};
    int preferred_illuminant = 0;
    // Explicit working-space matrices, directions as documented above.
    // Zero-initialised by default, which fails preparation (SingularMatrix).
    DcpWorkingSpace working_space{};
    DcpApplySettings settings{};
};

// ===========================================================================
// Prepared profile
// ===========================================================================
// Holds everything the pixel functions need, built once by
// prepareDcpApply(). Copyable/movable value type; prepareDcpApply() never
// leaves it partially updated. All pixel functions are const and do not
// allocate, rebuild any table/LUT, touch global state or spawn threads, so
// one prepared profile can be reused for any number of pixels/tiles.
// Move construction/assignment transfer the prepared state to the target and
// reset the moved-from source to the default-constructed (not prepared)
// state: valid() and every has*/active flag become false, baselineScale() is
// 1, needStep2() is false and the matrices/xy are zero. A moved-from object
// therefore returns NotPrepared from every pixel/tile function and leaves
// pixels/tiles untouched (it never silently applies a profile whose tables or
// LUT were moved away). Self-move assignment is a no-op. Copying keeps both
// objects fully valid and independent.
//
// Prepared state and auto-disable rules (matching ART):
//   * hasHueSatMap()   : metadata has a HueSatMap with non-empty data1 (ART
//                        DCPProfile::getHasHueSatMap()).
//     hueSatMapActive(): apply_hue_sat_map is on AND the base table returned
//                        by makeHueSatMap(metadata, temperature, preferred) is
//                        non-empty. ART's apply() disables apply_hue_sat_map
//                        when delta_base is empty; only then is the fast path
//                        used. The base table (data1/data2/interpolated) is
//                        computed once here.
//   * hasLookTable()   : metadata has a LookTable with non-empty data (ART
//                        getHasLookTable()).
//     lookTableActive(): apply_look_table is on AND hasLookTable(). ART's
//                        setStep2ApplyState disables look when the table is
//                        empty. The requested flag (not this active flag) is
//                        what apply() passes to makeXyzCam as part of
//                        use_forward_matrix: see prepareDcpApply().
//   * hasToneCurve()   : metadata.tone_curve exists and at least one point
//                        has x != y (points decide, not DcpToneCurve::
//                        is_identity; ART's constructor ignores the tag data
//                        when all points are x == y). getHasToneCurve().
//     toneCurveActive() : apply_tone_curve is on AND hasToneCurve() AND the
//                        65536-entry AdobeToneCurve LUT was built. A fully
//                        identity curve is disabled like ART (has_tone_curve
//                        false), never treated as an active LUT.
//   * hasBaselineExposureOffset(): tag 51109 exists (ART getter).
//     baselineScale()   : 2^offset as float when apply_baseline_exposure is
//                        on AND the tag exists, else 1.0f. ART:
//                        bl_scale = powf(2, baseline_exposure_offset).
//   * needStep2()       : toneCurveActive() || lookTableActive() ||
//                        baselineScale() != 1.0f (ART DCPProfile::needStep2
//                        only looks at use_tone_curve, apply_look_table and
//                        bl_scale == 1; it does not check whether the working
//                        space is ProPhoto).
class DcpPreparedProfile {
public:
    DcpPreparedProfile() noexcept = default;
    ~DcpPreparedProfile() = default;
    DcpPreparedProfile(const DcpPreparedProfile&) = default;
    DcpPreparedProfile& operator=(const DcpPreparedProfile&) = default;
    // Transfers the prepared state; the source is reset to the default
    // (invalid) state (see the class comment).
    DcpPreparedProfile(DcpPreparedProfile&&) noexcept;
    DcpPreparedProfile& operator=(DcpPreparedProfile&&) noexcept;

    // True only after a successful prepareDcpApply() into this object, or
    // after copying/moving a valid plan into it; false for default-constructed
    // /failed plans and for the moved-from source of a move.
    bool valid() const noexcept { return valid_; }

    bool hasHueSatMap() const noexcept { return has_hue_sat_map_; }
    bool hueSatMapActive() const noexcept { return hue_sat_active_; }
    bool hasLookTable() const noexcept { return has_look_table_; }
    bool lookTableActive() const noexcept { return look_active_; }
    bool hasToneCurve() const noexcept { return has_tone_curve_; }
    bool toneCurveActive() const noexcept { return tone_active_; }
    bool hasBaselineExposureOffset() const noexcept
    {
        return has_baseline_exposure_offset_;
    }
    bool baselineExposureActive() const noexcept { return baseline_active_; }
    float baselineScale() const noexcept { return baseline_scale_; }
    bool needStep2() const noexcept
    {
        return tone_active_ || look_active_ || baseline_scale_ != 1.0f;
    }
    bool workingSpaceIsProPhoto() const noexcept { return pro_photo_; }

    // Result of ART's makeXyzCam for the inputs given to prepareDcpApply()
    // (camera RGB -> XYZ D50, double precision, equal to dcp::makeXyzCam's
    // camera_to_xyz for the same inputs and use_forward_matrix choice).
    const ColorMatrix3& cameraToXyz() const noexcept { return camera_to_xyz_; }
    // White xy chromaticity computed by makeXyzCam (neutralToXy result).
    const std::array<double, 2>& whiteXy() const noexcept { return white_xy_; }

private:
    friend DcpApplyStatus prepareDcpApply(const DcpMetadata&,
                                          const DcpPrepareInput&,
                                          DcpPreparedProfile&) noexcept;
    friend DcpApplyStatus applyCameraRgb(const DcpPreparedProfile&, float&,
                                         float&, float&) noexcept;
    friend DcpApplyStatus applyWorkingSpaceStep2(const DcpPreparedProfile&,
                                                 float&, float&, float&) noexcept;

    // Resets *this to the default-constructed (not prepared) state. Called on
    // the moved-from source of the move constructor/assignment.
    void resetToDefault() noexcept;

    bool valid_ = false;
    bool has_hue_sat_map_ = false;
    bool hue_sat_active_ = false;
    bool has_look_table_ = false;
    bool look_active_ = false;
    bool has_tone_curve_ = false;
    bool tone_active_ = false;
    bool has_baseline_exposure_offset_ = false;
    bool baseline_active_ = false;
    bool pro_photo_ = false;
    float baseline_scale_ = 1.0f;

    // All matrices below are float[3][3] row-major and applied as
    // out[row] = sum_col M[row][col] * in[col], built with ART's float
    // accumulation order in prepareDcpApply().
    // fast_matrix_:             workingSpaceInverse * xyz_cam
    //                          (camera RGB -> working RGB, fast apply path)
    // camera_to_prophoto_:     prophoto_xyz * xyz_cam
    //                          (camera RGB -> ProPhoto RGB, HueSat apply path)
    // prophoto_to_working_:    workingSpaceInverse * xyz_prophoto
    //                          (ProPhoto RGB -> working RGB; apply slow path
    //                          and step2 return conversion)
    // working_to_prophoto_:    prophoto_xyz * workingSpaceMatrix
    //                          (working RGB -> ProPhoto RGB, step2 entry)
    float fast_matrix_[3][3]{};
    float camera_to_prophoto_[3][3]{};
    float prophoto_to_working_[3][3]{};
    float working_to_prophoto_[3][3]{};

    DcpTableInfo hue_info_{};
    std::vector<HsbModify> hue_base_;
    DcpTableInfo look_info_{};
    std::vector<HsbModify> look_data_;
    AdobeToneCurve tone_curve_;

    ColorMatrix3 camera_to_xyz_{};
    std::array<double, 2> white_xy_{};
};

// Builds a prepared profile from parsed DCP metadata and explicit inputs.
//
// Equivalent to ART's DCPProfile constructor preparation plus DCPProfile::
// apply's per-call setup (makeHueSatMap, makeXyzCam) and
// setStep2ApplyState's switches/bl_scale/matrix setup, executed once.
//
// Order of work (hence deterministic error precedence when several inputs are
// invalid): (1) ColorMatrix1 usable check, (2) working-space matrices finite
// and invertible, (3) requested HueSatMap geometry/data/base table and
// finiteness, (4) requested LookTable geometry/data and finiteness,
// (5) requested non-identity tone curve LUT build, (6) requested baseline
// offset finiteness and 2^offset scale, (7) makeXyzCam (validates the white
// balance, pre_mul, cam_wb_matrix, active colour/forward matrices and
// illuminant interpolation; returns SingularMatrix/InvalidInput/
// InvalidInterpolation/NoColorMatrix as documented in dcp_color.hpp), then
// (8) building and finiteness-checking of the float working matrices.
//
// Forward-matrix selection follows ART DCPProfile::apply exactly:
//   use_forward_matrix = hue_sat_active || input.settings.apply_look_table
// where hue_sat_active is the requested HueSat switch AFTER ART's
// empty-base-table auto-disable, and the second term is the caller's raw
// LookTable switch -- even when the metadata has no LookTable at all. (ART's
// apply() passes apply_hue_sat_map || apply_look_table to makeXyzCam; only
// setStep2ApplyState checks look_table.empty().) When the resulting forward
// path uses ForwardMatrix1/2 they take precedence over ColorMatrix1/2 in
// makeXyzCam. preferred_illuminant 1/2 select the first/second matrix pair;
// any other value interpolates using the white-balance temperature. With
// use_forward_matrix false makeXyzCam uses the ColorMatrix path (Bradford
// white adaptation).
//
// HueSatMap base table: built once with makeHueSatMap(metadata,
// white_balance.temperature, preferred_illuminant). When the second
// illuminant is inactive (tag 50779 absent or raw 0xFFFF sentinel),
// preferred == 2 falls back to data1, as in dcp_tables.
//
// No exceptions escape: std::bad_alloc while building tables/LUTs is caught
// and reported as OutOfMemory. On any non-Ok status `out` is left completely
// unchanged (the plan is built locally and moved into `out` only on success);
// on success `out` replaces any previous plan.
DcpApplyStatus prepareDcpApply(const DcpMetadata& metadata,
                              const DcpPrepareInput& input,
                              DcpPreparedProfile& out) noexcept;

// ===========================================================================
// Pixel API: single pixel
// ===========================================================================
// All three functions:
//   - require profile.valid() (else NotPrepared, pixel untouched);
//   - require finite input channels (else InvalidInput, pixel untouched);
//     this is a CaptRAW safety addition: ART would propagate NaN/Inf or fold
//     them through FCLIP/LIM;
//   - compute in locals and write r/g/b only on Ok. If a finite input
//     overflows to a non-finite channel (NonFiniteResult) the pixel is left
//     unchanged. No allocation, no exceptions (noexcept), no global state.
//
// applyCameraRgb: ART DCPProfile::apply. Camera RGB -> working-space RGB.
//   See the pipeline overview above for the fast and HueSatMap paths.
//
// applyWorkingSpaceStep2: ART setStep2ApplyState + step2ApplyTile on one
//   working-space RGB pixel. Working-space RGB -> working-space RGB.
//   Baseline exposure, optional working->ProPhoto conversion, max(x,0),
//   optional LookTable, optional Adobe tone curve, optional ProPhoto->working
//   conversion. Calling it on camera RGB or calling it twice on the same
//   working-space pixel is not the ART pipeline.
//
// applyComplete: applyCameraRgb then applyWorkingSpaceStep2 on the result;
//   a single call performs the whole import (both ART stages, in order).
DcpApplyStatus applyCameraRgb(const DcpPreparedProfile& profile, float& r,
                              float& g, float& b) noexcept;
DcpApplyStatus applyWorkingSpaceStep2(const DcpPreparedProfile& profile,
                                      float& r, float& g, float& b) noexcept;
DcpApplyStatus applyComplete(const DcpPreparedProfile& profile, float& r,
                             float& g, float& b) noexcept;

// ===========================================================================
// Pixel API: tile (single-threaded, in place)
// ===========================================================================
// Three planes in row-major order. `stride` is the distance in floats between
// the starts of consecutive rows; 0 means `width` (tightly packed). Padding
// between rows and between planes is never read or written. A valid non-empty
// layout must satisfy stride >= width (after the 0 -> width default) and
// height * stride must be representable in std::size_t (see below).
struct DcpTile {
    float* r = nullptr;
    float* g = nullptr;
    float* b = nullptr;
    std::size_t width = 0;
    std::size_t height = 0;
    std::size_t stride = 0;
};

// Tile equivalents of the three single-pixel functions: same per-pixel maths,
// iterated serially over y in [0,height), x in [0,width). Behaviour:
//   - profile.valid() == false                         -> NotPrepared
//   - width == 0 || height == 0                        -> Ok (no-op)
//   - null plane pointer, stride < width, or
//     height * stride not representable in size_t     -> InvalidArgument
//   - any non-finite input sample                      -> InvalidInput
//   - finite sample overflow (NonFiniteResult)         -> NonFiniteResult
// The overflow rule is deliberately the slightly conservative, overflow-safe
// "whole height * stride span is representable" rule rather than the weaker
// "last row end (height-1)*stride + width fits": e.g. width=1, height=2,
// stride=2^63 has a representable last-row end but overflows height*stride
// and is rejected with InvalidArgument (for any size_t width; the rule is
// tested with stride = SIZE_MAX/2 + 1). Real padded tiles satisfy it easily.
// Layout checks happen before any pointer dereference of the tile planes.
// On NotPrepared/InvalidArgument/InvalidInput the tile is left completely
// unchanged: the layout is validated and every input sample is checked for
// finiteness before the first write (one extra read pass over the tile). On
// NonFiniteResult, pixels processed before the failing one have already been
// written; discard the whole output tile (or use the single-pixel API when a
// strict rollback is required). In-place operation is supported.
DcpApplyStatus applyCameraRgbTile(const DcpPreparedProfile& profile,
                                  const DcpTile& tile) noexcept;
DcpApplyStatus applyWorkingSpaceStep2Tile(const DcpPreparedProfile& profile,
                                          const DcpTile& tile) noexcept;
DcpApplyStatus applyCompleteTile(const DcpPreparedProfile& profile,
                                 const DcpTile& tile) noexcept;

// ===========================================================================
// Not included / limitations
// ===========================================================================
// - No ICCStore, ICC profile parsing or working-space selection: the caller
//   supplies the matrices and the ProPhoto flag (helpers above cover ART's
//   built-in ProPhoto and sRGB spaces).
// - No ColorTemp dependency or global white balance: pass temperature and
//   multipliers explicitly.
// - No DNG embedded-DCP extraction, file/path loading, DCPStore or cache.
// - No Adobe Camera Raw default curve injection for Adobe-copyright profiles
//   without tag 50940 (DcpMetadata only carries the tag data).
// - No ART settings/logging, Imagefloat, OpenMP or threads; no SIMD.
// - No ART pixel/render oracle: results are verified in tests against
//   hand-derived/independent reference formulas only.

} // namespace dcp
} // namespace captraw

#endif // CAPTRAW_DCP_APPLY_HPP

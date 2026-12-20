// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   - src/engine/dcp.cc: DCPProfile::apply (fast matrix path and the
//     HueSatMap/ProPhoto path, including hsdApply/hue wrap/hsv2rgbdcp
//     placement), DCPProfile::setStep2ApplyState (switch auto-disable,
//     bl_scale = powf(2, baseline_exposure_offset), "ProPhoto" special case and
//     the two working<->ProPhoto matrices), DCPProfile::step2ApplyTile (fast
//     return, max(.,0), FCLIP/CLIP01, HSV/LookTable, tone curve, return
//     matrix), DCPProfile::needStep2 and the prepared DCPProfile fields the
//     constructor fills (delta_info/look_info/deltas_1/deltas_2/look_table/
//     AdobeToneCurve/baseline_exposure_offset/has_* flags).
//   - src/engine/dcp.h: ApplyState::Data fields and DCPProfile state defaults.
//   - src/engine/iccstore.cc: workingSpaceMatrix()/workingSpaceInverseMatrix()
//     semantics and the wprofiles/iwprofiles/wpnames table ("ProPhoto" entry,
//     "sRGB" entry, default working space behaviour) that the explicit
//     DcpWorkingSpace input and the proPhoto/sRgb helpers reproduce.
//   - src/engine/iccmatrices.h: sRGB_xyz for sRgbWorkingSpace(); xyz_sRGB,
//     prophoto_xyz and xyz_prophoto come from captraw/dcp_color.hpp (same ART
//     float constants).
//
// Summary of the rewrite: the per-profile work of ART's DCPProfile constructor
// + apply + setStep2ApplyState is executed once by prepareDcpApply() into a
// value-type DcpPreparedProfile (makeXyzCam via the dcp_color module,
// makeHueSatMap and HsdTableInfo via dcp_tables, AdobeToneCurve LUT via
// dcp_tables, baseline scale, and the float working matrices with ART's
// accumulation order). Pixel functions only read that prepared state: no
// ICCStore/ICC, ColorTemp, Imagefloat, settings/logging, OpenMP, DCPStore or
// global state remains. Table/curve preparation happens before any pixel is
// touched; invalid metadata, singular matrices, invalid interpolation and
// non-finite values return DcpApplyStatus values without modifying the output
// plan/pixel. Non-finite pixel inputs are rejected instead of propagated.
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

#include "captraw/dcp_apply.hpp"

#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <utility>
#include <vector>

namespace captraw {
namespace dcp {
namespace {

constexpr std::size_t kSizeMax = (std::numeric_limits<std::size_t>::max)();

bool finiteMatrix(const ColorMatrix3& m) noexcept
{
    for (const ColorTriple& row : m) {
        for (double value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

bool isZeroMatrix(const ColorMatrix3& m) noexcept
{
    for (const ColorTriple& row : m) {
        for (double value : row) {
            if (value != 0.0) {
                return false;
            }
        }
    }
    return true;
}

ColorMatrix3 toColorMatrix(const DcpMatrix3& m) noexcept
{
    return ColorMatrix3{{{m.values[0], m.values[1], m.values[2]},
                         {m.values[3], m.values[4], m.values[5]},
                         {m.values[6], m.values[7], m.values[8]}}};
}

bool finite3(float a, float b, float c) noexcept
{
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c);
}

bool allFinite(const std::vector<HsbModify>& table) noexcept
{
    for (const HsbModify& entry : table) {
        if (!std::isfinite(entry.hue_shift) ||
            !std::isfinite(entry.sat_scale) ||
            !std::isfinite(entry.val_scale)) {
            return false;
        }
    }
    return true;
}

// ART DCPProfile constructor: curve_is_linear stays true iff every parsed
// point has x == y; such a curve is never built and has_tone_curve stays
// false. DcpToneCurve::is_identity is not trusted here, only the points.
bool toneCurveHasDifference(const DcpToneCurve& curve) noexcept
{
    for (const DcpCurvePoint& point : curve.points) {
        if (!(point.x == point.y)) {
            return true;
        }
    }
    return false;
}

DcpApplyStatus mapColorStatus(DcpColorStatus status) noexcept
{
    switch (status) {
    case DcpColorStatus::Ok:
        return DcpApplyStatus::Ok;
    case DcpColorStatus::NoColorMatrix:
        return DcpApplyStatus::NoColorMatrix;
    case DcpColorStatus::SingularMatrix:
        return DcpApplyStatus::SingularMatrix;
    case DcpColorStatus::InvalidInput:
        return DcpApplyStatus::InvalidInput;
    case DcpColorStatus::InvalidInterpolation:
        return DcpApplyStatus::InvalidInterpolation;
    default:
        return DcpApplyStatus::InternalError;
    }
}

DcpApplyStatus mapTablesStatus(DcpTablesStatus status) noexcept
{
    switch (status) {
    case DcpTablesStatus::Ok:
        return DcpApplyStatus::Ok;
    case DcpTablesStatus::InvalidDimensions:
        return DcpApplyStatus::InvalidTableDimensions;
    case DcpTablesStatus::DataSizeMismatch:
        return DcpApplyStatus::TableSizeMismatch;
    case DcpTablesStatus::InvalidToneCurve:
        return DcpApplyStatus::InvalidToneCurve;
    default:
        return DcpApplyStatus::InternalError;
    }
}

// ---------------------------------------------------------------------------
// ART float matrix helpers
// ---------------------------------------------------------------------------
// ART builds these float[3][3] matrices in double/float mixed expressions:
//   pro_photo[i][j] += prophoto_xyz[i][k] * xyz_cam[k][j];    // float * double, accumulated into float
//   work[i][j]      += work_matrix[i][k] * xyz_prophoto[k][j]; // float * float, accumulated into float
// where xyz_cam is DCPProfile::Matrix (double) and work_matrix/prophoto_xyz/
// xyz_prophoto are TMatrix/float tables. The loops below keep the same
// per-term conversion to float (compound assignment) and reject a non-finite
// accumulated result instead of letting it reach the pixel loops.
bool multiplyFloatByDouble(const float left[3][3], const ColorMatrix3& right,
                           float out[3][3]) noexcept
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            float acc = 0.0f;
            for (int k = 0; k < 3; ++k) {
                // Same as ART's `float_acc += float_value * double_value`:
                // the product/sum is computed in double and converted to
                // float on each assignment (which MSVC flags as C4244 when
                // written as a compound assignment, hence the explicit cast).
                acc = static_cast<float>(
                    static_cast<double>(acc) +
                    static_cast<double>(left[i][k]) * right[k][j]);
            }
            if (!std::isfinite(acc)) {
                return false;
            }
            out[i][j] = acc;
        }
    }
    return true;
}

bool multiplyFloatFloat(const float left[3][3], const float right[3][3],
                        float out[3][3]) noexcept
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            float acc = 0.0f;
            for (int k = 0; k < 3; ++k) {
                acc += left[i][k] * right[k][j];
            }
            if (!std::isfinite(acc)) {
                return false;
            }
            out[i][j] = acc;
        }
    }
    return true;
}

bool toFloatMatrix(const ColorMatrix3& matrix, float out[3][3]) noexcept
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const float value = static_cast<float>(matrix[i][j]);
            if (!std::isfinite(value)) {
                return false;
            }
            out[i][j] = value;
        }
    }
    return true;
}

// ART step2ApplyTile macros and rt_math helpers (same order as dcp_tables):
//   FCLIP(a) ((a) > 0.0 ? ((a) < 65535.5 ? (a) : 65535.5) : 0.0)
//   CLIP01(a) ((a) > 0 ? ((a) < 1 ? (a) : 1) : 0)
inline float artMax(float a, float b) noexcept
{
    return a < b ? b : a;
}

inline float fclip(float a) noexcept
{
    return static_cast<float>(
        a > 0.0 ? (a < 65535.5 ? static_cast<double>(a) : 65535.5) : 0.0);
}

inline float clip01(float a) noexcept
{
    return a > 0.0f ? (a < 1.0f ? a : 1.0f) : 0.0f;
}

} // namespace

// ===========================================================================
// Working-space helpers
// ===========================================================================

DcpWorkingSpace proPhotoWorkingSpace() noexcept
{
    // ART ICCStore: wMatrices["ProPhoto"] = xyz_prophoto (RGB -> XYZ D50),
    // iwMatrices["ProPhoto"] = prophoto_xyz (XYZ D50 -> RGB); the string
    // comparison working_space == "ProPhoto" sets already_pro_photo.
    DcpWorkingSpace space;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            space.matrix[i][j] = static_cast<double>(xyz_prophoto[i][j]);
            space.inverse_matrix[i][j] =
                static_cast<double>(prophoto_xyz[i][j]);
        }
    }
    space.is_pro_photo = true;
    return space;
}

DcpWorkingSpace sRgbWorkingSpace() noexcept
{
    // ART iccmatrices.h: sRGB_xyz is the XYZ D50 -> linear sRGB matrix that
    // ICCStore registers as iwMatrices["sRGB"]; wMatrices["sRGB"] = xyz_sRGB.
    // sRGB_xyz is a float[3][3] in ART (iccmatrices.h); dcp_color.hpp does
    // not expose it, so the same float literals are kept here and promoted to
    // double exactly like xyz_sRGB/prophoto_xyz/xyz_prophoto. Using unrounded
    // double literals here would give a different public helper value from
    // ART's float constants (the prepared path casts back to float, but this
    // helper claims to return ART's matrix values).
    static constexpr float kSrgbXyz[3][3] = {
        {3.1338561f, -1.6168667f, -0.4906146f},
        {-0.9787684f, 1.9161415f, 0.0334540f},
        {0.0719453f, -0.2289914f, 1.4052427f}};
    DcpWorkingSpace space;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            space.matrix[i][j] = static_cast<double>(xyz_sRGB[i][j]);
            space.inverse_matrix[i][j] = static_cast<double>(kSrgbXyz[i][j]);
        }
    }
    space.is_pro_photo = false;
    return space;
}

// ===========================================================================
// Status text
// ===========================================================================

const char* dcpApplyStatusMessage(DcpApplyStatus status) noexcept
{
    switch (status) {
    case DcpApplyStatus::Ok:
        return "success";
    case DcpApplyStatus::NoColorMatrix:
        return "DCP metadata has no usable ColorMatrix1 (all-zero default)";
    case DcpApplyStatus::SingularMatrix:
        return "a DCP, camera or working-space matrix is singular or its "
               "normalisation row sum is zero";
    case DcpApplyStatus::InvalidInput:
        return "DCP apply input is non-finite, has a zero pre_mul entry or "
               "non-finite intermediate values";
    case DcpApplyStatus::InvalidInterpolation:
        return "DCP illuminant-temperature interpolation is undefined for "
               "these inputs";
    case DcpApplyStatus::InvalidTableDimensions:
        return "DCP HueSatMap/LookTable dimensions are invalid or overflow "
               "integer limits";
    case DcpApplyStatus::TableSizeMismatch:
        return "DCP table data count does not match hue * sat * val";
    case DcpApplyStatus::InvalidTableData:
        return "DCP HueSatMap/LookTable contains a non-finite entry";
    case DcpApplyStatus::InvalidToneCurve:
        return "DCP tone curve is malformed";
    case DcpApplyStatus::NonFiniteResult:
        return "pixel computation produced a non-finite channel";
    case DcpApplyStatus::OutOfMemory:
        return "DCP profile preparation could not allocate memory";
    case DcpApplyStatus::InternalError:
        return "unexpected internal error during DCP profile preparation";
    case DcpApplyStatus::NotPrepared:
        return "DCP profile was not prepared successfully";
    case DcpApplyStatus::InvalidArgument:
        return "invalid DCP tile pointer or layout";
    default:
        return "unknown DCP apply status";
    }
}

// ===========================================================================
// DcpPreparedProfile move operations
// ===========================================================================

void DcpPreparedProfile::resetToDefault() noexcept
{
    valid_ = false;
    has_hue_sat_map_ = false;
    hue_sat_active_ = false;
    has_look_table_ = false;
    look_active_ = false;
    has_tone_curve_ = false;
    tone_active_ = false;
    has_baseline_exposure_offset_ = false;
    baseline_active_ = false;
    pro_photo_ = false;
    baseline_scale_ = 1.0f;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            fast_matrix_[i][j] = 0.0f;
            camera_to_prophoto_[i][j] = 0.0f;
            prophoto_to_working_[i][j] = 0.0f;
            working_to_prophoto_[i][j] = 0.0f;
        }
    }
    hue_info_ = DcpTableInfo{};
    hue_base_.clear();
    look_info_ = DcpTableInfo{};
    look_data_.clear();
    tone_curve_ = AdobeToneCurve{};
    camera_to_xyz_ = ColorMatrix3{};
    white_xy_ = {0.0, 0.0};
}

DcpPreparedProfile::DcpPreparedProfile(DcpPreparedProfile&& other) noexcept
    : valid_(other.valid_),
      has_hue_sat_map_(other.has_hue_sat_map_),
      hue_sat_active_(other.hue_sat_active_),
      has_look_table_(other.has_look_table_),
      look_active_(other.look_active_),
      has_tone_curve_(other.has_tone_curve_),
      tone_active_(other.tone_active_),
      has_baseline_exposure_offset_(other.has_baseline_exposure_offset_),
      baseline_active_(other.baseline_active_),
      pro_photo_(other.pro_photo_),
      baseline_scale_(other.baseline_scale_),
      hue_info_(other.hue_info_),
      hue_base_(std::move(other.hue_base_)),
      look_info_(other.look_info_),
      look_data_(std::move(other.look_data_)),
      tone_curve_(std::move(other.tone_curve_)),
      camera_to_xyz_(other.camera_to_xyz_),
      white_xy_(other.white_xy_)
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            fast_matrix_[i][j] = other.fast_matrix_[i][j];
            camera_to_prophoto_[i][j] = other.camera_to_prophoto_[i][j];
            prophoto_to_working_[i][j] = other.prophoto_to_working_[i][j];
            working_to_prophoto_[i][j] = other.working_to_prophoto_[i][j];
        }
    }
    // The moved-from object must not pretend to be a usable prepared profile:
    // its tables/LUT have been moved away, so pixel calls have to return
    // NotPrepared instead of silently applying a degraded plan.
    other.resetToDefault();
}

DcpPreparedProfile& DcpPreparedProfile::operator=(
    DcpPreparedProfile&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    valid_ = other.valid_;
    has_hue_sat_map_ = other.has_hue_sat_map_;
    hue_sat_active_ = other.hue_sat_active_;
    has_look_table_ = other.has_look_table_;
    look_active_ = other.look_active_;
    has_tone_curve_ = other.has_tone_curve_;
    tone_active_ = other.tone_active_;
    has_baseline_exposure_offset_ = other.has_baseline_exposure_offset_;
    baseline_active_ = other.baseline_active_;
    pro_photo_ = other.pro_photo_;
    baseline_scale_ = other.baseline_scale_;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            fast_matrix_[i][j] = other.fast_matrix_[i][j];
            camera_to_prophoto_[i][j] = other.camera_to_prophoto_[i][j];
            prophoto_to_working_[i][j] = other.prophoto_to_working_[i][j];
            working_to_prophoto_[i][j] = other.working_to_prophoto_[i][j];
        }
    }
    hue_info_ = other.hue_info_;
    hue_base_ = std::move(other.hue_base_);
    look_info_ = other.look_info_;
    look_data_ = std::move(other.look_data_);
    tone_curve_ = std::move(other.tone_curve_);
    camera_to_xyz_ = other.camera_to_xyz_;
    white_xy_ = other.white_xy_;
    other.resetToDefault();
    return *this;
}

// ===========================================================================
// Preparation
// ===========================================================================

DcpApplyStatus prepareDcpApply(const DcpMetadata& metadata,
                              const DcpPrepareInput& input,
                              DcpPreparedProfile& out) noexcept
{
    try {
        // (1) ColorMatrix1 usable check with the same precedence as
        // dcp::makeXyzCam (non-finite beats missing/all-zero).
        const ColorMatrix3 color_matrix_1 = toColorMatrix(metadata.color_matrix_1);
        if (!finiteMatrix(color_matrix_1)) {
            return DcpApplyStatus::InvalidInput;
        }
        if (isZeroMatrix(color_matrix_1)) {
            return DcpApplyStatus::NoColorMatrix;
        }

        // (2) Explicit working-space matrices: finite and invertible. They
        // are not checked to be exact mutual inverses (ART's own float
        // constants are approximate inverses).
        if (!finiteMatrix(input.working_space.matrix) ||
            !finiteMatrix(input.working_space.inverse_matrix)) {
            return DcpApplyStatus::InvalidInput;
        }
        {
            ColorMatrix3 inverse_buffer{};
            if (!invert3x3(input.working_space.matrix, inverse_buffer)) {
                return DcpApplyStatus::SingularMatrix;
            }
            if (!invert3x3(input.working_space.inverse_matrix,
                           inverse_buffer)) {
                return DcpApplyStatus::SingularMatrix;
            }
        }

        // Built locally; `out` is modified only by the final move.
        DcpPreparedProfile plan;
        plan.pro_photo_ = input.working_space.is_pro_photo;

        // Presence flags mirror ART's getHasHueSatMap()/getHasLookTable()/
        // getHasToneCurve()/getHasBaselineExposureOffset(), independent of the
        // requested switches.
        plan.has_hue_sat_map_ = metadata.hue_sat_map.has_value() &&
                                !metadata.hue_sat_map->data1.empty();
        plan.has_look_table_ = metadata.look_table.has_value() &&
                               !metadata.look_table->data.empty();
        plan.has_tone_curve_ =
            metadata.tone_curve.has_value() &&
            toneCurveHasDifference(*metadata.tone_curve);
        plan.has_baseline_exposure_offset_ =
            metadata.baseline_exposure_offset.has_value();

        // (3) HueSatMap: geometry and base table computed once.
        if (input.settings.apply_hue_sat_map && plan.has_hue_sat_map_) {
            const DcpTablesStatus table_status =
                makeHueSatTableInfo(*metadata.hue_sat_map, plan.hue_info_);
            if (table_status != DcpTablesStatus::Ok) {
                return mapTablesStatus(table_status);
            }
            plan.hue_base_ = makeHueSatMap(metadata,
                                           input.white_balance.temperature,
                                           input.preferred_illuminant);
            if (!plan.hue_base_.empty()) {
                if (plan.hue_base_.size() !=
                    static_cast<std::size_t>(plan.hue_info_.array_count)) {
                    return DcpApplyStatus::TableSizeMismatch;
                }
                if (!allFinite(plan.hue_base_)) {
                    return DcpApplyStatus::InvalidTableData;
                }
                plan.hue_sat_active_ = true;
            }
        }

        // (4) LookTable: geometry and copy of the data (validate the copy
        // that the pixel functions will actually read).
        if (input.settings.apply_look_table && plan.has_look_table_) {
            const DcpTablesStatus table_status =
                makeLookTableInfo(*metadata.look_table, plan.look_info_);
            if (table_status != DcpTablesStatus::Ok) {
                return mapTablesStatus(table_status);
            }
            plan.look_data_ = metadata.look_table->data;
            if (!allFinite(plan.look_data_)) {
                return DcpApplyStatus::InvalidTableData;
            }
            plan.look_active_ = true;
        }

        // (5) Adobe tone curve LUT for a non-identity curve.
        if (input.settings.apply_tone_curve && plan.has_tone_curve_) {
            const DcpTablesStatus curve_status =
                plan.tone_curve_.build(*metadata.tone_curve);
            if (curve_status != DcpTablesStatus::Ok) {
                return mapTablesStatus(curve_status);
            }
            // Any accepted curve containing x != y builds the 65536-entry
            // LUT. If build() ever returns Ok without a LUT here, treat the
            // requested curve as invalid rather than silently enabling an
            // inactive tone curve.
            if (!plan.tone_curve_.ready()) {
                return DcpApplyStatus::InvalidToneCurve;
            }
            plan.tone_active_ = true;
        }

        // (6) Baseline exposure: ART powf(2, baseline_exposure_offset).
        if (input.settings.apply_baseline_exposure &&
            plan.has_baseline_exposure_offset_) {
            const double offset = *metadata.baseline_exposure_offset;
            if (!std::isfinite(offset)) {
                return DcpApplyStatus::InvalidInput;
            }
            const float scale = std::pow(2.0f, static_cast<float>(offset));
            if (!std::isfinite(scale)) {
                return DcpApplyStatus::InvalidInput;
            }
            plan.baseline_scale_ = scale;
            plan.baseline_active_ = true;
        }

        // (7) makeXyzCam. ART DCPProfile::apply: after the empty-base-table
        // auto-disable, use_fwd_matrix = apply_hue_sat_map ||
        // apply_look_table, where apply_look_table is the caller's switch
        // (not lookTableActive()).
        const bool use_forward_matrix =
            plan.hue_sat_active_ || input.settings.apply_look_table;
        DcpXyzCamResult xyz_cam{};
        const DcpColorStatus color_status = makeXyzCam(
            metadata, input.white_balance, input.pre_mul, input.cam_wb_matrix,
            input.preferred_illuminant, use_forward_matrix, xyz_cam);
        if (color_status != DcpColorStatus::Ok) {
            return mapColorStatus(color_status);
        }
        plan.camera_to_xyz_ = xyz_cam.camera_to_xyz;
        plan.white_xy_ = xyz_cam.white_xy;

        // (8) Float working matrices with ART's accumulation order.
        float work_inverse[3][3] = {};
        float work_matrix[3][3] = {};
        if (!toFloatMatrix(input.working_space.inverse_matrix, work_inverse) ||
            !toFloatMatrix(input.working_space.matrix, work_matrix)) {
            return DcpApplyStatus::InvalidInput;
        }

        // apply() fast path: work_matrix (inverse) * xyz_cam.
        if (!multiplyFloatByDouble(work_inverse, xyz_cam.camera_to_xyz,
                                   plan.fast_matrix_)) {
            return DcpApplyStatus::InvalidInput;
        }
        // apply() HueSatMap path: camera -> ProPhoto via prophoto_xyz * xyz_cam.
        if (!multiplyFloatByDouble(prophoto_xyz, xyz_cam.camera_to_xyz,
                                   plan.camera_to_prophoto_)) {
            return DcpApplyStatus::InvalidInput;
        }
        // ProPhoto -> working: workingSpaceInverse * xyz_prophoto (used by the
        // apply HueSatMap path and by step2 when not already ProPhoto).
        if (!multiplyFloatFloat(work_inverse, xyz_prophoto,
                                plan.prophoto_to_working_)) {
            return DcpApplyStatus::InvalidInput;
        }
        // step2 (only when the working space is not ProPhoto):
        // working -> ProPhoto via prophoto_xyz * workingSpaceMatrix.
        // setStep2ApplyState does not build these for "ProPhoto".
        if (!plan.pro_photo_) {
            if (!multiplyFloatFloat(prophoto_xyz, work_matrix,
                                    plan.working_to_prophoto_)) {
                return DcpApplyStatus::InvalidInput;
            }
        }

        plan.valid_ = true;
        out = std::move(plan);
        return DcpApplyStatus::Ok;
    } catch (const std::bad_alloc&) {
        return DcpApplyStatus::OutOfMemory;
    } catch (...) {
        return DcpApplyStatus::InternalError;
    }
}

// ===========================================================================
// Single-pixel API
// ===========================================================================

DcpApplyStatus applyCameraRgb(const DcpPreparedProfile& profile, float& r,
                              float& g, float& b) noexcept
{
    if (!profile.valid()) {
        return DcpApplyStatus::NotPrepared;
    }
    if (!finite3(r, g, b)) {
        return DcpApplyStatus::InvalidInput;
    }

    float newr;
    float newg;
    float newb;

    if (!profile.hue_sat_active_) {
        // ART fast path: mat = work_matrix * xyz_cam, camera RGB -> working.
        newr = profile.fast_matrix_[0][0] * r +
               profile.fast_matrix_[0][1] * g +
               profile.fast_matrix_[0][2] * b;
        newg = profile.fast_matrix_[1][0] * r +
               profile.fast_matrix_[1][1] * g +
               profile.fast_matrix_[1][2] * b;
        newb = profile.fast_matrix_[2][0] * r +
               profile.fast_matrix_[2][1] * g +
               profile.fast_matrix_[2][2] * b;
        if (!finite3(newr, newg, newb)) {
            return DcpApplyStatus::NonFiniteResult;
        }
        r = newr;
        g = newg;
        b = newb;
        return DcpApplyStatus::Ok;
    }

    // ART HueSatMap path: camera RGB -> ProPhoto RGB (pro_photo matrix).
    newr = profile.camera_to_prophoto_[0][0] * r +
           profile.camera_to_prophoto_[0][1] * g +
           profile.camera_to_prophoto_[0][2] * b;
    newg = profile.camera_to_prophoto_[1][0] * r +
           profile.camera_to_prophoto_[1][1] * g +
           profile.camera_to_prophoto_[1][2] * b;
    newb = profile.camera_to_prophoto_[2][0] * r +
           profile.camera_to_prophoto_[2][1] * g +
           profile.camera_to_prophoto_[2][2] * b;
    if (!finite3(newr, newg, newb)) {
        return DcpApplyStatus::NonFiniteResult;
    }

    // Pixels with a negative ProPhoto channel skip the LUT (ART checks the
    // return value of Color::rgb2hsvdcp) and only get the matrices.
    float h;
    float s;
    float v;
    if (rgbToHsvDcp(newr, newg, newb, h, s, v)) {
        if (applyHsdTable(profile.hue_info_, profile.hue_base_, h, s, v)) {
            // RT range correction (wrap once).
            if (h < 0.0f) {
                h += 6.0f;
            } else if (h >= 6.0f) {
                h -= 6.0f;
            }
            float converted_r;
            float converted_g;
            float converted_b;
            hsvToRgbDcp(h, s, v, converted_r, converted_g, converted_b);
            newr = converted_r;
            newg = converted_g;
            newb = converted_b;
        }
    }

    // ProPhoto RGB -> working space (work matrix).
    const float outr = profile.prophoto_to_working_[0][0] * newr +
                       profile.prophoto_to_working_[0][1] * newg +
                       profile.prophoto_to_working_[0][2] * newb;
    const float outg = profile.prophoto_to_working_[1][0] * newr +
                       profile.prophoto_to_working_[1][1] * newg +
                       profile.prophoto_to_working_[1][2] * newb;
    const float outb = profile.prophoto_to_working_[2][0] * newr +
                       profile.prophoto_to_working_[2][1] * newg +
                       profile.prophoto_to_working_[2][2] * newb;
    if (!finite3(outr, outg, outb)) {
        return DcpApplyStatus::NonFiniteResult;
    }
    r = outr;
    g = outg;
    b = outb;
    return DcpApplyStatus::Ok;
}

DcpApplyStatus applyWorkingSpaceStep2(const DcpPreparedProfile& profile,
                                      float& r, float& g, float& b) noexcept
{
    if (!profile.valid()) {
        return DcpApplyStatus::NotPrepared;
    }
    if (!finite3(r, g, b)) {
        return DcpApplyStatus::InvalidInput;
    }

    const float exp_scale = profile.baseline_scale_;

    // ART step2ApplyTile: neither tone curve nor look table.
    if (!profile.tone_active_ && !profile.look_active_) {
        if (exp_scale == 1.0f) {
            return DcpApplyStatus::Ok;
        }
        const float scaled_r = r * exp_scale;
        const float scaled_g = g * exp_scale;
        const float scaled_b = b * exp_scale;
        if (!finite3(scaled_r, scaled_g, scaled_b)) {
            return DcpApplyStatus::NonFiniteResult;
        }
        r = scaled_r;
        g = scaled_g;
        b = scaled_b;
        return DcpApplyStatus::Ok;
    }

    float scaled_r = r * exp_scale;
    float scaled_g = g * exp_scale;
    float scaled_b = b * exp_scale;
    if (!finite3(scaled_r, scaled_g, scaled_b)) {
        return DcpApplyStatus::NonFiniteResult;
    }

    float newr;
    float newg;
    float newb;
    if (profile.pro_photo_) {
        // ART already_pro_photo == true: skip working -> ProPhoto.
        newr = scaled_r;
        newg = scaled_g;
        newb = scaled_b;
    } else {
        // ART: working -> ProPhoto with pro_photo = prophoto_xyz * mWork.
        newr = profile.working_to_prophoto_[0][0] * scaled_r +
               profile.working_to_prophoto_[0][1] * scaled_g +
               profile.working_to_prophoto_[0][2] * scaled_b;
        newg = profile.working_to_prophoto_[1][0] * scaled_r +
               profile.working_to_prophoto_[1][1] * scaled_g +
               profile.working_to_prophoto_[1][2] * scaled_b;
        newb = profile.working_to_prophoto_[2][0] * scaled_r +
               profile.working_to_prophoto_[2][1] * scaled_g +
               profile.working_to_prophoto_[2][2] * scaled_b;
        if (!finite3(newr, newg, newb)) {
            return DcpApplyStatus::NonFiniteResult;
        }
    }

    // ART: "with looktable and tonecurve we need to clip" -> max(newr, 0.f).
    // This branch is only reached when at least one of them is active.
    newr = artMax(newr, 0.0f);
    newg = artMax(newg, 0.0f);
    newb = artMax(newb, 0.0f);

    if (profile.look_active_) {
        float clipped_r = fclip(newr);
        float clipped_g = fclip(newg);
        float clipped_b = fclip(newb);

        float h;
        float s;
        float v;
        rgbToHsvDcp(clipped_r, clipped_g, clipped_b, h, s, v);
        if (applyHsdTable(profile.look_info_, profile.look_data_, h, s, v)) {
            s = clip01(s);
            v = clip01(v);

            // RT range correction (wrap once).
            if (h < 0.0f) {
                h += 6.0f;
            } else if (h >= 6.0f) {
                h -= 6.0f;
            }

            float converted_r;
            float converted_g;
            float converted_b;
            hsvToRgbDcp(h, s, v, converted_r, converted_g, converted_b);
            clipped_r = converted_r;
            clipped_g = converted_g;
            clipped_b = converted_b;
        }
        newr = clipped_r;
        newg = clipped_g;
        newb = clipped_b;
    }

    if (profile.tone_active_) {
        profile.tone_curve_.apply(newr, newg, newb);
    }

    float outr = newr;
    float outg = newg;
    float outb = newb;
    if (!profile.pro_photo_) {
        // ART: ProPhoto -> working with work = workingSpaceInverse *
        // xyz_prophoto.
        outr = profile.prophoto_to_working_[0][0] * newr +
               profile.prophoto_to_working_[0][1] * newg +
               profile.prophoto_to_working_[0][2] * newb;
        outg = profile.prophoto_to_working_[1][0] * newr +
               profile.prophoto_to_working_[1][1] * newg +
               profile.prophoto_to_working_[1][2] * newb;
        outb = profile.prophoto_to_working_[2][0] * newr +
               profile.prophoto_to_working_[2][1] * newg +
               profile.prophoto_to_working_[2][2] * newb;
    }
    if (!finite3(outr, outg, outb)) {
        return DcpApplyStatus::NonFiniteResult;
    }
    r = outr;
    g = outg;
    b = outb;
    return DcpApplyStatus::Ok;
}

DcpApplyStatus applyComplete(const DcpPreparedProfile& profile, float& r,
                             float& g, float& b) noexcept
{
    if (!profile.valid()) {
        return DcpApplyStatus::NotPrepared;
    }
    float workr = r;
    float workg = g;
    float workb = b;
    DcpApplyStatus status = applyCameraRgb(profile, workr, workg, workb);
    if (status != DcpApplyStatus::Ok) {
        return status;
    }
    status = applyWorkingSpaceStep2(profile, workr, workg, workb);
    if (status != DcpApplyStatus::Ok) {
        return status;
    }
    r = workr;
    g = workg;
    b = workb;
    return DcpApplyStatus::Ok;
}

// ===========================================================================
// Tile API
// ===========================================================================

namespace {

using DcpPixelFunction = DcpApplyStatus (*)(const DcpPreparedProfile&, float&,
                                            float&, float&) noexcept;

DcpApplyStatus applyTile(const DcpPreparedProfile& profile,
                         const DcpTile& tile,
                         DcpPixelFunction function) noexcept
{
    if (!profile.valid()) {
        return DcpApplyStatus::NotPrepared;
    }
    if (tile.width == 0 || tile.height == 0) {
        return DcpApplyStatus::Ok;
    }
    if (tile.r == nullptr || tile.g == nullptr || tile.b == nullptr) {
        return DcpApplyStatus::InvalidArgument;
    }
    const std::size_t stride = tile.stride == 0 ? tile.width : tile.stride;
    if (stride < tile.width) {
        return DcpApplyStatus::InvalidArgument;
    }
    // stride >= tile.width >= 1. Require the whole height * stride span to be
    // representable in size_t (documented slightly conservative, overflow-safe
    // rule; rejects e.g. height=2, width=1, stride=2^63 even though the last
    // row end (height-1)*stride+width would still fit).
    if (tile.height > kSizeMax / stride) {
        return DcpApplyStatus::InvalidArgument;
    }

    // Reject non-finite input samples before writing anything, so invalid
    // input never leaves a partially processed tile.
    for (std::size_t y = 0; y < tile.height; ++y) {
        const std::size_t base = y * stride;
        for (std::size_t x = 0; x < tile.width; ++x) {
            const std::size_t index = base + x;
            if (!finite3(tile.r[index], tile.g[index], tile.b[index])) {
                return DcpApplyStatus::InvalidInput;
            }
        }
    }

    for (std::size_t y = 0; y < tile.height; ++y) {
        const std::size_t base = y * stride;
        for (std::size_t x = 0; x < tile.width; ++x) {
            const std::size_t index = base + x;
            float pr = tile.r[index];
            float pg = tile.g[index];
            float pb = tile.b[index];
            const DcpApplyStatus status = function(profile, pr, pg, pb);
            if (status != DcpApplyStatus::Ok) {
                return status;
            }
            tile.r[index] = pr;
            tile.g[index] = pg;
            tile.b[index] = pb;
        }
    }
    return DcpApplyStatus::Ok;
}

} // namespace

DcpApplyStatus applyCameraRgbTile(const DcpPreparedProfile& profile,
                                  const DcpTile& tile) noexcept
{
    return applyTile(profile, tile, &applyCameraRgb);
}

DcpApplyStatus applyWorkingSpaceStep2Tile(const DcpPreparedProfile& profile,
                                          const DcpTile& tile) noexcept
{
    return applyTile(profile, tile, &applyWorkingSpaceStep2);
}

DcpApplyStatus applyCompleteTile(const DcpPreparedProfile& profile,
                                 const DcpTile& tile) noexcept
{
    return applyTile(profile, tile, &applyComplete);
}

} // namespace dcp
} // namespace captraw

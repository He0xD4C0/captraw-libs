// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/dcp.h and src/engine/dcp.cc
// at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
//
// Ported the DCP metadata structures to CaptRAW. Reading DCPs from a TIFF
// byte stream instead of FILE*, relying on the standard library instead of
// Glib/ART types, and separating pure metadata parsing from DCPProfile's
// rendering logic. This C++17 header is independent of the public C ABI.

/*
 *  This file is part of RawTherapee.
 *
 *  Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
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

#ifndef CAPTRAW_DCP_METADATA_HPP
#define CAPTRAW_DCP_METADATA_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace captraw {
namespace dcp {

// Result categories of parseDcpMetadata(). Any value other than Ok means the
// whole DCP was rejected; callers must not use metadata from a failed result.
enum class DcpParseStatus {
    Ok = 0,
    InvalidArgument,      // input pointer is null
    InvalidHeader,        // short header, unknown byte order, bad magic
    InvalidIfd,           // IFD0 offset/count/directory bounds are invalid
    DuplicateTag,         // a parsed DCP tag occurs more than once in IFD0
    InvalidTagType,       // a parsed DCP tag has the wrong TIFF field type
    InvalidTagCount,      // zero/odd/wrong count, or table/data count mismatch
    TagValueOutOfBounds,  // a value offset/size does not fit the input buffer
    InvalidTagValue,      // malformed value, non-finite number, bad curve/table
    MissingRequiredTag,   // ColorMatrix1 (50721) is absent
};

// Returns a static, non-null, human-readable description for every status.
const char* dcpParseStatusMessage(DcpParseStatus status) noexcept;

// DNG ProfileEmbedPolicy values (tag 50941). This is an embedding preference,
// not a copyright or redistribution licence.
enum class DcpEmbedPolicy : std::uint32_t {
    AllowCopying = 0,
    EmbedIfUsed = 1,
    NeverEmbed = 2,
    NoRestrictions = 3,
};

// 3x3 matrix, row-major: values[row * 3 + col]. Converted from nine
// SRATIONALs, matching ART's color_matrix_1/2 and forward_matrix_1/2 order.
struct DcpMatrix3 {
    std::array<double, 9> values{};

    double& operator()(std::size_t row, std::size_t col) noexcept
    {
        return values[row * 3 + col];
    }
    double operator()(std::size_t row, std::size_t col) const noexcept
    {
        return values[row * 3 + col];
    }
    bool operator==(const DcpMatrix3& other) const noexcept
    {
        return values == other.values;
    }
    bool operator!=(const DcpMatrix3& other) const noexcept
    {
        return !(*this == other);
    }
};

// One HueSatMap/LookTable entry. Field names and 32-bit float storage follow
// ART's DCPProfile::HsbModify; the values are read verbatim from TIFF FLOATs.
struct HsbModify {
    float hue_shift = 0.0f;
    float sat_scale = 1.0f;
    float val_scale = 1.0f;

    bool operator==(const HsbModify& other) const noexcept
    {
        return hue_shift == other.hue_shift &&
               sat_scale == other.sat_scale &&
               val_scale == other.val_scale;
    }
};

// ProfileHueSatMapDims (50937) / ProfileLookTableDims (50981).
struct DcpTableDims {
    std::uint32_t hue_divisions = 0;
    std::uint32_t sat_divisions = 0;
    std::uint32_t val_divisions = 0;

    bool operator==(const DcpTableDims& other) const noexcept
    {
        return hue_divisions == other.hue_divisions &&
               sat_divisions == other.sat_divisions &&
               val_divisions == other.val_divisions;
    }
};

// ProfileHueSatMapDims/Data1/Data2/Encoding.
struct DcpHueSatMap {
    DcpTableDims dims{};
    // Raw 51107 value if the tag exists. Absent in every bundled ART DCP.
    std::optional<std::uint32_t> encoding;
    // ART: encoding tag exists && encoding value != 0.
    bool srgb_gamma = false;
    std::vector<HsbModify> data1;            // 50938, always non-empty
    std::optional<std::vector<HsbModify>> data2; // 50939 when present

    bool operator==(const DcpHueSatMap& other) const noexcept
    {
        return dims == other.dims && encoding == other.encoding &&
               srgb_gamma == other.srgb_gamma && data1 == other.data1 &&
               data2 == other.data2;
    }
};

// ProfileLookTableDims/Data/Encoding.
struct DcpLookTable {
    DcpTableDims dims{};
    // Raw 51108 value if the tag exists.
    std::optional<std::uint32_t> encoding;
    // ART: encoding tag exists && encoding value != 0.
    bool srgb_gamma = false;
    std::vector<HsbModify> data; // 50982

    bool operator==(const DcpLookTable& other) const noexcept
    {
        return dims == other.dims && encoding == other.encoding &&
               srgb_gamma == other.srgb_gamma && data == other.data;
    }
};

struct DcpCurvePoint {
    double x = 0.0;
    double y = 0.0;
};

// ProfileToneCurve (50940), only when the tag exists. Points keep TIFF order;
// x is strictly increasing and both coordinates are finite in [0, 1].
struct DcpToneCurve {
    std::vector<DcpCurvePoint> points;
    // True when every point has x == y. ART regards such a curve as disabled
    // (getHasToneCurve() == false), but the tag data is still preserved here.
    bool is_identity = true;

    bool operator==(const DcpToneCurve& other) const noexcept
    {
        return is_identity == other.is_identity && points.size() == other.points.size() &&
               std::equal(points.begin(), points.end(), other.points.begin(),
                          [](const DcpCurvePoint& a, const DcpCurvePoint& b) {
                              return a.x == b.x && a.y == b.y;
                          });
    }
};

// Metadata read from one standalone DCP TIFF stream. All optional fields are
// absent when their tag is absent. On success color_matrix_1 is always valid.
struct DcpMetadata {
    // 50708 / 50936 / 50942: trailing NUL removed, text stops at the first NUL.
    std::optional<std::string> unique_camera_model;
    std::optional<std::string> profile_name;
    std::optional<std::string> profile_copyright;
    std::optional<DcpEmbedPolicy> embed_policy; // 50941

    // 50778 / 50779: raw SHORT values; unknown values are not rejected.
    // 50779 == 0xFFFF keeps its raw value here, but derived semantics treat
    // it as ART's short(-1) sentinel (no active second illuminant).
    std::optional<std::uint16_t> calibration_illuminant_1;
    std::optional<std::uint16_t> calibration_illuminant_2;
    // ART's calibrationIlluminantToTemperature() mapping; 0.0 for missing or
    // unknown illuminants.
    double temperature_1 = 0.0;
    double temperature_2 = 0.0;

    DcpMatrix3 color_matrix_1{};             // 50721, required
    std::optional<DcpMatrix3> color_matrix_2; // 50722, raw tag presence
    std::optional<DcpMatrix3> forward_matrix_1; // 50964
    std::optional<DcpMatrix3> forward_matrix_2; // 50965

    std::optional<DcpHueSatMap> hue_sat_map; // 50937/50938[/50939][/51107]
    std::optional<DcpLookTable> look_table;  // 50981/50982[/51108]
    std::optional<DcpToneCurve> tone_curve;  // 50940, no Adobe default injection
    std::optional<double> baseline_exposure_offset; // 51109

    // Mirrors ART's DCPProfile::will_interpolate heuristic. A second
    // illuminant is active when 50779 is present and not 0xFFFF (ART stores
    // the SHORT in a signed short, so 0xFFFF is the same -1 sentinel as a
    // missing tag). ColorMatrix2 is considered only when it is active
    // (ColorMatrix1 is the fallback when tag 50722 is missing), and
    // HueSatMapData2 is ignored otherwise. Forward matrices are compared when
    // both 50964 and 50965 exist regardless of CalibrationIlluminant2; the
    // hue-table part of that branch still requires an active second
    // illuminant. Raw optional fields keep the original tag values.
    bool will_interpolate = false;
};

struct DcpParseResult {
    DcpParseStatus status = DcpParseStatus::Ok;
    // Empty on success; otherwise a readable diagnostic naming the IFD entry,
    // tag id/name and the failed constraint.
    std::string error;
    // Default-initialized unless status == Ok.
    DcpMetadata metadata;

    bool ok() const noexcept { return status == DcpParseStatus::Ok; }
};

// Parses the metadata of a standalone DCP TIFF stream held in memory.
//
// Only IFD0 is read; this is not a DNG embedded-DCP extractor and it does not
// read files or consult global state. Unknown tags are skipped without
// validating their type, count or value offset. Parsed DCP tags are validated
// strictly (see lib/README.md for the exact list). No tile/pixel data is kept
// from the input; parsed metadata is owned by the returned result.
//
// bytes may be null only to trigger InvalidArgument. Allocation failure
// (std::bad_alloc) is the only exception that can escape.
DcpParseResult parseDcpMetadata(const std::uint8_t* bytes, std::size_t size);

// ART's calibrationIlluminantToTemperature() table (from the DNG SDK
// reference temperatures). Unknown/missing illuminants map to 0.0.
double illuminantTemperature(std::uint16_t light_source) noexcept;

} // namespace dcp
} // namespace captraw

#endif // CAPTRAW_DCP_METADATA_HPP

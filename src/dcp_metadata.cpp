// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/dcp.cc at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b (and the metadata declarations in
// src/engine/dcp.h). Main changes:
//   - Replaced DCPMetadata's FILE* parser with a bounds-checked in-memory TIFF
//     reader. IFD0 offset/count/entry/value ranges are validated with overflow
//     checks; unknown tags are skipped without touching their values; parsed
//     DCP tags are type/count checked, duplicates rejected and values kept
//     finite/consistent instead of silently falling back to zero.
//   - Reworked the metadata-reading part of DCPProfile's constructor into
//     parseDcpMetadata(): illuminants and their temperatures, color/forward
//     matrices, HueSatMap/LookTable dimensions+data+encoding, tone curve
//     points, BaselineExposureOffset and will_interpolate.
//   - Removed file I/O, Glib, ART settings/logging, all rendering/apply code,
//     dcamprof hue interpolation, DCPStore/cache and the embedded Adobe
//     Camera Raw default tone curve (tag 50940 data is parsed as-is).
//   - calibrationIlluminantToTemperature() from dcp.cc is retained as the
//     public illuminantTemperature() helper.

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

#include "captraw/dcp_metadata.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace captraw {
namespace dcp {
namespace {

static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
              "DCP FLOAT values require 32-bit IEEE-754 floats");
static_assert(sizeof(std::int32_t) == 4 && sizeof(std::uint32_t) == 4,
              "TIFF LONG/SRATIONAL require 32-bit integers");

// DCP tag ids read by ART's DCPProfile constructor plus the profile identity
// tags added for CaptRAW metadata inspection.
constexpr std::uint16_t kUniqueCameraModel = 50708;
constexpr std::uint16_t kColorMatrix1 = 50721;
constexpr std::uint16_t kColorMatrix2 = 50722;
constexpr std::uint16_t kCalibrationIlluminant1 = 50778;
constexpr std::uint16_t kCalibrationIlluminant2 = 50779;
constexpr std::uint16_t kProfileName = 50936;
constexpr std::uint16_t kHueSatMapDims = 50937;
constexpr std::uint16_t kHueSatMapData1 = 50938;
constexpr std::uint16_t kHueSatMapData2 = 50939;
constexpr std::uint16_t kProfileToneCurve = 50940;
constexpr std::uint16_t kProfileEmbedPolicy = 50941;
constexpr std::uint16_t kProfileCopyright = 50942;
constexpr std::uint16_t kForwardMatrix1 = 50964;
constexpr std::uint16_t kForwardMatrix2 = 50965;
constexpr std::uint16_t kLookTableDims = 50981;
constexpr std::uint16_t kLookTableData = 50982;
constexpr std::uint16_t kHueSatMapEncoding = 51107;
constexpr std::uint16_t kLookTableEncoding = 51108;
constexpr std::uint16_t kBaselineExposureOffset = 51109;

// TIFF field types used by the parsed tags.
constexpr std::uint16_t kTypeAscii = 2;
constexpr std::uint16_t kTypeShort = 3;
constexpr std::uint16_t kTypeLong = 4;
constexpr std::uint16_t kTypeSrational = 10;
constexpr std::uint16_t kTypeFloat = 11;

constexpr std::uint32_t kMaxIfdEntries = 1000;
constexpr std::uint64_t kMaxTablePoints = 10000000;

struct TagInfo {
    std::uint16_t id;
    const char* name;
};

constexpr TagInfo kTagInfos[] = {
    {kUniqueCameraModel, "UniqueCameraModel"},
    {kColorMatrix1, "ColorMatrix1"},
    {kColorMatrix2, "ColorMatrix2"},
    {kCalibrationIlluminant1, "CalibrationIlluminant1"},
    {kCalibrationIlluminant2, "CalibrationIlluminant2"},
    {kProfileName, "ProfileName"},
    {kHueSatMapDims, "ProfileHueSatMapDims"},
    {kHueSatMapData1, "ProfileHueSatMapData1"},
    {kHueSatMapData2, "ProfileHueSatMapData2"},
    {kProfileToneCurve, "ProfileToneCurve"},
    {kProfileEmbedPolicy, "ProfileEmbedPolicy"},
    {kProfileCopyright, "ProfileCopyright"},
    {kForwardMatrix1, "ForwardMatrix1"},
    {kForwardMatrix2, "ForwardMatrix2"},
    {kLookTableDims, "ProfileLookTableDims"},
    {kLookTableData, "ProfileLookTableData"},
    {kHueSatMapEncoding, "ProfileHueSatMapEncoding"},
    {kLookTableEncoding, "ProfileLookTableEncoding"},
    {kBaselineExposureOffset, "BaselineExposureOffset"},
};

constexpr std::size_t kKnownTagCount =
    sizeof(kTagInfos) / sizeof(kTagInfos[0]);

constexpr int knownTagSlot(std::uint16_t tag) noexcept
{
    for (std::size_t i = 0; i < kKnownTagCount; ++i) {
        if (kTagInfos[i].id == tag) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const char* tagName(std::uint16_t tag) noexcept
{
    for (std::size_t i = 0; i < kKnownTagCount; ++i) {
        if (kTagInfos[i].id == tag) {
            return kTagInfos[i].name;
        }
    }
    return "Unknown";
}

const char* typeName(std::uint16_t type) noexcept
{
    switch (type) {
    case 1: return "BYTE";
    case 2: return "ASCII";
    case 3: return "SHORT";
    case 4: return "LONG";
    case 5: return "RATIONAL";
    case 6: return "SBYTE";
    case 7: return "UNDEFINED";
    case 8: return "SSHORT";
    case 9: return "SLONG";
    case 10: return "SRATIONAL";
    case 11: return "FLOAT";
    case 12: return "DOUBLE";
    case 13: return "IFD";
    default: return "UNKNOWN";
    }
}

// Byte order is established once and assumes little-endian host integers via
// explicit byte assembly below; floats are decoded from the assembled IEEE-754
// bits through memcpy, avoiding alignment and aliasing issues.
class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size)
    {
    }

    void setLittleEndian(bool little_endian) noexcept
    {
        little_endian_ = little_endian;
    }

    std::size_t size() const noexcept { return size_; }

    const std::uint8_t* bytes() const noexcept { return data_; }

    // All read* methods below are called only after the enclosing range has
    // been validated against size().
    std::uint16_t readU16(std::size_t offset) const noexcept
    {
        const std::uint8_t* const p = data_ + offset;
        if (little_endian_) {
            return static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(p[0]) |
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8));
        }
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) << 8) |
            static_cast<std::uint16_t>(p[1]));
    }

    std::uint32_t readU32(std::size_t offset) const noexcept
    {
        const std::uint8_t* const p = data_ + offset;
        if (little_endian_) {
            return static_cast<std::uint32_t>(p[0]) |
                   (static_cast<std::uint32_t>(p[1]) << 8) |
                   (static_cast<std::uint32_t>(p[2]) << 16) |
                   (static_cast<std::uint32_t>(p[3]) << 24);
        }
        return (static_cast<std::uint32_t>(p[0]) << 24) |
               (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) |
               static_cast<std::uint32_t>(p[3]);
    }

    std::int32_t readI32(std::size_t offset) const noexcept
    {
        const std::uint32_t bits = readU32(offset);
        std::int32_t value = 0;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    float readF32(std::size_t offset) const noexcept
    {
        const std::uint32_t bits = readU32(offset);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    bool little_endian_ = true;
};

struct RawEntry {
    std::uint16_t tag = 0;
    std::uint16_t type = 0;
    std::uint32_t count = 0;
    std::uint32_t value_field = 0;
    std::size_t entry_offset = 0;
    std::size_t index = 0;
};

// ART reads CalibrationIlluminant2 into a signed short: SHORT 0xFFFF becomes
// short(-1), the same sentinel used when the tag is absent. In DCPProfile's
// constructor the checks "light_source_2 != -1" gate has_color_matrix_2,
// reading ColorMatrix2 and filling deltas_2 from HueSatMapData2. Values such
// as 0, 32768 and 65534 are not that sentinel and stay active. DcpMetadata
// still preserves the raw uint16 value; only derived semantics use this test.
bool hasEffectiveSecondIlluminant(const DcpMetadata& metadata) noexcept
{
    return metadata.calibration_illuminant_2.has_value() &&
           *metadata.calibration_illuminant_2 != 0xFFFFu;
}

bool computeWillInterpolate(const DcpMetadata& metadata) noexcept
{
    const bool second_illuminant_active =
        hasEffectiveSecondIlluminant(metadata);
    const bool has_hue_sat_1 =
        metadata.hue_sat_map.has_value() &&
        !metadata.hue_sat_map->data1.empty();
    // ART only fills deltas_2 inside "if (light_source_2 != -1)", even if
    // ProfileHueSatMapData2 is present.
    const bool has_hue_sat_2 =
        has_hue_sat_1 && metadata.hue_sat_map->data2.has_value() &&
        !metadata.hue_sat_map->data2->empty() && second_illuminant_active;

    bool will_interpolate = false;
    if (metadata.forward_matrix_1.has_value() &&
        metadata.forward_matrix_2.has_value()) {
        if (*metadata.forward_matrix_1 != *metadata.forward_matrix_2) {
            will_interpolate = true;
        }
        if (has_hue_sat_1 && has_hue_sat_2) {
            will_interpolate = true;
        }
    }
    // ART sets has_color_matrix_2 only when the second illuminant is active
    // (tag present and not the short(-1) sentinel) and copies ColorMatrix1 into
    // ColorMatrix2 when tag 50722 is missing.
    if (second_illuminant_active) {
        const DcpMatrix3& second = metadata.color_matrix_2.has_value()
                                       ? *metadata.color_matrix_2
                                       : metadata.color_matrix_1;
        if (second != metadata.color_matrix_1) {
            will_interpolate = true;
        }
        if (has_hue_sat_1 && has_hue_sat_2) {
            will_interpolate = true;
        }
    }
    return will_interpolate;
}

class DcpParser {
public:
    DcpParser(const std::uint8_t* bytes, std::size_t size) noexcept
        : reader_(bytes, size)
    {
    }

    DcpParseResult run()
    {
        if (reader_.size() < 8u) {
            return reject(DcpParseStatus::InvalidHeader,
                          "truncated TIFF header: need 8 bytes, got " +
                              std::to_string(reader_.size()));
        }
        const std::uint8_t* const bytes = reader_.bytes();
        if (bytes[0] == static_cast<std::uint8_t>('I') &&
            bytes[1] == static_cast<std::uint8_t>('I')) {
            reader_.setLittleEndian(true);
        } else if (bytes[0] == static_cast<std::uint8_t>('M') &&
                   bytes[1] == static_cast<std::uint8_t>('M')) {
            reader_.setLittleEndian(false);
        } else {
            return reject(
                DcpParseStatus::InvalidHeader,
                "invalid TIFF byte order marker: expected II (little-endian) "
                "or MM (big-endian)");
        }

        const std::uint16_t magic = reader_.readU16(2u);
        // Standard TIFF magic is 42. The 160 DCPs bundled with ART use the
        // RawTherapee/ART "RC" marker 0x4352 instead (as did the earlier strict
        // CaptRAW validator), so both are accepted and everything else is not.
        constexpr std::uint16_t kTiffMagic = 42u;
        constexpr std::uint16_t kRawTherapeeDcpMagic = 0x4352u;
        if (magic != kTiffMagic && magic != kRawTherapeeDcpMagic) {
            return reject(DcpParseStatus::InvalidHeader,
                          "invalid TIFF magic " + std::to_string(magic) +
                              ": expected 42 (TIFF) or 0x4352 (ART RC)");
        }

        const std::uint32_t ifd_offset = reader_.readU32(4u);
        const std::uint64_t buffer_size =
            static_cast<std::uint64_t>(reader_.size());
        if (ifd_offset < 8u) {
            return reject(DcpParseStatus::InvalidIfd,
                          "IFD0 offset " + std::to_string(ifd_offset) +
                              " overlaps the 8-byte TIFF header");
        }
        if (static_cast<std::uint64_t>(ifd_offset) + 2u > buffer_size) {
            return reject(DcpParseStatus::InvalidIfd,
                          "IFD0 offset " + std::to_string(ifd_offset) +
                              " is outside the " +
                              std::to_string(buffer_size) + "-byte buffer");
        }

        const std::uint16_t entry_count = reader_.readU16(ifd_offset);
        if (entry_count == 0u || entry_count > kMaxIfdEntries) {
            return reject(DcpParseStatus::InvalidIfd,
                          "IFD0 entry count " +
                              std::to_string(entry_count) +
                              " is outside the supported range 1.." +
                              std::to_string(kMaxIfdEntries));
        }
        // TIFF IFD directory: uint16 count, count * 12-byte entries, then a
        // 4-byte next-IFD offset. Only IFD0 is read; the next offset is not
        // followed, but its four bytes must still be present.
        const std::uint64_t directory_end =
            static_cast<std::uint64_t>(ifd_offset) + 2u +
            static_cast<std::uint64_t>(entry_count) * 12u + 4u;
        if (directory_end > buffer_size) {
            return reject(DcpParseStatus::InvalidIfd,
                          "IFD0 directory for " +
                              std::to_string(entry_count) +
                              " entries is truncated: need up to byte " +
                              std::to_string(directory_end) + ", buffer has " +
                              std::to_string(buffer_size));
        }

        for (std::uint32_t i = 0; i < entry_count; ++i) {
            RawEntry entry;
            entry.entry_offset = static_cast<std::size_t>(ifd_offset) + 2u +
                                 static_cast<std::size_t>(i) * 12u;
            entry.index = static_cast<std::size_t>(i);
            entry.tag = reader_.readU16(entry.entry_offset);
            entry.type = reader_.readU16(entry.entry_offset + 2u);
            entry.count = reader_.readU32(entry.entry_offset + 4u);
            entry.value_field = reader_.readU32(entry.entry_offset + 8u);

            // Unknown/non-DCP tags are skipped as opaque 12-byte entries. Their
            // type, count and value offset are intentionally never inspected,
            // so malformed private tags cannot reject an otherwise valid DCP.
            const int slot = knownTagSlot(entry.tag);
            if (slot < 0) {
                continue;
            }
            std::optional<RawEntry>& stored =
                entries_[static_cast<std::size_t>(slot)];
            if (stored.has_value()) {
                return reject(DcpParseStatus::DuplicateTag,
                              describe(entry) +
                                  ": duplicate DCP tag in IFD0 (first at entry " +
                                  std::to_string(stored->index) + ")");
            }
            stored.emplace(entry);
        }

        // ColorMatrix1 is the one tag ART treats as mandatory.
        const RawEntry* const color_matrix_1_entry = entryFor(kColorMatrix1);
        if (color_matrix_1_entry == nullptr) {
            return reject(DcpParseStatus::MissingRequiredTag,
                          "required tag ColorMatrix1 (50721) is missing");
        }
        if (!readMatrix(*color_matrix_1_entry, metadata_.color_matrix_1)) {
            return rejected();
        }

        // Profile identity and embed policy.
        const RawEntry* entry = entryFor(kUniqueCameraModel);
        if (entry != nullptr) {
            std::string value;
            if (!readAscii(*entry, value)) {
                return rejected();
            }
            metadata_.unique_camera_model = std::move(value);
        }
        entry = entryFor(kProfileName);
        if (entry != nullptr) {
            std::string value;
            if (!readAscii(*entry, value)) {
                return rejected();
            }
            metadata_.profile_name = std::move(value);
        }
        entry = entryFor(kProfileCopyright);
        if (entry != nullptr) {
            std::string value;
            if (!readAscii(*entry, value)) {
                return rejected();
            }
            metadata_.profile_copyright = std::move(value);
        }
        entry = entryFor(kProfileEmbedPolicy);
        if (entry != nullptr) {
            std::uint32_t value = 0;
            if (!readSingleLong(*entry, value)) {
                return rejected();
            }
            if (value > 3u) {
                return reject(DcpParseStatus::InvalidTagValue,
                              describe(*entry) +
                                  ": ProfileEmbedPolicy value " +
                                  std::to_string(value) +
                                  " is outside 0..3");
            }
            metadata_.embed_policy = static_cast<DcpEmbedPolicy>(value);
        }

        // Calibration illuminants (raw SHORT values).
        entry = entryFor(kCalibrationIlluminant1);
        if (entry != nullptr) {
            std::uint16_t value = 0;
            if (!readSingleShort(*entry, value)) {
                return rejected();
            }
            metadata_.calibration_illuminant_1 = value;
        }
        entry = entryFor(kCalibrationIlluminant2);
        if (entry != nullptr) {
            std::uint16_t value = 0;
            if (!readSingleShort(*entry, value)) {
                return rejected();
            }
            metadata_.calibration_illuminant_2 = value;
        }

        // Optional color matrix and forward matrices.
        entry = entryFor(kColorMatrix2);
        if (entry != nullptr) {
            DcpMatrix3 matrix;
            if (!readMatrix(*entry, matrix)) {
                return rejected();
            }
            metadata_.color_matrix_2 = matrix;
        }
        entry = entryFor(kForwardMatrix1);
        if (entry != nullptr) {
            DcpMatrix3 matrix;
            if (!readMatrix(*entry, matrix)) {
                return rejected();
            }
            metadata_.forward_matrix_1 = matrix;
        }
        entry = entryFor(kForwardMatrix2);
        if (entry != nullptr) {
            DcpMatrix3 matrix;
            if (!readMatrix(*entry, matrix)) {
                return rejected();
            }
            metadata_.forward_matrix_2 = matrix;
        }

        // ProfileHueSatMapDims/Data1/Data2/Encoding. The tags may appear in
        // any IFD order; they are interpreted here in a fixed order.
        {
            const RawEntry* const dims_entry = entryFor(kHueSatMapDims);
            const RawEntry* const data1_entry = entryFor(kHueSatMapData1);
            const RawEntry* const data2_entry = entryFor(kHueSatMapData2);
            const RawEntry* const encoding_entry = entryFor(kHueSatMapEncoding);
            if (dims_entry == nullptr) {
                if (data1_entry != nullptr || data2_entry != nullptr ||
                    encoding_entry != nullptr) {
                    const RawEntry& offending =
                        data1_entry != nullptr
                            ? *data1_entry
                            : (data2_entry != nullptr ? *data2_entry
                                                      : *encoding_entry);
                    return reject(DcpParseStatus::InvalidTagValue,
                                  describe(offending) +
                                      ": HueSatMap data/encoding requires "
                                      "ProfileHueSatMapDims (50937)");
                }
            } else {
                if (data1_entry == nullptr) {
                    return reject(DcpParseStatus::InvalidTagValue,
                                  describe(*dims_entry) +
                                      ": ProfileHueSatMapDims requires "
                                      "ProfileHueSatMapData1 (50938)");
                }
                DcpHueSatMap map;
                std::uint64_t point_count = 0;
                if (!readDims(*dims_entry, map.dims, point_count) ||
                    !readHsbData(*data1_entry, point_count, map.data1)) {
                    return rejected();
                }
                if (data2_entry != nullptr) {
                    std::vector<HsbModify> data2;
                    if (!readHsbData(*data2_entry, point_count, data2)) {
                        return rejected();
                    }
                    map.data2 = std::move(data2);
                }
                if (encoding_entry != nullptr) {
                    std::uint32_t encoding = 0;
                    if (!readSingleLong(*encoding_entry, encoding)) {
                        return rejected();
                    }
                    map.encoding = encoding;
                    map.srgb_gamma = encoding != 0u;
                }
                metadata_.hue_sat_map = std::move(map);
            }
        }

        // ProfileLookTableDims/Data/Encoding.
        {
            const RawEntry* const dims_entry = entryFor(kLookTableDims);
            const RawEntry* const data_entry = entryFor(kLookTableData);
            const RawEntry* const encoding_entry = entryFor(kLookTableEncoding);
            if (dims_entry == nullptr) {
                if (data_entry != nullptr || encoding_entry != nullptr) {
                    const RawEntry& offending =
                        data_entry != nullptr ? *data_entry : *encoding_entry;
                    return reject(DcpParseStatus::InvalidTagValue,
                                  describe(offending) +
                                      ": LookTable data/encoding requires "
                                      "ProfileLookTableDims (50981)");
                }
            } else {
                if (data_entry == nullptr) {
                    return reject(DcpParseStatus::InvalidTagValue,
                                  describe(*dims_entry) +
                                      ": ProfileLookTableDims requires "
                                      "ProfileLookTableData (50982)");
                }
                DcpLookTable table;
                std::uint64_t point_count = 0;
                if (!readDims(*dims_entry, table.dims, point_count) ||
                    !readHsbData(*data_entry, point_count, table.data)) {
                    return rejected();
                }
                if (encoding_entry != nullptr) {
                    std::uint32_t encoding = 0;
                    if (!readSingleLong(*encoding_entry, encoding)) {
                        return rejected();
                    }
                    table.encoding = encoding;
                    table.srgb_gamma = encoding != 0u;
                }
                metadata_.look_table = std::move(table);
            }
        }

        // ProfileToneCurve: preserve the FLOAT x/y pairs verbatim. ART's
        // implicit Adobe camera raw default curve for Adobe-copyright profiles
        // without tag 50940 is deliberately not synthesised in this slice.
        entry = entryFor(kProfileToneCurve);
        if (entry != nullptr) {
            DcpToneCurve curve;
            if (!readToneCurve(*entry, curve)) {
                return rejected();
            }
            metadata_.tone_curve = std::move(curve);
        }

        // BaselineExposureOffset: one SRATIONAL, denominator must be non-zero.
        entry = entryFor(kBaselineExposureOffset);
        if (entry != nullptr) {
            if (!requireType(*entry, kTypeSrational) ||
                !requireCount(*entry, 1u)) {
                return rejected();
            }
            std::size_t offset = 0;
            std::size_t length = 0;
            if (!locateValue(*entry, 8u, offset, length)) {
                return rejected();
            }
            double value = 0.0;
            if (!readRational(*entry, offset, 0u, value)) {
                return rejected();
            }
            metadata_.baseline_exposure_offset = value;
        }

        if (metadata_.calibration_illuminant_1.has_value()) {
            metadata_.temperature_1 =
                illuminantTemperature(*metadata_.calibration_illuminant_1);
        }
        if (metadata_.calibration_illuminant_2.has_value()) {
            metadata_.temperature_2 =
                illuminantTemperature(*metadata_.calibration_illuminant_2);
        }
        metadata_.will_interpolate = computeWillInterpolate(metadata_);

        return DcpParseResult{DcpParseStatus::Ok, std::string{},
                              std::move(metadata_)};
    }

private:
    const RawEntry* entryFor(std::uint16_t tag) const noexcept
    {
        const int slot = knownTagSlot(tag);
        if (slot < 0) {
            return nullptr;
        }
        const std::optional<RawEntry>& stored =
            entries_[static_cast<std::size_t>(slot)];
        return stored.has_value() ? &stored.value() : nullptr;
    }

    std::string describe(const RawEntry& entry) const
    {
        return "IFD0 entry " + std::to_string(entry.index) + " tag " +
               tagName(entry.tag) + " (" + std::to_string(entry.tag) + ")";
    }

    bool fail(DcpParseStatus status, std::string message)
    {
        status_ = status;
        error_ = std::move(message);
        return false;
    }

    DcpParseResult rejected() const
    {
        return DcpParseResult{status_, error_, DcpMetadata{}};
    }

    DcpParseResult reject(DcpParseStatus status, std::string message)
    {
        status_ = status;
        error_ = std::move(message);
        return rejected();
    }

    bool requireType(const RawEntry& entry, std::uint16_t expected)
    {
        if (entry.type == expected) {
            return true;
        }
        return fail(DcpParseStatus::InvalidTagType,
                    describe(entry) + ": expected TIFF type " +
                        typeName(expected) + " (" +
                        std::to_string(expected) + "), got " +
                        typeName(entry.type) + " (" +
                        std::to_string(entry.type) + ")");
    }

    bool requireCount(const RawEntry& entry, std::uint32_t expected)
    {
        if (entry.count == expected) {
            return true;
        }
        return fail(DcpParseStatus::InvalidTagCount,
                    describe(entry) + ": expected count " +
                        std::to_string(expected) + ", got " +
                        std::to_string(entry.count));
    }

    // Resolves the value bytes of an entry: values of at most four bytes are
    // stored inline in the entry's value/offset field; larger values use that
    // field as a buffer-relative offset. count and type must already be valid
    // for the tag (and count non-zero).
    bool locateValue(const RawEntry& entry, std::size_t type_size,
                     std::size_t& offset, std::size_t& length)
    {
        const std::uint64_t value_size =
            static_cast<std::uint64_t>(entry.count) *
            static_cast<std::uint64_t>(type_size);
        if (value_size <= 4u) {
            offset = entry.entry_offset + 8u;
            length = static_cast<std::size_t>(value_size);
            return true;
        }
        const std::uint64_t start =
            static_cast<std::uint64_t>(entry.value_field);
        const std::uint64_t buffer_size =
            static_cast<std::uint64_t>(reader_.size());
        if (start > buffer_size || value_size > buffer_size - start) {
            return fail(DcpParseStatus::TagValueOutOfBounds,
                        describe(entry) + ": value range offset " +
                            std::to_string(start) + " size " +
                            std::to_string(value_size) +
                            " does not fit in the " +
                            std::to_string(buffer_size) + "-byte buffer");
        }
        offset = static_cast<std::size_t>(start);
        length = static_cast<std::size_t>(value_size);
        return true;
    }

    bool readAscii(const RawEntry& entry, std::string& out)
    {
        if (!requireType(entry, kTypeAscii)) {
            return false;
        }
        if (entry.count == 0u) {
            return fail(DcpParseStatus::InvalidTagCount,
                        describe(entry) +
                            ": ASCII value count must be at least 1");
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 1u, offset, length)) {
            return false;
        }
        const std::uint8_t* const value = reader_.bytes() + offset;
        if (value[length - 1u] != 0u) {
            return fail(DcpParseStatus::InvalidTagValue,
                        describe(entry) +
                            ": ASCII value is not NUL-terminated within its " +
                            std::to_string(length) + " bytes");
        }
        // Match ART's C-string conversion: text ends at the first NUL byte.
        std::size_t text_length = 0;
        while (text_length < length && value[text_length] != 0u) {
            ++text_length;
        }
        out.assign(reinterpret_cast<const char*>(value), text_length);
        return true;
    }

    bool readSingleShort(const RawEntry& entry, std::uint16_t& out)
    {
        if (!requireType(entry, kTypeShort) || !requireCount(entry, 1u)) {
            return false;
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 2u, offset, length)) {
            return false;
        }
        out = reader_.readU16(offset);
        return true;
    }

    bool readSingleLong(const RawEntry& entry, std::uint32_t& out)
    {
        if (!requireType(entry, kTypeLong) || !requireCount(entry, 1u)) {
            return false;
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 4u, offset, length)) {
            return false;
        }
        out = reader_.readU32(offset);
        return true;
    }

    bool readRational(const RawEntry& entry, std::size_t base, std::size_t index,
                      double& out)
    {
        const std::int32_t numerator =
            reader_.readI32(base + index * 8u);
        const std::int32_t denominator =
            reader_.readI32(base + index * 8u + 4u);
        if (denominator == 0) {
            return fail(DcpParseStatus::InvalidTagValue,
                        describe(entry) + ": rational value " +
                            std::to_string(index) + " has a zero denominator");
        }
        out = static_cast<double>(numerator) /
              static_cast<double>(denominator);
        return true;
    }

    bool readMatrix(const RawEntry& entry, DcpMatrix3& out)
    {
        if (!requireType(entry, kTypeSrational) ||
            !requireCount(entry, 9u)) {
            return false;
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 8u, offset, length)) {
            return false;
        }
        for (std::size_t i = 0; i < out.values.size(); ++i) {
            if (!readRational(entry, offset, i, out.values[i])) {
                return false;
            }
        }
        return true;
    }

    bool readDims(const RawEntry& entry, DcpTableDims& dims,
                  std::uint64_t& point_count)
    {
        if (!requireType(entry, kTypeLong) || !requireCount(entry, 3u)) {
            return false;
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 4u, offset, length)) {
            return false;
        }
        dims.hue_divisions = reader_.readU32(offset);
        dims.sat_divisions = reader_.readU32(offset + 4u);
        dims.val_divisions = reader_.readU32(offset + 8u);
        if (dims.hue_divisions == 0u || dims.sat_divisions < 2u ||
            dims.val_divisions == 0u) {
            return fail(DcpParseStatus::InvalidTagValue,
                        describe(entry) + ": invalid table dimensions " +
                            std::to_string(dims.hue_divisions) + "x" +
                            std::to_string(dims.sat_divisions) + "x" +
                            std::to_string(dims.val_divisions) +
                            " (require hue >= 1, saturation >= 2, value >= 1)");
        }
        const std::uint64_t hue = dims.hue_divisions;
        const std::uint64_t sat = dims.sat_divisions;
        const std::uint64_t val = dims.val_divisions;
        if (hue > kMaxTablePoints || sat > kMaxTablePoints ||
            val > kMaxTablePoints) {
            return fail(DcpParseStatus::InvalidTagValue,
                        describe(entry) +
                            ": table dimensions exceed the " +
                            std::to_string(kMaxTablePoints) + "-point limit");
        }
        // hue, sat and val are each <= kMaxTablePoints here, so hue * sat fits
        // in 64 bits and the division guard prevents product overflow/limit.
        const std::uint64_t partial = hue * sat;
        if (partial > kMaxTablePoints / val) {
            return fail(DcpParseStatus::InvalidTagValue,
                        describe(entry) +
                            ": table dimensions exceed the " +
                            std::to_string(kMaxTablePoints) + "-point limit");
        }
        point_count = partial * val;
        return true;
    }

    bool readHsbData(const RawEntry& entry, std::uint64_t point_count,
                     std::vector<HsbModify>& out)
    {
        if (!requireType(entry, kTypeFloat)) {
            return false;
        }
        const std::uint64_t expected_count = point_count * 3u;
        if (static_cast<std::uint64_t>(entry.count) != expected_count) {
            return fail(DcpParseStatus::InvalidTagCount,
                        describe(entry) + ": expected " +
                            std::to_string(expected_count) +
                            " FLOAT values for " +
                            std::to_string(point_count) +
                            " table points, got " +
                            std::to_string(entry.count));
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 4u, offset, length)) {
            return false;
        }
        const std::size_t count = static_cast<std::size_t>(point_count);
        std::vector<HsbModify> parsed;
        parsed.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t base = offset + i * 12u;
            const float hue_shift = reader_.readF32(base);
            const float sat_scale = reader_.readF32(base + 4u);
            const float val_scale = reader_.readF32(base + 8u);
            if (!std::isfinite(hue_shift) || !std::isfinite(sat_scale) ||
                !std::isfinite(val_scale)) {
                return fail(DcpParseStatus::InvalidTagValue,
                            describe(entry) + ": table entry " +
                                std::to_string(i) + " is not finite");
            }
            parsed.push_back(HsbModify{hue_shift, sat_scale, val_scale});
        }
        out = std::move(parsed);
        return true;
    }

    bool readToneCurve(const RawEntry& entry, DcpToneCurve& out)
    {
        if (!requireType(entry, kTypeFloat)) {
            return false;
        }
        if (entry.count < 4u || (entry.count % 2u) != 0u) {
            return fail(DcpParseStatus::InvalidTagCount,
                        describe(entry) +
                            ": tone curve count must be an even number >= 4, "
                            "got " +
                            std::to_string(entry.count));
        }
        std::size_t offset = 0;
        std::size_t length = 0;
        if (!locateValue(entry, 4u, offset, length)) {
            return false;
        }
        const std::size_t point_count =
            static_cast<std::size_t>(entry.count / 2u);
        std::vector<DcpCurvePoint> points;
        points.reserve(point_count);
        bool is_identity = true;
        bool has_previous = false;
        double previous_x = 0.0;
        for (std::size_t i = 0; i < point_count; ++i) {
            const std::size_t base = offset + i * 8u;
            const float x_float = reader_.readF32(base);
            const float y_float = reader_.readF32(base + 4u);
            const double x = static_cast<double>(x_float);
            const double y = static_cast<double>(y_float);
            if (!std::isfinite(x) || !std::isfinite(y)) {
                return fail(DcpParseStatus::InvalidTagValue,
                            describe(entry) + ": tone curve point " +
                                std::to_string(i) + " is not finite");
            }
            if (x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0) {
                return fail(DcpParseStatus::InvalidTagValue,
                            describe(entry) + ": tone curve point " +
                                std::to_string(i) +
                                " is outside the [0, 1] range");
            }
            if (has_previous && !(x > previous_x)) {
                return fail(DcpParseStatus::InvalidTagValue,
                            describe(entry) +
                                ": tone curve x coordinates must be strictly "
                                "increasing (point " +
                                std::to_string(i) + ")");
            }
            if (x_float != y_float) {
                is_identity = false;
            }
            points.push_back(DcpCurvePoint{x, y});
            previous_x = x;
            has_previous = true;
        }
        out.points = std::move(points);
        out.is_identity = is_identity;
        return true;
    }

    ByteReader reader_;
    DcpMetadata metadata_;
    DcpParseStatus status_ = DcpParseStatus::Ok;
    std::string error_;
    std::array<std::optional<RawEntry>, kKnownTagCount> entries_{};
};

} // namespace

double illuminantTemperature(std::uint16_t light_source) noexcept
{
    // ART dcp.cc calibrationIlluminantToTemperature(), using the fixed
    // temperatures from the DNG SDK reference code.
    enum LightSource : std::uint16_t {
        Unknown = 0,
        Daylight = 1,
        Fluorescent = 2,
        Tungsten = 3,
        Flash = 4,
        FineWeather = 9,
        CloudyWeather = 10,
        Shade = 11,
        DaylightFluorescent = 12,
        DaywhiteFluorescent = 13,
        CoolWhiteFluorescent = 14,
        WhiteFluorescent = 15,
        WarmWhiteFluorescent = 16,
        StandardLightA = 17,
        StandardLightB = 18,
        StandardLightC = 19,
        D55 = 20,
        D65 = 21,
        D75 = 22,
        D50 = 23,
        IsoStudioTungsten = 24,
        Other = 255,
    };
    switch (static_cast<LightSource>(light_source)) {
    case StandardLightA:
    case Tungsten:
        return 2850.0;
    case IsoStudioTungsten:
        return 3200.0;
    case D50:
        return 5000.0;
    case D55:
    case Daylight:
    case FineWeather:
    case Flash:
    case StandardLightB:
        return 5500.0;
    case D65:
    case StandardLightC:
    case CloudyWeather:
        return 6500.0;
    case D75:
    case Shade:
        return 7500.0;
    case DaylightFluorescent:
        return (5700.0 + 7100.0) * 0.5;
    case DaywhiteFluorescent:
        return (4600.0 + 5500.0) * 0.5;
    case CoolWhiteFluorescent:
    case Fluorescent:
        return (3800.0 + 4500.0) * 0.5;
    case WhiteFluorescent:
        return (3250.0 + 3800.0) * 0.5;
    case WarmWhiteFluorescent:
        return (2600.0 + 3250.0) * 0.5;
    case Unknown:
    case Other:
    default:
        return 0.0;
    }
}

const char* dcpParseStatusMessage(DcpParseStatus status) noexcept
{
    switch (status) {
    case DcpParseStatus::Ok:
        return "success";
    case DcpParseStatus::InvalidArgument:
        return "input DCP buffer pointer is null";
    case DcpParseStatus::InvalidHeader:
        return "invalid or truncated TIFF header";
    case DcpParseStatus::InvalidIfd:
        return "invalid IFD0 offset, entry count or directory bounds";
    case DcpParseStatus::DuplicateTag:
        return "duplicate DCP tag in IFD0";
    case DcpParseStatus::InvalidTagType:
        return "DCP tag has an unexpected TIFF field type";
    case DcpParseStatus::InvalidTagCount:
        return "DCP tag has an invalid or inconsistent count";
    case DcpParseStatus::TagValueOutOfBounds:
        return "DCP tag value range is outside the input buffer";
    case DcpParseStatus::InvalidTagValue:
        return "DCP tag value is malformed, non-finite or inconsistent";
    case DcpParseStatus::MissingRequiredTag:
        return "required DCP tag ColorMatrix1 (50721) is missing";
    default:
        return "unknown DCP parse status";
    }
}

DcpParseResult parseDcpMetadata(const std::uint8_t* bytes, std::size_t size)
{
    if (bytes == nullptr) {
        return DcpParseResult{
            DcpParseStatus::InvalidArgument,
            "input DCP buffer pointer is null",
            DcpMetadata{},
        };
    }
    DcpParser parser(bytes, size);
    return parser.run();
}

} // namespace dcp
} // namespace captraw
